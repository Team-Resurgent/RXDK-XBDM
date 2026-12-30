/*
 *
 * dmnotify.c
 *
 * Debug notifications
 *
 */

#include "dmp.h"
#include <idexchan.h>

#define MAX_NOTIFY_SOCKETS 8

SOCKET rgsockNotify[MAX_NOTIFY_SOCKETS];
PKDEBUG_ROUTINE pfnKdpTrap;
BOOL fAllowKd = TRUE;
DWORD g_grbitStopOn;
RTL_CRITICAL_SECTION csNotify;
RTL_CRITICAL_SECTION csNotifySockList;
PETHREAD pthrUsingNotifyList;
KDPC dpcBreakIn;
KEVENT evtNotifyList;

#define MAX_NOTIFY 32
typedef struct _DMN_SESSION {
	DWORD dwSig;
	PDMN_SESSION psessNext;
	DWORD dwFlags;
	PDM_NOTIFY_FUNCTION rgpfnNotify[DM_NOTIFYMAX][MAX_NOTIFY];
	int rgcfnNotify[DM_NOTIFYMAX];
	ENH *rgpenh[MAX_ENH];
} DMN_SESSION;
#define DMSESS_DEAD 0x10000
PDMN_SESSION psessFirst;
PDMN_SESSION psessFree;
BOOL fUsingSessionList;
BOOL fPruneList;

struct {
	ULONG ulAddr;
	USHORT usPort;
	DWORD dwFlags;
	int isock;		/* index into rgsockNotify, or -1 */
} rgnnPersist[MAX_NOTIFY_SOCKETS];

PDFN g_pdfnFirst;
PDFN *g_ppdfnNext;

/* double fault data */
CONTEXT ctxDF;
BYTE rgbDFStack[4096];

BOOLEAN DmTrapHandler(PKTRAP_FRAME ptf, PKEXCEPTION_FRAME pef,
	PEXCEPTION_RECORD per, PCONTEXT pcr, BOOLEAN fSecondChance);
void EnterDebuggerDpc(PKDPC, PVOID, PVOID, PVOID);
void ClockInt(PKTRAP_FRAME ptf);
void ProfInt(PKTRAP_FRAME ptf);
void __fastcall CtxSwap(DWORD, DWORD);
BOOLEAN CanDebugDF(KTSS *ptss);
ULONG TellDebugger(ULONG, PVOID);

LPCSTR rgszExec[] = {
	/* These have to go in the same order as the DMN_EXEC values */
	"stopped",
	"started",
	"rebooting",
	"pending"
};

void InitNotifications()
{
	int isock;

	InitializeCriticalSection(&csNotify);
	InitializeCriticalSection(&csNotifySockList);
	KeInitializeEvent(&evtNotifyList, NotificationEvent, TRUE);
	for(isock = 0; isock < MAX_NOTIFY_SOCKETS; ++isock)
		rgsockNotify[isock] = INVALID_SOCKET;

	g_ppdfnNext = &g_pdfnFirst;
	fAllowKd = *KdDebuggerEnabled;
	pfnKdpTrap = *g_dmi.DebugRoutine;
	*g_dmi.DebugRoutine = DmTrapHandler;
	*g_dmi.ProfIntRoutine = ProfInt;
	KeInitializeDpc(&dpcBreakIn, EnterDebuggerDpc, NULL);
	g_dmi.TellRoutine = TellDebugger;
	KeGetCurrentPrcb()->DebugDoubleFault = CanDebugDF;
}

/* inn is the persistent entry this socket belongs to, or -1 if none */
BOOL FAddNotifySock(SOCKET s, int inn)
{
	int isock;
	int iPass;

	RtlEnterCriticalSection(&csNotifySockList);
	for(iPass = 0; iPass < 2; ++iPass) {
		for(isock = 0; isock < MAX_NOTIFY_SOCKETS; ++isock) {
			if(rgsockNotify[isock] == INVALID_SOCKET) {
				rgsockNotify[isock] = s;
				if(inn >= 0)
					rgnnPersist[inn].isock = isock;
				RtlLeaveCriticalSection(&csNotifySockList);
				return TRUE;
			}
		}
		/* Nothing yet, let's send a keepalive to all of the existing sockets
		 * to make sure they're really all in use */
		if(!iPass)
			NotifyComponents(DM_NONE, 0);
	}
	RtlLeaveCriticalSection(&csNotifySockList);
	return FALSE;
}

BOOL FConvertToNotifySock(SOCKET s)
{
	BOOL fRet = FAddNotifySock(s, -1);
	if(s) {
		char sz[64];
		PrintSockLine(s, "205- now a notification channel");
		if(FGetNotifySz(DM_EXEC, dwExecState, sz))
			PrintSockLine(s, sz);
	}
	return fRet;
}

/* Throw away whatever the peer has sent us on a notification socket.  Returns
 * FALSE if the connection has gone away */
BOOL FClearHeartbeats(int isock)
{
	ULONG cbAvail;
	BYTE rgb[64];
	BOOL fRet;

	fRet = (0 == ioctlsocket(rgsockNotify[isock], FIONREAD, &cbAvail));
	if(fRet && cbAvail > 0) {
		do {
			ULONG cb = min(cbAvail, sizeof rgb);

			if(recv(rgsockNotify[isock], (char *)rgb, cb, 0) <= 0) {
				fRet = FALSE;
				break;
			}
			cbAvail -= cb;
		} while(cbAvail);
	}
	return fRet;
}

/* Called from the command server to drain the notification sockets, no more
 * than once every two minutes */
void VClearNotificationHeartbeats(void)
{
	static DWORD dwLastClear;
	DWORD dwNow = *KeTickCount;
	int isock;

	if(dwLastClear && (int)(dwNow - dwLastClear) < 120000)
		return;
	dwLastClear = dwNow;
	KeEnterCriticalRegion();
	RtlEnterCriticalSection(&csNotify);
	for(isock = 0; isock < MAX_NOTIFY_SOCKETS; ++isock)
		if(rgsockNotify[isock] != INVALID_SOCKET)
			FClearHeartbeats(isock);
	RtlLeaveCriticalSection(&csNotify);
	KeLeaveCriticalRegion();
}

BOOL FPrintNotifySock(int isock, LPCSTR sz)
{
	BOOL fRet = FClearHeartbeats(isock);
	if(fRet)
		fRet = PrintSockLine(rgsockNotify[isock], sz);
	if(!fRet && rgsockNotify[isock] != INVALID_SOCKET) {
		closesocket(rgsockNotify[isock]);
		rgsockNotify[isock] = INVALID_SOCKET;
	}
	return fRet;
}

SOCKET SockCreateNotify(ULONG ulAddr, USHORT usPort, BOOL fNonBlock)
{
	SOCKET s;
	struct sockaddr_in sin;
	BOOL f;
	char sz[64];
    LARGE_INTEGER lu;
    PLARGE_INTEGER plu;

	s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
	if(INVALID_SOCKET == s)
		goto err1;
	f = TRUE;
	if(0 != setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (PVOID)&f, sizeof f))
		goto err2;
	sin.sin_family = AF_INET;
    /* We need to pick a random port so that we don't reset the connection
     * we previously held with our peer -- if we do that, they may well miss
     * any previously sent notifications */
    KeQuerySystemTime(plu = &lu);
    _asm {
        mov ecx, plu
        rdtsc
        xor [ecx], eax
        xor [ecx+4], edx
    };
    sin.sin_port = (USHORT)(((lu.HighPart ^ lu.LowPart) & 0x3FFF) + 0x1000);
    sin.sin_port = htons(sin.sin_port);
	sin.sin_addr.s_addr = 0;
	if(0 != bind(s, (struct sockaddr *)&sin, sizeof sin))
		goto err2;
	if(0 != ioctlsocket(s, FIONBIO, &fNonBlock))
		goto err2;
	sin.sin_addr.s_addr = htonl(ulAddr);
	sin.sin_port = htons(usPort);
	if(fNonBlock) {
		/* We expect the call to connect to return EWOULDBLOCK, so we just
		 * accept that error and don't try to send the initial string */
		if(0 == connect(s, (struct sockaddr *)&sin, sizeof sin) ||
				WSAGetLastError() != WSAEWOULDBLOCK)
			goto err2;
	} else {
		if(0 != connect(s, (struct sockaddr *)&sin, sizeof sin))
			goto err2;
		if(!FGetNotifySz(DM_EXEC, dwExecState, sz) || !PrintSockLine(s, sz))
			goto err2;
	}
	return s;
err2:
	closesocket(s);
err1:
	return INVALID_SOCKET;
}

void WriteIniNotifiers(INF *pinf)
{
	int inn;
	BYTE *pb;
	char sz[128];

	for(inn = 0; inn < MAX_NOTIFY_SOCKETS; ++inn) {
		if(rgnnPersist[inn].ulAddr) {
			pb = (BYTE *)&rgnnPersist[inn].ulAddr;
			sprintf(sz, "notifyat addr=%d.%d.%d.%d port=%d%s", pb[3], pb[2],
				pb[1], pb[0], rgnnPersist[inn].usPort,
				rgnnPersist[inn].dwFlags & DM_DEBUGSESSION ? " debug" : "");
			WriteIniSz(pinf, sz);
		}
	}
}

void UnNotifyAt(ULONG ulAddr, USHORT usPort)
{
	int inn;

	RtlEnterCriticalSection(&csNotifySockList);
	for(inn = 0; inn < MAX_NOTIFY_SOCKETS; ++inn) {
		if(rgnnPersist[inn].ulAddr == ulAddr && rgnnPersist[inn].usPort ==
				usPort)
		{
			rgnnPersist[inn].ulAddr = 0;
			/* Drop the connection that goes with it */
			if(rgnnPersist[inn].isock >= 0) {
				closesocket(rgsockNotify[rgnnPersist[inn].isock]);
				rgsockNotify[rgnnPersist[inn].isock] = INVALID_SOCKET;
			}
		}
	}
	RtlLeaveCriticalSection(&csNotifySockList);
}

BOOL FNotifyAt(ULONG ulAddr, USHORT usPort, DWORD dwFlags, BOOL fBatch)
{
	int inn;

	if(!ulAddr)
		return FALSE;
	RtlEnterCriticalSection(&csNotifySockList);
	for(inn = 0; inn < MAX_NOTIFY_SOCKETS; ++inn)
		if(rgnnPersist[inn].ulAddr == 0)
			break;
	if(inn == MAX_NOTIFY_SOCKETS) {
		RtlLeaveCriticalSection(&csNotifySockList);
		return FALSE;
	}
	rgnnPersist[inn].ulAddr = ulAddr;
	rgnnPersist[inn].usPort = usPort;
	rgnnPersist[inn].dwFlags = dwFlags;
	rgnnPersist[inn].isock = -1;
	RtlLeaveCriticalSection(&csNotifySockList);

	if(!fBatch) {
		SOCKET s = SockCreateNotify(ulAddr, usPort, FALSE);
		if(INVALID_SOCKET == s || !FAddNotifySock(s, inn)) {
			rgnnPersist[inn].ulAddr = 0;
			if(INVALID_SOCKET != s)
				closesocket(s);
			/* We don't want this guy bothering us on reboot */
			UnNotifyAt(ulAddr, usPort);
			return FALSE;
		} else if (dwFlags & DM_DEBUGSESSION) {
			g_fDebugging = TRUE;
			fAllowKd = FALSE;
		}
	}
	return TRUE;
}

BOOL FNotifyAtCmd(SOCKET s, LPCSTR sz, BOOL fBatch)
{
	char szAddr[20];
	ULONG ulAddr;
	DWORD dwPort;
	struct sockaddr_in sin;
	int cbAddr = sizeof sin;
	DWORD dwFlags = 0;

	if(!FGetDwParam(sz, "port", &dwPort))
		return FALSE;
	if(FGetSzParam(sz, "addr", szAddr, sizeof szAddr))
		ulAddr = UlAddrFromSz(szAddr);
	else {
		if(s == INVALID_SOCKET)
			return FALSE;
		if(0 != getpeername(s, (struct sockaddr *)&sin, &cbAddr))
			return FALSE;
		ulAddr = ntohl(sin.sin_addr.s_addr);
	}

	if(PchGetParam(sz, "drop", FALSE)) {
		/* We want to remove this address/port from the list */
		UnNotifyAt(ulAddr, (USHORT)dwPort);
		return TRUE;
	}
	if(PchGetParam(sz, "debug", FALSE))
		dwFlags |= DM_DEBUGSESSION;
	return FNotifyAt(ulAddr, (USHORT)dwPort, dwFlags, fBatch);
}

BOOL FEnsureIPReady(int nTimeout)
{
    XNADDR xnaddr;

    while(nTimeout > 0) {
        if(XNetGetDebugXnAddr(&xnaddr) != 0)
            return TRUE;
        Sleep(100);
        nTimeout -= 100;
    }
    return FALSE;
}

void EnsurePersistentSockets(void)
{
	SOCKET rgsock[MAX_NOTIFY_SOCKETS];
	int isock;
	struct timeval tv;
	BOOL f = FALSE;
	LARGE_INTEGER liTimeout;
	NTSTATUS st;

	RtlEnterCriticalSection(&csNotifySockList);
	for(isock = 0; isock < MAX_NOTIFY_SOCKETS; ++isock) {
		if(rgnnPersist[isock].ulAddr) {
            /* See if we can get an IP address (wait up to 10 seconds), but
             * don't error out if we can't */
            FEnsureIPReady(10000);
			/* The peer sockets are expecting the command server to be up and
			 * running as soon as they're notified, so we need to wait for
			 * the server -- but we'll only wait 30 seconds before we decide
			 * we have no network */
			liTimeout.QuadPart = -30000 * 10000;
			st = KeWaitForSingleObject(&kevtServ, UserRequest, UserMode,
				FALSE, &liTimeout);
			if(!NT_SUCCESS(st) || st == STATUS_TIMEOUT)
			{
				DbgPrint("xbdm callback: timed out waiting for server\n");
				return;
			}
			rgsock[isock] = SockCreateNotify(rgnnPersist[isock].ulAddr,
				rgnnPersist[isock].usPort, TRUE);
		} else
			rgsock[isock] = INVALID_SOCKET;
	}

	/* wait no more than 60 seconds for the sockets to come online */
	tv.tv_sec = 60;
	tv.tv_usec = 0;
	for(;;) {
		int csock = 0;
		fd_set fds;

		FD_ZERO(&fds);
		for(isock = 0; isock < MAX_NOTIFY_SOCKETS; ++isock)
			if(rgsock[isock] != INVALID_SOCKET) {
				FD_SET(rgsock[isock], &fds);
				++csock;
			}
		if(!csock)
			/* Nobody left to wait for */
			break;
		if(select(0, NULL, &fds, NULL, &tv) == 0) {
			/* The remaining sockets are not going to connect, so give up on
			 * them */
			for(isock = 0; isock < MAX_NOTIFY_SOCKETS; ++isock)
				if(rgsock[isock] != INVALID_SOCKET) {
					closesocket(rgsock[isock]);
					/* Failure now means we won't ever try this port again */
					rgnnPersist[isock].ulAddr = 0;
				}
			break;
		} else {
			/* Whichever sockets are ready need to be made nonblocking and
			 * marked as notify sockets */
			for(isock = 0; isock < MAX_NOTIFY_SOCKETS; ++isock)
				if(FD_ISSET(rgsock[isock], &fds)) {
					if(0 != ioctlsocket(rgsock[isock], FIONBIO, &f))
						/* Give up on this socket */
						closesocket(rgsock[isock]);
					else {
						/* Try to send the initial string */
						if(!PrintSockLine(rgsock[isock], "hello")) {
							/* No socket there.  Give up on this port */
							closesocket(rgsock[isock]);
							rgnnPersist[isock].ulAddr = 0;
						} else {
							FAddNotifySock(rgsock[isock], isock);
							if(rgnnPersist[isock].dwFlags & DM_DEBUGSESSION) {
								g_fDebugging = TRUE;
								fAllowKd = FALSE;
							}
						}
					}
					/* Don't worry about this socket anymore */
					rgsock[isock] = INVALID_SOCKET;
				}
		}
	}
	RtlLeaveCriticalSection(&csNotifySockList);
	/* With our actual list of sockets set up, we need to flush the ini file
	 * so we remember where our successes were */
	WriteIniFile();
}

void ProcessDeferredNotifications(PDFN pdfn)
{
	ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);

	while(pdfn) {
		PDFN pdfnNext = pdfn->pdfnNext;

		NotifyComponents(DM_DEBUGSTR, (DWORD)&pdfn->dmds);
		DmFreePool(pdfn);
		pdfn = pdfnNext;
	}
}

/* Append a notification to the deferred list */
void QueueDfn(PDFN pdfn)
{
	ULONG ulFlags;

	__asm__ volatile("pushfl\n\tpopl %0\n\tcli" : "=r"(ulFlags) :: "memory");
	*g_ppdfnNext = pdfn;
	g_ppdfnNext = &pdfn->pdfnNext;
	__asm__ volatile("pushl %0\n\tpopfl" :: "r"(ulFlags) : "memory", "cc");
}

/* Detach the deferred list with interrupts off, then deliver it with them on */
void ProcessDfns(void)
{
	ULONG ulFlags;
	PDFN pdfn;

	__asm__ volatile("pushfl\n\tpopl %0\n\tcli" : "=r"(ulFlags) :: "memory");
	*g_ppdfnNext = NULL;
	pdfn = g_pdfnFirst;
	g_ppdfnNext = &g_pdfnFirst;
	__asm__ volatile("sti" ::: "memory");
	ProcessDeferredNotifications(pdfn);
	__asm__ volatile("pushl %0\n\tpopfl" :: "r"(ulFlags) : "memory", "cc");
}

void SendDebugStrs(DWORD dwNotification, PDMN_DEBUGSTR pdmds)
{
	int isock;
	char szCmd1[64];
	char szCmd2[32];
	int cchCmd;
	char *szNotification;
	WSABUF wsabufs[4];

	if((dwNotification & DM_NOTIFICATIONMASK) == DM_ASSERT)
		szNotification = "assert";
	else
		szNotification = "debugstr";

	sprintf(szCmd1, "%s %sthread=%d ", szNotification, dwNotification &
		DM_STOPTHREAD ? "stop ": "", pdmds->ThreadId);
	cchCmd = strlen(szCmd1);

	if(KeGetCurrentIrql() == PASSIVE_LEVEL) {
		KeEnterCriticalRegion();
		RtlEnterCriticalSection(&csNotify);
		for(isock = 0; isock < MAX_NOTIFY_SOCKETS; ++isock) {
			SOCKET s = rgsockNotify[isock];
			ULONG ichFirst, ichLim, ichMac;
			int cchSkip;
			char *szCrlf;
			DWORD cb, bufcnt;
			WSABUF* bufs;

			if(s == INVALID_SOCKET) continue;

			ichFirst = 0;
			while(ichFirst < pdmds->Length) {
                /* We'll only send 2k worth of data at a time */
                ichMac = ichFirst + 2048;
                if(ichMac > pdmds->Length)
                    ichMac = pdmds->Length;
				for(ichLim = ichFirst; ichLim < ichMac; ++ichLim)
					if(pdmds->String[ichLim] == '\012' ||
						pdmds->String[ichLim] == '\015')
						break;
				/* We need to figure out what's terminating this line */
				if(ichLim == ichMac) {
					cchSkip = 0;
					szCrlf = "";
				} else if(pdmds->String[ichLim] == '\015') {
					cchSkip = 1;
					szCrlf = "cr ";
				} else if(pdmds->String[ichLim] == '\012') {
					if(ichLim + 1 < pdmds->Length &&
						pdmds->String[ichLim + 1] == '\015')
					{
						cchSkip = 2;
						szCrlf = "crlf ";
					} else {
						cchSkip = 1;
						szCrlf = "lf ";
					}
				} else
					ASSERT(FALSE);

				/* We've got something to print.  Start the command */
				bufs = wsabufs;
				bufs[0].len = cchCmd;
				bufs[0].buf = szCmd1;

				/* Send our terminator */
				sprintf(szCmd2, "%sstring=", szCrlf);
				bufs[1].len = strlen(szCmd2);
				bufs[1].buf = szCmd2;

				/* Whatever we have from ichFirst to ichLim is a valid
				 * string that needs to be sent */

				bufs[2].len = ichLim - ichFirst;
				bufs[2].buf = (char*) &pdmds->String[ichFirst];

				bufs[3].len = 2;
				bufs[3].buf = "\015\012";

				bufcnt = 4;
			senddata:
				if (WSASend(s, bufs, bufcnt, &cb, 0, NULL, NULL) == SOCKET_ERROR) {
					closesocket(s);
					rgsockNotify[isock] = INVALID_SOCKET;
					break;
				}

				/* Handle the case where some data were not sent by WSASend */
				while (cb) {
					DWORD n = min(cb, bufs->len);
					cb -= n;
					bufs->buf += n;
					bufs->len -= n;
					if (bufs->len == 0)
						bufs++, bufcnt--;
				}
				if (bufcnt) goto senddata;

				ichFirst = ichLim + cchSkip;
			}
		}
		RtlLeaveCriticalSection(&csNotify);
		KeLeaveCriticalRegion();
	}
}

void GetModLoadSz(LPSTR sz, PDMN_MODLOAD pdmml)
{
	sprintf(sz, "name=\"%s\" base=0x%08x size=0x%08x check=0x%08x "
		"timestamp=0x%08x%s%s", pdmml->Name, pdmml->BaseAddress,
		pdmml->Size, pdmml->CheckSum, pdmml->TimeStamp,
		pdmml->Flags & DMN_MODFLAG_TLS ? " tls" : "",
        pdmml->Flags & DMN_MODFLAG_XBE ? " xbe" : "");
}

void GetSectLoadSz(LPSTR sz, PDMN_SECTIONLOAD pdmsl)
{
	sprintf(sz, "name=\"%s\" base=0x%08x size=0x%08x index=%d flags=%d",
		pdmsl->Name, pdmsl->BaseAddress, pdmsl->Size, pdmsl->Index,
		pdmsl->Flags);
}

BOOL FGetNotifySz(DWORD dwNotification, DWORD dwParam, LPSTR sz)
{
	char *pch;

	switch(dwNotification & DM_NOTIFICATIONMASK) {
#define pdmnbr ((PDMN_BREAK)dwParam)
	case DM_BREAK:
		sprintf(sz, "break addr=0x%08x thread=%d", pdmnbr->Address,
			pdmnbr->ThreadId);
		break;
	case DM_SINGLESTEP:
		sprintf(sz, "singlestep addr=0x%08x thread=%d", pdmnbr->Address,
			pdmnbr->ThreadId);
		break;
#undef pdmnbr
	case DM_DATABREAK:
		{
		PDMN_DATABREAK pdmdb = (PDMN_DATABREAK)dwParam;
		LPCSTR szType;
		switch(pdmdb->BreakType) {
		case DMBREAK_READWRITE:
			szType = "read";
			break;
		case DMBREAK_WRITE:
			szType = "write";
			break;
		case DMBREAK_EXECUTE:
			szType = "execute";
			break;
		default:
			return FALSE;
		}
		sprintf(sz, "data %s=0x%08x addr=0x%08x thread=%lu", szType,
			pdmdb->DataAddress, pdmdb->Address, pdmdb->ThreadId);
		}
		break;
	case DM_EXEC:
		sprintf(sz, "execution %s", rgszExec[dwParam]);
		break;
	case DM_EXCEPTION:
#define pdme ((PDMN_EXCEPTION)dwParam)
		sprintf(sz, "exception code=0x%08x thread=%d address=0x%08x",
			pdme->Code, pdme->ThreadId, pdme->Address);
		for(pch = sz; *pch; ++pch);
		if(pdme->Code == EXCEPTION_ACCESS_VIOLATION)
			sprintf(pch, " %s=0x%08x", pdme->Information[0] ? "write" : "read",
				pdme->Information[1]);
		else
			sprintf(pch, " nparam=%lu params=0x%08x", pdme->Information[0],
				pdme->Information[1]);
		if(pdme->Flags & DM_EXCEPT_FIRSTCHANCE)
			strcat(pch, " first");
		if(pdme->Flags & DM_EXCEPT_NONCONTINUABLE)
			strcat(pch, " noncont");
#undef pdme
		break;
	case DM_CREATETHREAD:
#define pdmct ((PDMN_CREATETHREAD)dwParam)
		sprintf(sz, "create thread=%d start=0x%08x", pdmct->ThreadId,
			pdmct->StartAddress);
#undef pdmct
		break;
	case DM_DESTROYTHREAD:
		sprintf(sz, "terminate thread=%d", dwParam);
		break;
	case DM_MODLOAD:
		strcpy(sz, "modload ");
		GetModLoadSz(sz + strlen(sz), (PDMN_MODLOAD)dwParam);
		break;
	case DM_SECTIONLOAD:
		strcpy(sz, "sectload ");
SectionStr:
		GetSectLoadSz(sz + strlen(sz), (PDMN_SECTIONLOAD)dwParam);
		break;
	case DM_SECTIONUNLOAD:
		strcpy(sz, "sectunload ");
		goto SectionStr;
#if 0
	case DM_FIBER:
#define pdmfib ((PDMN_FIBER)dwParam)
		if(pdmfib->Create)
			sprintf(sz, "fiber id=0x%08x start=0x%08x", pdmfib->FiberId,
				pdmfib->StartAddress);
		else
			sprintf(sz, "fiber id=0x%08x delete", pdmfib->FiberId);
		break;
#undef pdmfib
#endif // FIBER
	case DM_RIP:
	case DM_STACKTRACE:
		/* 0x41246c: "stop" goes before the thread, since the string has to be
		 * last */
#define pdmds ((PDMN_DEBUGSTR)dwParam)
		{
		LPCSTR szEvent = (dwNotification & DM_NOTIFICATIONMASK) == DM_RIP ?
			"rip" : "stacktrace";
		LPCSTR szStop = dwNotification & DM_STOPTHREAD ? " stop" : "";
		if(pdmds->String)
			sprintf(sz, "%s%s thread=%lu string=%-*.*s", szEvent, szStop,
				pdmds->ThreadId, pdmds->Length, pdmds->Length, pdmds->String);
		else
			sprintf(sz, "%s%s thread=%lu", szEvent, szStop, pdmds->ThreadId);
		}
#undef pdmds
		return TRUE;
	default:
		/* We don't know what this is */
		return FALSE;
	}
	if(dwNotification & DM_STOPTHREAD)
		strcat(sz, " stop");
	return TRUE;
}

void EnterSessionList(BOOL fWriteLock)
{
	if(fWriteLock) {
		/* We need to ensure that we have exclusive access to the list */
		KIRQL irqlSav;

		irqlSav = KfRaiseIrql(DISPATCH_LEVEL);
		KeResetEvent(&evtNotifyList);
		while(fUsingSessionList) {
			KeLowerIrql(irqlSav);
			KeWaitForSingleObject(&evtNotifyList, UserRequest, UserMode,
				FALSE, NULL);
			KfRaiseIrql(DISPATCH_LEVEL);
		}
		++fUsingSessionList;
	} else
		InterlockedIncrement(&fUsingSessionList);
}

void LeaveSessionList(void)
{
	PDMN_SESSION psess;
	PDMN_SESSION *ppsess;

	/* Try not to raise irql unless we think we need to */
	if(fPruneList && fUsingSessionList == 1) {
		KIRQL irqlSav = KfRaiseIrql(HIGH_LEVEL);
		if(0 == InterlockedDecrement(&fUsingSessionList)) {
			/* Free all of the sessions marked dead */
			ppsess = &psessFirst;
			while(*ppsess) {
				psess = *ppsess;
				if(psess->dwFlags & DMSESS_DEAD) {
					*ppsess = psess->psessNext;
					psess->dwSig = 0;
					psess->psessNext = psessFree;
					psessFree = psess;
				} else
					ppsess = &psess->psessNext;
			}
		}
		if(irqlSav <= DISPATCH_LEVEL && psessFirst) {
			/* Free the free list */
			psess = psessFree;
			psessFree = NULL;
			KeLowerIrql(DISPATCH_LEVEL);
			while(psess) {
				PDMN_SESSION psessNext = psess->psessNext;
				DmFreePool(psess);
				psess = psessNext;
			}
		}
		KfLowerIrql(irqlSav);
	} else
		InterlockedDecrement(&fUsingSessionList);
	if(KeGetCurrentIrql() <= DISPATCH_LEVEL && fUsingSessionList == 0)
		KeSetEvent(&evtNotifyList, 0, FALSE);
}

DWORD NotifyLocalComponents(DWORD dwNotification, DWORD dwParam)
{
	PDMN_SESSION psess;
	int ifn;
	DWORD dwNot = dwNotification & DM_NOTIFICATIONMASK;

	EnterSessionList(FALSE);
	for(psess = psessFirst; psess; psess = psess->psessNext) {
		if(!(psess->dwFlags & DMSESS_DEAD)) {
			ifn = psess->rgcfnNotify[dwNot];
			while(ifn--)
				(*psess->rgpfnNotify[dwNot][ifn])(dwNotification, dwParam);
		}
	}
	LeaveSessionList();
	return 0;
}

DWORD NotifyComponents(DWORD dwNotification, DWORD dwParam)
{
	int isock;
	char sz[512];
	int csockNotify;
	DWORD dwNot = dwNotification & DM_NOTIFICATIONMASK;
	KIRQL irql = KeGetCurrentIrql();

	/* We only let certain notifications go through at raised irql. */
	switch(dwNot) {
	case DM_CLOCKINT:
#if 0
	case DM_PROFINT:
#endif
		break;
	case DM_DEBUGSTR:
		if(irql == PASSIVE_LEVEL)
			break;
		if(irql <= DISPATCH_LEVEL) {
			/* Defer the print */
			PDMN_DEBUGSTR pdmds = (PDMN_DEBUGSTR)dwParam;
			PDFN pdfn;

			pdfn = DmAllocatePoolWithTag(sizeof *pdfn + pdmds->Length, 'nfdD');
			if(pdfn) {
				DWORD ef;

				pdfn->pdfnNext = NULL;
				pdfn->dmds.ThreadId = pdmds->ThreadId;
				pdfn->dmds.Length = pdmds->Length;
				pdfn->dmds.String = (PVOID)(pdfn + 1);
				memcpy(pdfn + 1, pdmds->String, pdmds->Length);
				QueueDfn(pdfn);
				SetupHalt(0);
			}
		}
		return 0;
	case DM_ASSERT:
		if(irql != PASSIVE_LEVEL)
			return 0;
		/* We need to grab the critical section now so that nobody gets a
		 * chance to interject between the assert strings and the final
		 * assert notification */
		KeEnterCriticalRegion();
		RtlEnterCriticalSection(&csNotify);
		break;
	default:
		if(irql != PASSIVE_LEVEL)
			return 0;
	}

	/* First we notify all local components */
	NotifyLocalComponents(dwNotification, dwParam);

	/* Then we notify all of the remotes */
	if(!FGetNotifySz(dwNotification, dwParam, sz)) {
		switch(dwNot) {
		case DM_ASSERT:
			SendDebugStrs(DM_ASSERT, (PDMN_DEBUGSTR)dwParam);
			sprintf(sz, "assert prompt thread=%d",
				((PDMN_DEBUGSTR)dwParam)->ThreadId);
			if(dwNotification & DM_STOPTHREAD)
				strcat(sz, " stop");
			break;
		case DM_DEBUGSTR:
			SendDebugStrs(dwNotification, (PDMN_DEBUGSTR)dwParam);
			return 0;
		case DM_NONE:
			/* This is just a keepalive event, only for the notification
			 * sockets */
			sprintf(sz, "null");
			break;
		default:
			/* We don't know what this is */
			return 0;
		}
	}
	csockNotify = 0;
	if(KeGetCurrentIrql() == PASSIVE_LEVEL) {
		/* We don't allow concurrent notifications in multiple threads */
		KeEnterCriticalRegion();
		RtlEnterCriticalSection(&csNotify);
		for(isock = 0; isock < MAX_NOTIFY_SOCKETS; ++isock)
			if(rgsockNotify[isock] != INVALID_SOCKET) {
				if(FPrintNotifySock(isock, sz))
					++csockNotify;
			}
		RtlLeaveCriticalSection(&csNotify);
		KeLeaveCriticalRegion();
	}
	if(dwNot == DM_ASSERT) {
		RtlLeaveCriticalSection(&csNotify);
		KeLeaveCriticalRegion();
	}
	return csockNotify;
}

struct TST {
	BOOL fStop;
	PKSYSTEM_ROUTINE pfn;
};

void FStartThread(struct TST *ptst, PKSTART_ROUTINE pfnStart, PVOID pvContext)
{
	DMN_CREATETHREAD dmct;
	DWORD dwNotification = DM_CREATETHREAD;
	PDMTD pdmtd = DmGetCurrentDmtd();

	/* We only notify for XAPI threads */
	if(PsGetCurrentThread()->Tcb.TlsData) {
		_asm cli
		ptst->fStop = g_dmi.Flags & DMIFLAG_BREAK;
		g_dmi.Flags &= ~DMIFLAG_BREAK;
		_asm sti
		ptst->pfn = pdmtd->SystemStartupRoutine;
		dmct.ThreadId = (DWORD)PsGetCurrentThread()->UniqueThread;
		dmct.StartAddress = pfnStart;
		// should we suppress the stop if we're going to break anyway?
		if(g_grbitStopOn & DMSTOP_CREATETHREAD) {
			dwNotification |= DM_STOPTHREAD;
			PrepareToStop();
		}
		NotifyComponents(dwNotification, (DWORD)&dmct);
		if(dwNotification & DM_STOPTHREAD)
			FStopAtException();
	}
	ASSERT(pdmtd);
	ASSERT(pdmtd->DebugFlags & DMFLAG_STARTTHREAD);
	pdmtd->DebugFlags &= ~DMFLAG_STARTTHREAD;
}

void EnterDebuggerDpc(PKDPC pdpc, PVOID pv1, PVOID pv2, PVOID pv3)
{
	fAllowKd = TRUE;
	/* Fool our exception handler into thinking the debugger is connected
	 * (we know it is, otherwise how would we be here) -- if something goes
	 * wrong, kd can always clean it up later */
	//*KdDebuggerNotPresent = FALSE;
	ExceptionsToKd();
}

BOOLEAN EnterDebugger(void)
{
	PLIST_ENTRY ple;
	PETHREAD pthr;
	PDMTD pdmtd;
	BOOLEAN fNoBreak = TRUE;

	ASSERT(KeGetCurrentIrql() >= DISPATCH_LEVEL);

	/* Walk the thread list and find out whether any threads have exceptions
	 * pending.  If so, we need to schedule a DPC to forward them */
	ple = pprocSystem->ThreadListHead.Flink;
	while(ple != &pprocSystem->ThreadListHead) {
		pthr = (PETHREAD)CONTAINING_RECORD(ple, KTHREAD, ThreadListEntry);
		ple = ple->Flink;
		pdmtd = (PDMTD)pthr->DebugData;
		if(pdmtd && pdmtd->ExceptionContext)
			fNoBreak = FALSE;
	}

	if(!fNoBreak)
		KeInsertQueueDpc(&dpcBreakIn, NULL, NULL);
	return fNoBreak;
}

/* 0x417419: stamp the service name into a long-form certificate */
static void DmpPatchCertServName(void)
{
    PDWORD pdwCert = *(PDWORD *)0x10118;

    if (pdwCert[0] > 0x1d3 && g_fServName)
        pdwCert[0x75] = g_dwServName;
}

/* ---- exception / debug-event dispatcher (retail 5849.4 0x412d58) ------- */
#define DMTRAP_BREAKPOINT       ((DWORD)0x80000003)
#define DMTRAP_SINGLE_STEP      ((DWORD)0x80000004)
#define DMTRAP_UNHANDLED        ((DWORD)0xC0000144)
#define DMBREAKPOINT_KDPRINT    0xc     /* 5849 numbering of the stack-trace event */

/* Crash-dump reason codes handed to DmpCrashDumpNow */
#define DMCRASH_BUGCHECK        2
#define DMCRASH_EXCEPTION       4
#define DMCRASH_BREAK           8
#define DMCRASH_ASSERT          0x10
#define DMCRASH_RIP             0x20
#define DMCRASH_STEP            0x40

/* 0x412c14: send a notification, optionally stopping the thread for it.
 * Returns nonzero when the thread stopped and the debugger consumed the
 * event (it was not redirected to kd). */
static BOOL DmpNotifyAndStop(DWORD dwNotify, PVOID pv, BOOL fStop)
{
    if (fStop) {
        dwNotify |= DM_STOPTHREAD;
        PrepareToStop();
    }
    NotifyComponents(dwNotify, (DWORD)pv);
    if (fStop) {
        FStopAtException();
        if (DmGetCurrentDmtd()->DebugFlags & DMFLAG_KDEXCEPT)
            fStop = FALSE;
    }
    return fStop;
}

/* 0x412c57: notification carrying a debug string; the string ends at the
 * first newline. */
static BOOL DmpNotifyStringAndStop(DWORD dwNotify, LPSTR sz, BOOL fStop)
{
    DMN_DEBUGSTR dmds;

    dmds.ThreadId = (DWORD)PsGetCurrentThread()->UniqueThread;
    if (dmds.ThreadId == 0)
        dmds.ThreadId = 1;
    dmds.String = sz;
    dmds.Length = 0;
    while (sz[dmds.Length] && sz[dmds.Length] != '\n')
        ++dmds.Length;
    return DmpNotifyAndStop(dwNotify, &dmds, fStop);
}

/* 0x412c9c / 0x412cfa: tell the debugger we could not stop */
static void DmpNotifyCannotStop(PCONTEXT pcr, LPCSTR szFmt, LPCSTR szTag)
{
    char sz[0x40];
    DMN_DEBUGSTR dmds;

    sprintf(sz, szFmt, pcr->Eip);
    dmds.ThreadId = (DWORD)PsGetCurrentThread()->UniqueThread;
    if (dmds.ThreadId == 0)
        dmds.ThreadId = 1;
    dmds.String = sz;
    dmds.Length = strlen(sz);
    NotifyComponents(DM_DEBUGSTR, (DWORD)&dmds);
}

BOOLEAN TrapHandler(PEXCEPTION_TRAP pexc)
{
    PEXCEPTION_RECORD per = pexc->ExceptionRecord;
    PCONTEXT pcr = pexc->ContextRecord;
    DMTD *pdmtd = DmGetCurrentDmtd();
    BOOL fHaveKd = fAllowKd && !*KdDebuggerNotPresent;
    BOOL fCanStop = FALSE;
    BOOL fReentered = FALSE;
    BOOL fHandled = FALSE;
    BOOLEAN fRet = TRUE;
    DWORD dwCrash = 0;
    ULONG ulDr6;

    ulDr6 = DwExchangeDr6(0);

    if (g_dmi.Flags & DMIFLAG_BUGCHECK) {
        dwCrash = DMCRASH_BUGCHECK;
        goto finish;
    }

    if (pdmtd) {
        if (pdmtd->ExceptionContext == NULL) {
            fCanStop = KeGetCurrentIrql() == PASSIVE_LEVEL &&
                KeGetCurrentThread()->TlsData != NULL;
            pdmtd->DebugFlags &= ~DMFLAG_KDEXCEPT;
            pdmtd->ExceptionRecord = per;
            pdmtd->ExceptionContext = pcr;
            pdmtd->ExceptionDr6 = ulDr6;
        } else {
            fReentered = TRUE;
            if (per->ExceptionCode == DMTRAP_BREAKPOINT &&
                per->ExceptionInformation[0] == BREAKPOINT_BREAK) {
                /* A breakpoint inside the debugger itself.  If the old irql
                 * allowed us to search the breakpoint list and this is one
                 * of ours, just disable it. */
                KIRQL irqlSav;

                KeRaiseIrql(HIGH_LEVEL, &irqlSav);
                if (irqlSav < HIGH_LEVEL && FIsBreakpoint((BYTE *)pcr->Eip)) {
                    DisableBreakpoint((BYTE *)pcr->Eip);
                    fHandled = TRUE;
                }
                KeLowerIrql(irqlSav);
                goto finish;
            }
        }
    }

    if (per->ExceptionCode == DMTRAP_BREAKPOINT) {
        DWORD dwEipSav;
        DMN_DEBUGSTR dmds;
        BOOL fStop;

        switch (per->ExceptionInformation[0]) {
        case BREAKPOINT_BREAK: {
            DMN_BREAK dmnbr;
            BOOL fOurBP = FIsBreakpoint((BYTE *)pcr->Eip);

            if (!fOurBP) {
                if (!fCanStop)
                    dwCrash = DMCRASH_BREAK;
            } else if (!fCanStop) {
                ResumeAfterBreakpoint(pcr);
                DmpNotifyCannotStop(pcr, "BP(cannot stop): addr=0x%0.8x\n", NULL);
                fHandled = TRUE;
                goto finish;
            }
            dmnbr.Address = (void *)pcr->Eip;
            dmnbr.ThreadId = (DWORD)PsGetCurrentThread()->UniqueThread;
            fStop = !((!fOurBP && fHaveKd) || !fCanStop);
            fHandled = DmpNotifyAndStop(DM_BREAK, &dmnbr, fStop);
            if (fOurBP || fHandled)
                ResumeAfterBreakpoint(pcr);
            goto finish;
        }

        case BREAKPOINT_PRINT:
            dmds.ThreadId = (DWORD)PsGetCurrentThread()->UniqueThread;
            if (dmds.ThreadId == 0)
                dmds.ThreadId = 1;
            dmds.Length = ((PSTRING)per->ExceptionInformation[1])->Length;
            dmds.String = ((PSTRING)per->ExceptionInformation[1])->Buffer;
            fStop = (g_grbitStopOn & DMSTOP_DEBUGSTR) && fCanStop;
            fHandled = DmpNotifyAndStop(DM_DEBUGSTR, &dmds, fStop);
            goto finish;

        case BREAKPOINT_LOAD_SYMBOLS:
            {
            DMN_MODLOAD dmml;
            ANSI_STRING *pasz = (ANSI_STRING *)per->ExceptionInformation[1];
            KD_SYMBOLS_INFO *pkdsi = (KD_SYMBOLS_INFO *)per->ExceptionInformation[2];

            strncpy(dmml.Name, pasz->Buffer, pasz->Length);
            dmml.Name[pasz->Length] = 0;
            dmml.BaseAddress = pkdsi->BaseOfDll;
            dmml.Size = pkdsi->SizeOfImage;
            dmml.CheckSum = pkdsi->CheckSum;
            dmml.TimeStamp = 0;

            if (dmml.BaseAddress == XeImageHeader() ||
                (MmDbgReadCheck(&XeImageHeader()->NtBaseOfDll) &&
                dmml.BaseAddress == XeImageHeader()->NtBaseOfDll)) {
                FixupBistroImage();
                DmpMemTrackTitleLoad();
                DmpPatchCertServName();
                dmml.Flags = DwXmhFlags(&dmml);
                g_fTitleImageLoaded = TRUE;
            } else {
                dmml.Flags = 0;
            }
            NotifyComponents(DM_MODLOAD, (DWORD)&dmml);
            }
            goto finish;

        case BREAKPOINT_RTLASSERT:
            dwEipSav = pcr->Eip;
            dmds.ThreadId = (DWORD)PsGetCurrentThread()->UniqueThread;
            if (dmds.ThreadId == 0)
                dmds.ThreadId = 1;
            dmds.Length = ((PSTRING)per->ExceptionInformation[1])->Length;
            dmds.String = ((PSTRING)per->ExceptionInformation[1])->Buffer;
            fStop = !fHaveKd && fCanStop;
            if (!fStop)
                dwCrash = DMCRASH_ASSERT;
            fHandled = DmpNotifyAndStop(DM_ASSERT, &dmds, fStop);
            if (fHandled && pcr->Eip == dwEipSav)
                ++pcr->Eip;         /* skip the breakpoint */
            goto finish;

        case BREAKPOINT_RIP:
            dwEipSav = pcr->Eip;
            fStop = !fHaveKd && fCanStop;
            if (!fStop)
                dwCrash = DMCRASH_RIP;
            fHandled = DmpNotifyStringAndStop(DM_RIP, (LPSTR)per->ExceptionInformation[1], fStop);
            if (fHandled && pcr->Eip == dwEipSav)
                ++pcr->Eip;
            goto finish;

        case BREAKPOINT_LOAD_XESECTION:
            {
            DMN_SECTIONLOAD dmsl;

            DmslFromXsh((PXBEIMAGE_SECTION)per->ExceptionInformation[1], &dmsl);
            NotifyComponents(DM_SECTIONLOAD, (DWORD)&dmsl);
            EnableBreakpointsInRange((PBYTE)dmsl.BaseAddress,
                (PBYTE)dmsl.BaseAddress + dmsl.Size, TRUE);
            }
            goto finish;

        case BREAKPOINT_UNLOAD_XESECTION:
            {
            DMN_SECTIONLOAD dmsl;

            DmslFromXsh((PXBEIMAGE_SECTION)per->ExceptionInformation[1], &dmsl);
            DisableBreakpointsInRange((PBYTE)dmsl.BaseAddress,
                (PBYTE)dmsl.BaseAddress + dmsl.Size);
            NotifyComponents(DM_SECTIONUNLOAD, (DWORD)&dmsl);
            }
            goto finish;

        case DMBREAKPOINT_KDPRINT:
            if (g_fStackTrace) {
                dwEipSav = pcr->Eip;
                fStop = (g_grbitStopOn & DMSTOP_STACKTRACE) && fCanStop;
                fHandled = DmpNotifyStringAndStop(DM_STACKTRACE, (LPSTR)per->ExceptionInformation[1], fStop);
                if (!fHandled) {
                    per->ExceptionInformation[0] = DMTRAP_BREAKPOINT;
                    if (!fStop)
                        dwCrash = DMCRASH_BREAK;
                } else if (pcr->Eip == dwEipSav) {
                    ++pcr->Eip;
                }
                goto finish;
            }
            /* nobody wants the stack trace: treat as an ordinary exception */
            per->ExceptionCode = DMTRAP_UNHANDLED;
            break;

        default:
            goto finish;
        }
    }

    if (per->ExceptionCode == DMTRAP_SINGLE_STEP) {
        DMN_DATABREAK dmdb;
        DMN_BREAK dmbr;

        if (FMatchDataBreak(ulDr6, &dmdb)) {
            /* a real hardware data breakpoint */
            dmdb.Address = (PVOID)pcr->Eip;
            dmdb.ThreadId = (DWORD)PsGetCurrentThread()->UniqueThread;
            if (!fCanStop)
                dwCrash = DMCRASH_STEP;
            fHandled = DmpNotifyAndStop(DM_DATABREAK, &dmdb, fCanStop);
            goto finish;
        }
        if (FBreakTrace(pcr)) {
            /* running past a breakpoint */
            fHandled = TRUE;
            goto finish;
        }
        dmbr.Address = (PVOID)pcr->Eip;
        dmbr.ThreadId = (DWORD)PsGetCurrentThread()->UniqueThread;
        {
            BOOL fStop = !fHaveKd && fCanStop;

            fHandled = DmpNotifyAndStop(DM_SINGLESTEP, &dmbr, fStop);
            if (fStop || !*KdDebuggerNotPresent /* kd present */)
                goto finish;
        }
        if (ulDr6 & 0xf) {
            dwCrash = DMCRASH_STEP;
            goto finish;
        }
        DmpNotifyCannotStop(pcr, "SS(cannot stop): addr=0x%0.8x\n", NULL);
        fHandled = TRUE;
        goto finish;
    }

    /* an ordinary exception */
    {
        DMN_EXCEPTION dme;
        BOOL fStop = !fHaveKd && fCanStop &&
            (pexc->SecondChance || (g_grbitStopOn & DMSTOP_FCE));
        DWORD dwNotify = DM_EXCEPTION;
        BOOL fException;

        if (pexc->SecondChance && !fStop)
            dwCrash = DMCRASH_EXCEPTION;
        dme.ThreadId = (DWORD)PsGetCurrentThread()->UniqueThread;
        dme.Code = per->ExceptionCode;
        dme.Address = per->ExceptionAddress;
        dme.Flags = per->ExceptionFlags & EXCEPTION_NONCONTINUABLE ? DM_EXCEPT_NONCONTINUABLE : 0;
        if (!pexc->SecondChance) {
            dme.Flags |= DM_EXCEPT_FIRSTCHANCE;
            if (fStop)
                pdmtd->DebugFlags |= DMFLAG_FCE;
        }
        if (dme.Code == EXCEPTION_ACCESS_VIOLATION) {
            dme.Information[0] = per->ExceptionInformation[0];
            dme.Information[1] = per->ExceptionInformation[1];
        } else {
            dme.Information[0] = per->NumberParameters;
            dme.Information[1] = (DWORD)&per->ExceptionInformation[0];
        }
        if (fStop) {
            dwNotify |= DM_STOPTHREAD;
            PrepareToStop();
        }
        NotifyComponents(dwNotify, (DWORD)&dme);
        if (fStop) {
            fException = FStopAtException();
            fRet = !fException;
            if (!(pdmtd->DebugFlags & DMFLAG_KDEXCEPT))
                fHandled = TRUE;
        }
    }

finish:
    if (pdmtd && !fReentered) {
        pdmtd->DebugFlags &= ~DMFLAG_FCE;
        pdmtd->ExceptionContext = NULL;
        pdmtd->ExceptionRecord = NULL;
    }
    if (!fHandled) {
        if (*KdDebuggerNotPresent && dwCrash != 0 && (g_dwDbgOptions & 1))
            DmpCrashDumpNow(dwCrash, (DWORD)per, (DWORD)pcr);
        fRet = (*pfnKdpTrap)(pexc->TrapFrame, pexc->ExceptionFrame, per, pcr,
            pexc->SecondChance);
        /* kd may have stomped on our hardware breakpoints */
        SyncHwbps();
    }
    DwExchangeDr6(0);
    return fRet;
}

BOOLEAN DmTrapHandler(PKTRAP_FRAME ptf, PKEXCEPTION_FRAME pef,
	PEXCEPTION_RECORD per, PCONTEXT pcr, BOOLEAN fSecondChance)
{
    DMTD *pdmtd = DmGetCurrentDmtd();
    if(pdmtd)
        return (BOOLEAN)CallOnStack(TrapHandler, &pdmtd->ExceptionStack, &ptf);
    else
        return TrapHandler((PEXCEPTION_TRAP)&ptf);
}

void SetupKernelNotifier(DWORD dw, PDMN_SESSION psess)
{
	BOOL fInstall = FALSE;
	PVOID *ppvKernelFunc;
	PVOID pvFunc;

	switch(dw) {
	case DM_CLOCKINT:
		ppvKernelFunc = g_dmi.ClockIntRoutine;
		pvFunc = ClockInt;
		break;
#if 0
	case DM_PROFINT:
		ppvKernelFunc = g_dmi.ProfIntRoutine;
		pvFunc = ProfInt;
		break;
#endif
	case DM_THREADSWITCH:
		ppvKernelFunc = g_dmi.CtxSwapNotifyRoutine;
		pvFunc = CtxSwap;
		break;
	default:
		ppvKernelFunc = NULL;
		break;
	}

	if(ppvKernelFunc) {
		while(psess) {
			if(!(psess->dwFlags & DMSESS_DEAD) && psess->rgcfnNotify[dw])
				fInstall = TRUE;
			psess = psess->psessNext;
		}
		*ppvKernelFunc = fInstall ? pvFunc : NULL;
	}
}

HRESULT DmOpenNotificationSession(DWORD dwFlags, PDMN_SESSION *ppsess)
{
	KIRQL irqlSav;

	if (!ppsess)
		return E_INVALIDARG;

	irqlSav = KeGetCurrentIrql();
	ASSERT(irqlSav == PASSIVE_LEVEL);
	*ppsess = DmAllocatePoolWithTag(sizeof(DMN_SESSION), 'snmd');
	if(!*ppsess)
		return E_OUTOFMEMORY;
	EnterSessionList(TRUE);
	RtlZeroMemory(*ppsess, sizeof(DMN_SESSION));
	(*ppsess)->dwFlags = dwFlags;
	(*ppsess)->dwSig = 'xnot';
	(*ppsess)->psessNext = psessFirst;
	psessFirst = *ppsess;
	LeaveSessionList();
	KeLowerIrql(irqlSav);
	return XBDM_NOERR;
}

HRESULT DmCloseNotificationSession(PDMN_SESSION psess)
{
	PDMN_SESSION *ppsess;

	if (!psess || psess->dwSig != 'xnot')
		return E_INVALIDARG;

	EnterSessionList(FALSE);
	psess->dwFlags |= DMSESS_DEAD;
	fPruneList = TRUE;
	LeaveSessionList();

	return XBDM_NOERR;
}

HRESULT DmNotify(PDMN_SESSION psess, DWORD dw, PDM_NOTIFY_FUNCTION pfnHandler)
{
	HRESULT hr;
	PDMN_SESSION psessSav;
	KIRQL irqlSav;

	if (!psess || psess->dwSig != 'xnot')
		return E_INVALIDARG;

	irqlSav = KeGetCurrentIrql();
	ASSERT(irqlSav == PASSIVE_LEVEL);
	dw &= DM_NOTIFICATIONMASK;
	EnterSessionList(TRUE);
	/* Temporarily unhook the notification list */
	psessSav = psessFirst;
	psessFirst = NULL;
	if (dw == DM_NONE) {
		if(pfnHandler) {
			/* We need to remove this handler from all of the lists */
			while(++dw <= DM_NOTIFYMAX) {
				int ifn;

				for(ifn = 0; ifn < psess->rgcfnNotify[dw]; ++ifn)
					if(psess->rgpfnNotify[dw][ifn] == pfnHandler)
						psess->rgpfnNotify[dw][ifn--] =
							psess->rgpfnNotify[dw][--psess->rgcfnNotify[dw]];
				SetupKernelNotifier(dw, psessSav);
			}
		} else {
			/* We need to empty all lists */
			while(++dw <= DM_NOTIFYMAX) {
				psess->rgcfnNotify[dw] = 0;
				SetupKernelNotifier(dw, psessSav);
			}
		}
		hr = XBDM_NOERR;
	} else if(dw <= DM_NOTIFYMAX && pfnHandler) {
		int ifn;

		for(ifn = psess->rgcfnNotify[dw]; ifn--; )
			if(psess->rgpfnNotify[dw][ifn] == pfnHandler)
				break;
		if(ifn < 0) {
			if(psess->rgcfnNotify[dw] == MAX_NOTIFY) {
				hr = E_OUTOFMEMORY;
				pfnHandler = NULL;
			} else {
				psess->rgpfnNotify[dw][psess->rgcfnNotify[dw]++] = pfnHandler;
				SetupKernelNotifier(dw, psessSav);
			}
		} else
			pfnHandler = NULL;
		if(dw == DM_EXEC && pfnHandler)
			/* This is a special case and every new handler has to be
			 * immediately informed of the current state, if
			 * available */
			(*pfnHandler)(dw, dwExecState);
		hr = XBDM_NOERR;
	} else
		hr = E_INVALIDARG;
	psessFirst = psessSav;
	LeaveSessionList();
	KeLowerIrql(irqlSav);
	return hr;
}

HRESULT DmRegisterNotificationProcessor(PDMN_SESSION psess, LPCSTR sz,
	PDM_EXT_NOTIFY_FUNCTION pfn)
{
    int ich;
	int ienh;
	ENH *penh;
	HRESULT hr;
	PDMN_SESSION psessSav;
	KIRQL irqlSav;

	if (!psess || psess->dwSig != 'xnot')
		return E_INVALIDARG;
    if(pfn && !sz)
        return E_INVALIDARG;

	irqlSav = KeGetCurrentIrql();
	ASSERT(irqlSav == PASSIVE_LEVEL);
	EnterSessionList(TRUE);
	/* Temporarily unhook the notification list */
	psessSav = psessFirst;
	psessFirst = NULL;
    if(!pfn) {
        /* We're unregistering.  If we have a string, then only unhook those
         * handlers that match the string */
        if(sz)
            for(ich = 0; sz[ich]; ++ich);
        for(ienh = 0; ienh < MAX_ENH; ++ienh) {
            if(psess->rgpenh[ienh]) {
                if(sz && !FEqualRgch(psess->rgpenh[ienh]->szExtName, sz, ich))
                    continue;
                DmFreePool(psess->rgpenh[ienh]);
                psess->rgpenh[ienh] = NULL;
            }
        }
        penh = NULL;
		hr = XBDM_NOERR;
    } else {
	    /* Let's find somewhere to put it */
	    penh = DmAllocatePoolWithTag(sizeof *penh, 'hcmd');
	    if(!penh)
		    hr = E_OUTOFMEMORY;
	    else {
		    for(ienh = 0; ienh < MAX_ENH; ++ienh)
			    if(!psess->rgpenh[ienh])
				    break;
		    if(ienh < MAX_ENH) {
			    int ich;

			    for(ich = 0; sz[ich] && ich < sizeof penh->szExtName - 1; ++ich)
				    penh->szExtName[ich] = sz[ich];
			    if(sz[ich])
				    hr = E_INVALIDARG;
			    else {
				    penh->szExtName[ich] = 0;
				    penh->pfnHandler = pfn;
				    psess->rgpenh[ienh] = penh;
				    penh = NULL;
				    hr = XBDM_NOERR;
			    }
		    } else
			    hr = E_OUTOFMEMORY;
	    }
    }
	psessFirst = psessSav;
	if(penh)
		DmFreePool(penh);
	LeaveSessionList();
	KeLowerIrql(irqlSav);
	return hr;
}

DMHRAPI DmSendNotificationString(LPCSTR sz)
{
	int ich;
	int ienh;
	int isock;
	PDMN_SESSION psess;

	if (!sz)
		return E_INVALIDARG;

	/* Make sure this is directed at somebody */
	for(ich = 0; sz[ich] != '!'; ++ich)
		if(sz[ich] == ' ' || sz[ich] < ' ')
			return E_INVALIDARG;

	/* Send this to anybody who's asked for it */
	EnterSessionList(FALSE);
	for(psess = psessFirst; psess; psess = psess->psessNext) {
		if(!(psess->dwFlags & DMSESS_DEAD)) {
			for(ienh = 0; ienh < MAX_ENH; ++ienh)
				if(psess->rgpenh[ienh] && FEqualRgch(sz,
						psess->rgpenh[ienh]->szExtName, ich))
					psess->rgpenh[ienh]->pfnHandler(sz);
		}
	}
	LeaveSessionList();

	/* Now send this over the network */
	if(KeGetCurrentIrql() == PASSIVE_LEVEL) {
		KeEnterCriticalRegion();
		RtlEnterCriticalSection(&csNotify);
		for(isock = 0; isock < MAX_NOTIFY_SOCKETS; ++isock)
			if(rgsockNotify[isock] != INVALID_SOCKET)
				FPrintNotifySock(isock, sz);
		RtlLeaveCriticalSection(&csNotify);
		KeLeaveCriticalRegion();
	}
	return XBDM_NOERR;
}

void ClockInt(PKTRAP_FRAME ptf)
{
	/* Send this to local components only */
	NotifyLocalComponents(DM_CLOCKINT, 0);
}

#if 0
void ProfInt(PKTRAP_FRAME ptf)
{
	DMN_PROFINT dmpi;

	/* Send this to local components only, and only if we think we're
	 * profiling */
	if(g_dmi.Profiling) {
		dmpi.SegCs = (USHORT)ptf->SegCs;
		dmpi.EFlags = ptf->EFlags;
		dmpi.Eip = ptf->Eip;
		NotifyLocalComponents(DM_PROFINT, (DWORD)&dmpi);
	}
}
#endif

void __fastcall CtxSwap(DWORD tidOld, DWORD tidNew)
{
	DMN_THREADSWITCH dmts;

	/* Send this to local components only */
	dmts.OldThreadId = tidOld;
	dmts.NewThreadId = tidNew;
	NotifyLocalComponents(DM_THREADSWITCH, (DWORD)&dmts);
}

/* Are we, or the debugger, in the middle of something on the hard disk? */
static BOOL FDebugDiskBusy(void)
{
    ULONG flSave;
    BOOL fBusy;
    PIRP pirp;
    PETHREAD pthr;
    PDMTD pdmtd;

    /* 5849 offsets used by the prebuilt */
    _Static_assert(__builtin_offsetof(IDE_CHANNEL_OBJECT, CurrentIrp) == 0x20, "CurrentIrp");
    _Static_assert(__builtin_offsetof(IRP, Tail.Overlay.Thread) == 0x50, "Thread");
    _Static_assert(__builtin_offsetof(ETHREAD, DebugData) == 0x13c, "DebugData");
    _Static_assert(__builtin_offsetof(DMTD, DebugFlags) == 0x14, "DebugFlags");

    __asm__ volatile("pushfl\n\tpopl %0\n\tcli" : "=r"(flSave) : : "memory");
    fBusy = g_fDebugging;
    if(!fBusy && (pirp = IdexChannelObject->CurrentIrp) != NULL &&
        (pthr = pirp->Tail.Overlay.Thread) != NULL &&
        (pdmtd = (PDMTD)pthr->DebugData) != NULL &&
        (pdmtd->DebugFlags & DMFLAG_DEBUGTHREAD))
    {
        fBusy = TRUE;
    }
    __asm__ volatile("pushl %0\n\tpopfl" : : "r"(flSave) : "memory", "cc");
    return fBusy;
}

/* 0x4137bf */
void PrepareToReboot(BOOL fReboot)
{
    extern LONG g_LopMode;
    int isock;
    SOCKET s;

    /* Tell everybody we're rebooting */
	NotifyComponents(DM_EXEC, DMN_EXEC_REBOOT);

    /* Stop the command server and any profiling session */
    StopServ();
    DmLopStop(g_LopMode);

    /* The dashboard may have just moved xE: */
    if(szIniName[0] == FIXED_DEVKIT)
        ApplyDevkitDrive();

    /* Take the ini file lock and keep it, so nobody can write the file from
     * here until we've rebooted */
    RtlEnterCriticalSection(&csIniFile);
    if(g_fIniDirty) {
        fReboot = TRUE;
        WriteIniFile();
    }

    if(fReboot) {
        /* Stop all XAPI threads and wait for pending I/O to complete */
        DoStopGo(FALSE);
        Sleep(400);
    } else if(FDebugDiskBusy())
        Sleep(200);

    /* Reset all notification connections */
    for(isock = 0; isock < MAX_NOTIFY_SOCKETS; ++isock) {
        s = InterlockedExchange(&rgsockNotify[isock], INVALID_SOCKET);
        if(s != INVALID_SOCKET) {
            BOOL f = TRUE;
            setsockopt(s, IPPROTO_TCP, TCP_DMABORT, (PVOID)&f, sizeof f);
        }
    }

    /* Clean up our state */
	RemoveAllBreakpoints();
    DmEnableGPUCounter(FALSE);
}

void ReportDoubleFault(void)
{
	DMN_EXCEPTION dme;
	DMTD *pdmtd = DmGetCurrentDmtd();
	EXCEPTION_RECORD er;
	PCONTEXT pctx;

	/* We need to advertise the context we extracted.  But if we already have
	 * a saved context, then we probably overflowed the stack while preparing
	 * to notify of some other exception.  We'll turn it into a stack overflow
	 * but we'll use the old context */
	if(pdmtd) {
		if(!pdmtd->ExceptionContext)
			pdmtd->ExceptionContext = &ctxDF;
		pctx = pdmtd->ExceptionContext;
	} else
		pctx = &ctxDF;

	/* We're going to report this as stack overflow */
	dme.ThreadId = (DWORD)PsGetCurrentThread()->UniqueThread;
	dme.Code = STATUS_STACK_OVERFLOW;
	dme.Address = (PVOID)pctx->Eip;
	dme.Flags = DM_EXCEPT_NONCONTINUABLE;

	/* We need to make sure we have an exception record around as well */
	RtlZeroMemory(&er, sizeof er);
	er.ExceptionCode = dme.Code;
	er.ExceptionFlags = EXCEPTION_NONCONTINUABLE;
	er.ExceptionAddress = dme.Address;
	if(pdmtd)
		pdmtd->ExceptionRecord = &er;

	/* If this thread can't be stopped, all we can do is write a crash dump */
	if(KeGetCurrentIrql() != PASSIVE_LEVEL || !pdmtd ||
		KeGetCurrentThread()->TlsData == NULL)
	{
		DmpCrashDumpNow(DMCRASH_EXCEPTION, (DWORD)&er, (DWORD)pctx);
		return;
	}

	/* We don't want to be able to continue this thread, but we don't want to
	 * upset anybody who tries, so we'll just continually report this
	 * exception */
	for(;;) {
		PrepareToStop();
		NotifyComponents(DM_EXCEPTION | DM_STOPTHREAD, (DWORD)&dme);
		FStopAtException();
	}
}

BOOLEAN CanDebugDF(KTSS *ptss)
{
	/* We've only gotten here if we actually are prepared to handle the
	 * double fault, so we should be able copy out the context and set up
	 * the handler.  But if we're supposed to let kd handle reporting, then we
	 * just give it up */
	if(fAllowKd && !*KdDebuggerNotPresent)
		return FALSE;

	/* We've got to figure out whether we'll be able to do anything with this
	 * even if we can report */
	if(KeGetCurrentIrql() != PASSIVE_LEVEL || DmGetCurrentDmtd() == NULL)
		return FALSE;

	/* For now, no FP registers */
	ctxDF.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
#define GR(reg) (ctxDF.reg = ptss->reg)
	GR(Eip);
	GR(Esp);
	GR(Ebp);
	GR(EFlags);
	ctxDF.SegCs = ptss->Cs;
	ctxDF.SegSs = ptss->Ss;

	GR(Eax);
	GR(Ebx);
	GR(Ecx);
	GR(Edx);
	GR(Esi);
	GR(Edi);
#undef GR

	/* Now we set up to actually report the double fault */
	ptss->Esp = (ULONG)(rgbDFStack + (sizeof(rgbDFStack) - 1));
	ptss->Ebp = 0;
	ptss->Eip = (ULONG)ReportDoubleFault;
	return TRUE;
}

/* Layouts of the xnet config blocks as used by the 5849 xnet library
 * (offsets taken from retail xbdm 0x41389f).  The 492-byte params block has
 * its flags at +0x40 and the static ip/mask/gateway/dns at +0x48..+0x58. */
typedef struct {
    BYTE abHead[0x40];
    DWORD dwFlags;                  /* +0x40 */
    DWORD dwPad;                    /* +0x44 */
    ULONG ina, inaMask, inaGateway; /* +0x48 */
    ULONG inaDnsPrimary, inaDnsSecondary;
    BYTE abTail[492 - 0x5c];
} XNETCFGPARAMS;
typedef struct {
    DWORD dwFlags;
    ULONG ina, inaMask, inaGateway;
    BYTE abRest[512];               /* room for any library revision */
} XNETCFGSTATUS;
INT __stdcall XNetConfig(const XNETCFGPARAMS *, DWORD);
INT __stdcall XNetGetConfigStatus(XNETCFGSTATUS *);
#define DMTELL_NETREINIT 0xd

/* Port of retail 0x41389f: push the debugger's static ip settings to xnet */
void DmpNetReinit(void)
{
    XNETCFGPARAMS xncp;
    XNETCFGSTATUS xncs;

    memset(&xncs, 0, sizeof(xncs));
    memset(&xncp, 0, sizeof(xncp));
    if(g_dwNetUse) {
        xncp.dwFlags = 0xc;
        xncp.ina = g_ulDbgIP;
        xncp.inaMask = g_dwNetSubnet;
        xncp.inaGateway = g_dwNetGateway;
    }
    XNetConfig(&xncp, 0);
}

/* Port of retail 0x409c48 */
static void DmpHoldIniFile(void)
{
    if(!(g_dmi.Flags & DMIFLAG_CDBOOT) && g_fFinishedLoadingIniFile) {
        HANDLE h;
        RtlEnterCriticalSection(&csIniFile);
        if(g_hIniFile)
            NtClose(g_hIniFile);
        if(NT_SUCCESS(FCreateFile(&h, GENERIC_WRITE | SYNCHRONIZE, szIniName, NULL, 0, 0,
                FILE_OVERWRITE_IF, FILE_SYNCHRONOUS_IO_NONALERT)))
            g_hIniFile = h;
        else
            g_hIniFile = NULL;
        g_fIniFrozen = TRUE;
        RtlLeaveCriticalSection(&csIniFile);
    }
}

ULONG TellDebugger(ULONG ulCode, PVOID pvData)
{
	switch(ulCode)
	{
	case DMTELL_ENTERDEBUGGER:
		EnterDebugger();
		break;
	case DMTELL_REBOOT:
		PrepareToReboot((BOOL)pvData);
		break;
	case DMTELL_MAPDRIVE:
#define pdr ((PDMDRIVE)pvData)
		MapDebugDrive(pdr->Drive, pdr->Path);
		break;
#undef pdr
	case DMTELL_FRAMECOUNT:
		g_dmgd.FrameCounter = pvData;
		break;
	case DMTELL_GPUPERF:
		g_dmgd.PerfCounters = pvData;
		return SUCCEEDED(DmEnableGPUCounter(pvData != NULL));
	case DMTELL_REGISTERPERFCOUNTER:
		{
			PDMREGISTERPERFCOUNTERPARAMBLOCK pB = (PDMREGISTERPERFCOUNTERPARAMBLOCK) pvData;
			return SUCCEEDED(DmRegisterPerformanceCounter(pB->szName, pB->dwType, pB->pvArg));
		}
	case DMTELL_UNREGISTERPERFCOUNTER:
		{
			return SUCCEEDED(DmUnregisterPerformanceCounter((LPCCH) pvData));
		}
    case DMTELL_SETDBGIP:
        if(pvData)
            g_ulDbgIP = (ULONG)pvData;
        g_dwNetUse = (pvData != NULL);
        // flush the data
        WriteIniFile();
        // fall through
    case DMTELL_GETDBGIP:
        return g_dwNetUse ? g_ulDbgIP : 0;
    case 10:    /* allocation tracking: insert (5849) */
        return DmpAllocTrackInsert(3, ((PVOID *)pvData)[0], ((SIZE_T *)pvData)[1], (USHORT)((PBYTE)pvData)[8]);
    case 11:    /* allocation tracking: remove (5849) */
        return DmpAllocTrackRemove(((PVOID *)pvData)[0], ((SIZE_T *)pvData)[1], (USHORT)((PBYTE)pvData)[8]);
    case 12:
        return DmIsDebuggerPresent();
    case 14:
        g_dwNetUse = (DWORD)pvData;
        WriteIniFile();
    case 15:
        return g_dwNetUse;
    case 16:
        g_ulDbgIP = (ULONG)pvData;
        WriteIniFile();
    case 17:
        return g_ulDbgIP;
    case 18:
        g_dwNetSubnet = (DWORD)pvData;
        WriteIniFile();
    case 19:
        return g_dwNetSubnet;
    case 20:
        g_dwNetGateway = (DWORD)pvData;
        WriteIniFile();
    case 21:
        return g_dwNetGateway;
    case DMTELL_NETREINIT:      /* 0xd: re-apply the static network config */
        DmpNetReinit();
        break;
    case 0x16:                  /* current XNet IP address / mask / gateway */
    case 0x17:
    case 0x18:
        {
            XNETCFGSTATUS xncs;
            XNetGetConfigStatus(&xncs);
            return ulCode == 0x16 ? xncs.ina : ulCode == 0x17 ? xncs.inaMask : xncs.inaGateway;
        }
    case 0x19:                  /* re-open the ini file and freeze updates */
        DmpHoldIniFile();
        break;
    case 0x1a:                  /* GetProcAddress(module, export) */
        {
            PLDR_DATA_TABLE_ENTRY pldte = PldteGetModule(((LPCSTR *)pvData)[0], TRUE);
            PVOID pvProc;
            if(!pldte || FAILED(DmGetProcAddress((HANDLE)pldte, ((LPCSTR *)pvData)[1], &pvProc)))
                return 0;
            return (ULONG)pvProc;
        }
    case 0x1b:                  /* ask the current thread to halt */
        {
            DMTD *pdmtd;
            if(KeGetCurrentIrql() == PASSIVE_LEVEL ||
                (fAllowKd && !*KdDebuggerNotPresent))
                return 1;
            pdmtd = (DMTD *)PsGetCurrentThread()->DebugData;
            if(pdmtd) {
                pdmtd->DebugFlags |= DMFLAG_HALTTHREAD;
                SetupHalt(0);
            }
        }
        break;
	}

	return 0;
}
