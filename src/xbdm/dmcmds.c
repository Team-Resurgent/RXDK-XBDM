/*
 * dmcmds.c - command handlers added in xbdm 5849 relative to the 4400 source.
 * Reconstructed from the 5849.4 binary (handler addresses in comments).
 */
#include "dmp.h"
#include "dmext.h"
#include <stdio.h>
#include <string.h>

#ifdef DeleteFile
#undef DeleteFile
#endif
#define NEW_BUF_SIZE 0x4000

/* ---- state shared with the ini reader/writer --------------------------- */
DWORD g_dwDbgOptions = 3;       /* 0x44e350: bit0 crashdump, bit1 dpctrace */
BOOL  g_fServName;              /* 0x458350 */
DWORD g_dwServName;             /* 0x45834c */
DWORD g_dwPid;                  /* 0x4598b0 */

extern HRESULT DmpGetDebugInfo(PVOID base, DWORD *out);   /* lopx.c (0x41c087) */

/* "dmversion" 0x41131b */
HRESULT HrDmVersion(LPCSTR sz, LPSTR szResp, DWORD cchResp, PDM_CMDCONT pdmcc)
{
    const char *v = "1.00.5849.4";
    LPSTR p = szResp;
    DWORD n = cchResp;
    if (n) {
        for (; n; n--) {
            if (!*v) { if (n) goto term; break; }
            *p++ = *v++;
        }
        p--;
term:
        *p = 0;
    }
    return XBDM_NOERR;
}

/* "dbgoptions" 0x40bae8 */
HRESULT HrDbgOptions(LPCSTR sz, LPSTR szResp, DWORD cchResp, PDM_CMDCONT pdmcc)
{
    DWORD dw;
    if (FGetDwParam(sz, "crashdump", &dw)) {
        if (dw) g_dwDbgOptions |= 1; else g_dwDbgOptions &= ~1;
    }
    if (FGetDwParam(sz, "dpctrace", &dw)) {
        if (dw) g_dwDbgOptions |= 2; else g_dwDbgOptions &= ~2;
    }
    WriteIniFile();
    sprintf(szResp, "crashdump=%d dpctrace=%d", g_dwDbgOptions & 1, (g_dwDbgOptions >> 1) & 1);
    return XBDM_NOERR;
}

/* "servname" 0x4113d2 */
HRESULT HrServName(LPCSTR sz, LPSTR szResp, DWORD cchResp, PDM_CMDCONT pdmcc)
{
    DWORD id;
    char szName[0x10];

    if (PchGetParam(sz, "none", FALSE) == NULL) {
        if (!FGetDwParam(sz, "id", &id)) {
            if (!FGetSzParam(sz, "name", szName, sizeof szName)) {
                strcpy(szResp, "missing service name");
                return E_FAIL;
            }
            if (FEqualRgch(szName, "prod", 4))
                id = 0;
            else if (FEqualRgch(szName, "part", 4))
                id = 0x54524150;
            else if (FEqualRgch(szName, "test", 4))
                id = 0x54534554;
            else {
                strcpy(szResp, "invalid service name");
                return 0x82DB0002;
            }
        }
        g_fServName = TRUE;
        g_dwServName = id;
    } else {
        g_fServName = FALSE;
    }
    WriteIniFile();
    return XBDM_NOERR;
}

/* "pdbinfo" 0x411337 : addr=<module base> -> 24 bytes of codeview debug info as hex */
HRESULT HrPdbInfo(LPCSTR sz, LPSTR szResp, DWORD cchResp, PDM_CMDCONT pdmcc)
{
    static const char hex[] = "0123456789ABCDEF";
    DWORD addr;
    BYTE info[0x18];
    HRESULT hr = E_INVALIDARG;
    int i;

    memset(info, 0, sizeof info);
    if (!FGetNamedDwParam(sz, "addr", &addr, szResp) ||
        FAILED(hr = DmpGetDebugInfo((PVOID)addr, (DWORD *)info))) {
        _snprintf(szResp, cchResp, "HRESULT 0x%X", hr);
        szResp[cchResp - 1] = 0;
        return hr;
    }
    if (cchResp < 0x31)
        return E_UNEXPECTED;
    for (i = 0; i < 0x18; i++) {
        *szResp++ = hex[info[i] >> 4];
        *szResp++ = hex[info[i] & 15];
    }
    *szResp = 0;
    return XBDM_NOERR;
}

/* "getpid" 0x40e869 */
HRESULT HrGetPid(LPCSTR sz, LPSTR szResp, DWORD cchResp, PDM_CMDCONT pdmcc)
{
    LARGE_INTEGER li;
    if (g_dmi.Flags & DMIFLAG_RUNSHELL)
        return 0x82DB0010;
    if (dwExecState == 3)
        return 0x82DB0005;
    while (g_dwPid == 0) {
        DWORD pc = KeQueryPerformanceCounter().LowPart;
        KeQuerySystemTime(&li);
        g_dwPid = li.LowPart + pc;
    }
    sprintf(szResp, "pid=0x%08x", g_dwPid);
    return XBDM_NOERR;
}

/* "isdebugger" 0x40e7e1 */
HRESULT HrIsDebugger(LPCSTR sz, LPSTR szResp, DWORD cchResp, PDM_CMDCONT pdmcc)
{
    return DmIsDebuggerPresent() ? 0x82DB000A : XBDM_NOERR;
}

/* "getutildrvinfo" 0x40f3ca */
HRESULT HrGetUtilDrvInfo(LPCSTR sz, LPSTR szResp, DWORD cchResp, PDM_CMDCONT pdmcc)
{
    DM_UTILITY_DRIVE_INFO info;
    HRESULT hr = DmGetUtilityDriveInfo(&info);
    DWORD i;
    char tmp[0x20];
    if (hr >= 0) {
        for (i = 0; i < 3; i++) {
            if (!(info.dwFlags & (1 << i))) {
                const char *fmt = (info.dwFlags & (0x10 << i))
                    ? "Part%d_LastTitleId=0x%0.8x " : "Part%d_TitleId=0x%0.8x ";
                sprintf(tmp, fmt, i, info.rgdwTitleId[i]);
                strcat(szResp, tmp);
            }
        }
    }
    return hr;
}

/* "fileeof" 0x40c587 : name= size= [mustcreate|cancreate] */
HRESULT HrFileEof(LPCSTR sz, LPSTR szResp, DWORD cchResp, PDM_CMDCONT pdmcc)
{
    char szName[MAX_OBJ_PATH + 1];
    LARGE_INTEGER li;
    HANDLE h;
    NTSTATUS st;
    IO_STATUS_BLOCK iosb;
    FILE_END_OF_FILE_INFORMATION feof;
    ULONG disp = FILE_OPEN;
    DWORD size;

    if (!FGetSzParam(sz, "name", szName, sizeof szName)) {
        strcpy(szResp, "missing name");
        return E_FAIL;
    }
    if (!FGetNamedDwParam(sz, "size", &size, szResp))
        return E_FAIL;
    if (PchGetParam(sz, "mustcreate", FALSE))
        disp = FILE_CREATE;
    else if (PchGetParam(sz, "cancreate", FALSE))
        disp = FILE_OVERWRITE_IF;
    li.LowPart = size;
    li.HighPart = 0;
    st = FCreateFile(&h, GENERIC_WRITE | DELETE | SYNCHRONIZE, szName, &li, 0, 0, disp,
        FILE_SYNCHRONOUS_IO_NONALERT);
    if (NT_SUCCESS(st)) {
        feof.EndOfFile = li;
        st = NtSetInformationFile(h, &iosb, &feof, sizeof feof, FileEndOfFileInformation);
        NtClose(h);
        ++g_dwFileAccessCount;
        if (NT_SUCCESS(st))
            return XBDM_NOERR;
    }
    return HrFromStatus(st, 0x82db000e);
}

/* "writefile" data handler 0x40bfa6 */
static HRESULT __stdcall WriteFileData(PDM_CMDCONT pdmcc, LPSTR szResp, DWORD cchResp)
{
    CCS *pccs = (CCS *)pdmcc->CustomData;
    FILE_DISPOSITION_INFORMATION fdi;
    IO_STATUS_BLOCK iosb;
    NTSTATUS st;

    if (pdmcc->DataSize == 0) {
        if (pdmcc->BytesRemaining == 0)
            goto write;
        pdmcc->BytesRemaining = 0;
        if (!pccs->fExisting) {
            fdi.DeleteFile = TRUE;
            NtSetInformationFile(pccs->hFile, &iosb, &fdi, sizeof fdi, FileDispositionInformation);
        }
    } else {
        if (pccs->rgbBuf == NULL)
            pccs->ib = NEW_BUF_SIZE;
        else
            pccs->ib += pdmcc->DataSize;
        pdmcc->BytesRemaining -= pdmcc->DataSize;
    }
    if (pdmcc->BytesRemaining != 0 && pccs->ib != NEW_BUF_SIZE)
        goto buffer;
write:
    if (pccs->hFile) {
        st = NtWriteFile(pccs->hFile, NULL, NULL, NULL, &iosb, pccs->rgbBuf, pccs->ib, NULL);
        if (!NT_SUCCESS(st)) {
            if (!pccs->fExisting) {
                fdi.DeleteFile = TRUE;
                NtSetInformationFile(pccs->hFile, &iosb, &fdi, sizeof fdi, FileDispositionInformation);
            }
            NtClose(pccs->hFile);
            ++g_dwFileAccessCount;
            pccs->fError = TRUE;
            pccs->hFile = NULL;
        } else if (pdmcc->BytesRemaining == 0) {
            pccs->cbWritten += pccs->ib;
            NtClose(pccs->hFile);
            ++g_dwFileAccessCount;
            pccs->hFile = NULL;
        }
    }
    pccs->ib = 0;
    if (pdmcc->BytesRemaining == 0) {
        if (pccs->rgbBuf)
            DmFreePool(pccs->rgbBuf);
        if (pccs->fExisting)
            sprintf(szResp, "%lu bytes written", pccs->cbWritten);
    }
buffer:
    if (pccs->rgbBuf) {
        pdmcc->Buffer = pccs->rgbBuf + pccs->ib;
        pdmcc->BufferSize = NEW_BUF_SIZE - pccs->ib;
    }
    return pccs->fError ? E_UNEXPECTED : XBDM_NOERR;
}

/* "writefile" 0x40c20e : name= offset= length= (binary data follows) */
HRESULT HrWriteFile(LPCSTR sz, LPSTR szResp, DWORD cchResp, PDM_CMDCONT pdmcc)
{
    char szName[MAX_OBJ_PATH + 2];
    CCS *pccs;
    LARGE_INTEGER liLen, liPos;
    IO_STATUS_BLOCK iosb;
    FILE_POSITION_INFORMATION fpi;
    NTSTATUS st;
    DWORD offset;

    if (!pdmcc)
        return E_FAIL;
    if (!FGetSzParam(sz, "name", szName, 0x141)) {
        strcpy(szResp, "missing name");
        return E_FAIL;
    }
    if (!FGetNamedDwParam(sz, "offset", &offset, szResp))
        return E_FAIL;
    if (!FGetNamedDwParam(sz, "length", &pdmcc->BytesRemaining, szResp))
        return E_FAIL;

    pccs = (CCS *)pdmcc->CustomData;
    liLen.LowPart = pdmcc->BytesRemaining;
    liLen.HighPart = 0;
    st = FCreateFile(&pccs->hFile, GENERIC_READ | GENERIC_WRITE | SYNCHRONIZE, szName, &liLen, 0, 0,
        FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT);
    if (NT_SUCCESS(st)) {
        liPos.LowPart = offset;
        liPos.HighPart = 0;
        fpi.CurrentByteOffset = liPos;
        st = NtSetInformationFile(pccs->hFile, &iosb, &fpi, sizeof fpi, FilePositionInformation);
        if (NT_SUCCESS(st)) {
            pccs->ib = 0;
            pccs->rgbBuf = DmAllocatePoolWithTag(NEW_BUF_SIZE, 'bdbd');
            pdmcc->Buffer = pccs->rgbBuf;
            pdmcc->BufferSize = NEW_BUF_SIZE;
            pccs->fError = FALSE;
            pccs->fExisting = TRUE;
            pdmcc->HandlingFunction = WriteFileData;
            return XBDM_READYFORBIN;
        }
        NtClose(pccs->hFile);
        ++g_dwFileAccessCount;
        pccs->hFile = NULL;
    }
    return HrFromStatus(st, 0x82db000e);
}

/* ---- "dvdperf" 0x410e44 / report handler 0x410da9 -------------------- */
PBYTE g_pDvdPerf;               /* 0x459880: buffer handed to the kernel */

static HRESULT __stdcall DvdPerfReport(PDM_CMDCONT pdmcc, LPSTR szResp, DWORD cchResp)
{
    CCS *pccs = (CCS *)pdmcc->CustomData;
    DWORD *rec;
    ULONGLONG t;

    for (;;) {
        if (pccs->DvdPerf.End <= pccs->DvdPerf.Cur)
            pdmcc->BytesRemaining = 0;
        if (pdmcc->BytesRemaining == 0)
            break;
        rec = (DWORD *)pccs->DvdPerf.Cur;
        t = *(ULONGLONG *)rec - (((ULONGLONG)pccs->DvdPerf.BaseTimeHi << 32) | pccs->DvdPerf.BaseTimeLo);
        *(ULONGLONG *)rec = t / 1000;
        sprintf((char *)pdmcc->Buffer, "timestamp=%lu time=%d lba=%d cblk=%d",
            rec[0], rec[3], (rec[2] >> 7) & 0xffffff, rec[2] & 0x7f);
        pccs->DvdPerf.Cur += 0x10;
        if (pccs->DvdPerf.Cur[-5] & 0x80) {
            pdmcc->DataSize = 0xffffffff;
            return XBDM_NOERR;
        }
    }
    DmFreePool(pccs->DvdPerf.Start);
    return 0x82db0104;
}

HRESULT HrDvdPerf(LPCSTR sz, LPSTR szResp, DWORD cchResp, PDM_CMDCONT pdmcc)
{
    PVOID saved = g_dmi5849.DvdPerfData;
    CCS *pccs;

    if (PchGetParam(sz, "stop", FALSE) == NULL) {
        if (PchGetParam(sz, "start", FALSE) != NULL) {
            g_dmi5849.DvdPerfData = NULL;
            if (g_pDvdPerf)
                DmFreePool(g_pDvdPerf);
            g_pDvdPerf = (PBYTE)DmAllocatePool(0x200000);
            if (g_pDvdPerf) {
                g_pDvdPerf[0xb] &= 0x7f;
                g_dmi.Flags |= DMIFLAG_DVDPERF;
                g_dmi5849.DvdPerfData = g_pDvdPerf;
            }
            return XBDM_NOERR;
        }
    } else if (pdmcc) {
        pccs = (CCS *)pdmcc->CustomData;
        g_dmi5849.DvdPerfData = NULL;
        pccs->DvdPerf.End = (PBYTE)saved;
        g_dmi.Flags &= ~DMIFLAG_DVDPERF;
        pccs->DvdPerf.Cur = g_pDvdPerf;
        pccs->DvdPerf.Start = g_pDvdPerf;
        g_pDvdPerf = NULL;
        if (PchGetParam(sz, "report", FALSE) == NULL) {
            DmFreePool(pccs->DvdPerf.Start);
            return XBDM_NOERR;
        }
        if (pccs->DvdPerf.Start) {
            pccs->DvdPerf.BaseTimeLo = ((DWORD *)pccs->DvdPerf.Start)[0];
            pccs->DvdPerf.BaseTimeHi = ((DWORD *)pccs->DvdPerf.Start)[1];
            pdmcc->BytesRemaining = 1;
            pdmcc->HandlingFunction = DvdPerfReport;
            return XBDM_MULTIRESPONSE;
        }
        strcpy(szResp, "nothing to report");
    }
    return E_FAIL;
}


/* ---- "walkmem" 0x40d6b6 / emit 0x40d605 / walker 0x41725a ------------ */
typedef struct _DM_WALKRANGE { DWORD Base; DWORD Size; DWORD Protect; } DM_WALKRANGE;

/* Memory manager root; the dword at +0x10 is the lock guarding the page tables. */
extern DWORD *MmGlobalData;             /* kernel data export: the import slot holds its address */

/* 0x417237: translate the low PTE bits into protect flags. */
static DWORD DmpPteProtect(BYTE pte)
{
    DWORD prot = ((pte & 2) ? 2 : 0) + 2;
    if (pte & 0x10)
        return prot | 0x200;
    if (pte & 8)
        prot |= 0x400;
    return prot;
}

#define PTE_VA_TO_PTE(va)   ((((va) >> 10) & 0x3ffffcUL) + 0xc0000000UL)

/* 0x41725a: find the next run of present pages at or after *pCursor. */
static HRESULT DmpWalkMemory(DWORD *pCursor, DM_WALKRANGE *pRange)
{
    DWORD va = *pCursor;
    HRESULT hr = XBDM_NOERR;
    DWORD edx, limit, prot, ret;
    PLIST_ENTRY head, ple;

    if (pRange == NULL)
        return 0x82db0017;
    if (va >= 0xf0000000)
        return 0x82db0104;

    RtlEnterCriticalSectionAndRegion((PRTL_CRITICAL_SECTION)MmGlobalData[4]);
    if (va >= 0xc0000000 && va <= 0xc03fffff)
        va = 0xc0400000;
    va = PTE_VA_TO_PTE(va);
    limit = 0xc03c0000;
    edx = va;
    while (edx < 0xc03c0000) {
        if (edx == va || (edx & 0xfff) == 0) {
            DWORD pdep = PTE_VA_TO_PTE(edx);
            if ((*(volatile DWORD *)pdep & 1) == 0) {
                edx = (pdep + 4) << 10;
                continue;
            }
        }
        if ((*(volatile DWORD *)edx & 1) == 1)
            break;
        edx += 4;
        if (edx == 0xc0300000)
            edx = 0xc0301000;
    }
    if (edx == 0xc03c0000) {
        ret = 0xf0000000;
        hr = 0x82db0104;
    } else {
        BOOL fSkipFlag = FALSE;

        if (edx < 0xc0300000)
            limit = 0xc0300000;
        pRange->Base = edx << 10;
        prot = DmpPteProtect((BYTE)*(volatile DWORD *)edx);
        pRange->Protect = prot;

        head = g_dmi.LoadedModuleList;
        for (ple = head->Flink; ple != head; ple = ple->Flink) {
            PLDR_DATA_TABLE_ENTRY e = CONTAINING_RECORD(ple, LDR_DATA_TABLE_ENTRY, InLoadOrderLinks);
            DWORD base = (DWORD)e->DllBase;
            DWORD startPte = PTE_VA_TO_PTE(base);
            DWORD size = (e->Flags & 0x10000000) ? *(volatile DWORD *)0x10140 : e->SizeOfImage;
            DWORD endPte = PTE_VA_TO_PTE((size + base) & 0xfffff000UL);

            if (edx >= startPte) {
                if (edx < endPte) {
                    limit = endPte;
                    fSkipFlag = TRUE;
                    break;
                }
            } else if (startPte < limit) {
                limit = startPte;
            }
        }
        if (!fSkipFlag)
            pRange->Protect = prot | 0x20000;

        while (edx < limit) {
            if ((edx & 0xfff) == 0 &&
                (*(volatile DWORD *)PTE_VA_TO_PTE(edx) & 1) == 0)
                break;
            if ((*(volatile DWORD *)edx & 1) == 0)
                break;
            if (DmpPteProtect((BYTE)*(volatile DWORD *)edx) != prot)
                break;
            edx += 4;
        }
        ret = edx << 10;
        pRange->Size = ret - pRange->Base;
    }
    RtlLeaveCriticalSectionAndRegion((PRTL_CRITICAL_SECTION)MmGlobalData[4]);
    *pCursor = ret;
    return hr;
}

static HRESULT __stdcall WalkMemData(PDM_CMDCONT pdmcc, LPSTR szResp, DWORD cchResp)
{
    DWORD *pCursor = (DWORD *)pdmcc->CustomData;
    char *pch = (char *)pdmcc->Buffer;
    DWORD cb = pdmcc->BufferSize;
    HRESULT hr;
    DM_WALKRANGE r;

    hr = (HRESULT)0x82db0104;  /* initial status: end of list (0x82db0104 == -0x7d24fefc) */
    if (pdmcc->BytesRemaining != 0 && cb > 0x35) {
        do {
            if (FAILED(DmpWalkMemory(pCursor, &r))) {
                pdmcc->BytesRemaining = 0;
                if (hr != XBDM_NOERR)
                    goto done;
                break;
            }
            hr = XBDM_NOERR;
            sprintf(pch, "base=0x%0.8x size=0x%0.8x protect=0x%0.8x\r\n", r.Base, r.Size, r.Protect);
            ASSERT(52 == strlen(pch));
            cb -= 0x34;
            pch += 0x34;
        } while (cb > 0x35);
        pch[-2] = '\0';
    }
done:
    pdmcc->DataSize = 0xffffffff;
    return hr;
}

HRESULT HrWalkMem(LPCSTR sz, LPSTR szResp, DWORD cchResp, PDM_CMDCONT pdmcc)
{
    if (pdmcc == NULL)
        return E_FAIL;
    sprintf(szResp, "Valid Virtual Address Ranges Follow");
    *(DWORD *)pdmcc->CustomData = 0;
    pdmcc->BytesRemaining = 1;
    pdmcc->HandlingFunction = WalkMemData;
    return XBDM_MULTIRESPONSE;
}

/* ---- "signcontent" 0x410cf5 : content-header signing ------------------ */
void SetLastError(DWORD dwErrCode);

#define XCSF_MAGIC      0x46534358      /* "XCSF" */
#define XCSF_HDR_MAX    0x88

static VOID SignSetErrorFromStatus(NTSTATUS st)
{
    SetLastError(RtlNtStatusToDosError(st));
}

/* 0x4202a0 / 0x42033b / 0x420382: HMAC-SHA1 built on the kernel SHA exports. */
static VOID XShaHmacInitialize(const UCHAR *pbKey, ULONG cbKey, PUCHAR pctx)
{
    DWORD pad[16];
    ULONG i;

    ASSERT(pbKey != NULL);
    ASSERT(cbKey >= sizeof(DWORD));
    ASSERT(pctx != NULL);
    if (cbKey > 0x40)
        cbKey = 0x40;
    memset(pad, 0, sizeof pad);
    memcpy(pad, pbKey, cbKey);
    for (i = 0; i < 16; i++)
        pad[i] ^= 0x36363636;
    XcSHAInit(pctx);
    XcSHAUpdate(pctx, (PUCHAR)pad, 0x40);
}

static VOID XShaHmacUpdate(PUCHAR pctx, PUCHAR pbData, ULONG cbData)
{
    ASSERT(pctx != NULL);
    ASSERT(pbData != NULL);
    ASSERT(cbData > 0);
    XcSHAUpdate(pctx, pbData, cbData);
}

static VOID XShaHmacComputeFinal(PUCHAR pctx, const UCHAR *pbKey, ULONG cbKey, PUCHAR pbHmac)
{
    DWORD outer[16 + 5];        /* opad block followed by the inner digest */
    ULONG i;

    ASSERT(pctx != NULL);
    ASSERT(pbHmac != NULL);
    if (cbKey > 0x40)
        cbKey = 0x40;
    memset(outer, 0, 0x40);
    memcpy(outer, pbKey, cbKey);
    for (i = 0; i < 16; i++)
        outer[i] ^= 0x5c5c5c5c;
    XcSHAFinal(pctx, (PUCHAR)&outer[16]);
    XcSHAInit(pctx);
    XcSHAUpdate(pctx, (PUCHAR)outer, 0x54);
    XcSHAFinal(pctx, pbHmac);
}

/* 0x41ff93: per-key-index signing key. */
static VOID SignDeriveKey(DWORD dwKeyId, PUCHAR pbKey20)
{
    /* XboxHDKey is a kernel data export: the import slot holds its address,
     * however the header in use happens to declare it. */
    XcHMAC(*(PUCHAR *)&XboxHDKey, 0x10, (PUCHAR)&dwKeyId, 4, NULL, 0, pbKey20);
}

/* 0x41ffb4: compute the header signature, streaming the trailing content. */
static BOOL SignComputeDigest(HANDLE hFile, DWORD dwKeyId, const DWORD *pHdr, PUCHAR pbDigest)
{
    UCHAR key[20], ctx[0x74], buf[0x200];     /* the kernel SHA context is 0x74 bytes */
    IO_STATUS_BLOCK iosb;
    ULONG cb, cbChunk;
    NTSTATUS st;

    if (dwKeyId == 0)
        dwKeyId = pHdr[9];                  /* +0x24 */
    SignDeriveKey(dwKeyId, key);
    cb = pHdr[6] < XCSF_HDR_MAX ? pHdr[6] : XCSF_HDR_MAX;
    XShaHmacInitialize(key, sizeof key, ctx);
    XShaHmacUpdate(ctx, (PUCHAR)&pHdr[5], cb - 0x14);
    if (hFile != NULL && pHdr[6] > XCSF_HDR_MAX) {
        for (cb = pHdr[6] - XCSF_HDR_MAX; cb != 0; cb -= cbChunk) {
            cbChunk = cb < 0x200 ? cb : 0x200;
            st = NtReadFile(hFile, NULL, NULL, NULL, &iosb, buf, cbChunk, NULL);
            if (!NT_SUCCESS(st) || iosb.Information != cbChunk) {
                SignSetErrorFromStatus(NT_SUCCESS(st) ? (NTSTATUS)0xc0000011 : st);
                return FALSE;
            }
            XShaHmacUpdate(ctx, buf, cbChunk);
        }
    }
    XShaHmacComputeFinal(ctx, key, sizeof key, pbDigest);
    return TRUE;
}

/* 0x4200a0: read (and optionally verify) the 0x88-byte content header. */
static BOOL SignReadHeader(HANDLE hFile, DWORD dwKeyId, BOOL fVerify, DWORD *pHdr)
{
    IO_STATUS_BLOCK iosb;
    LARGE_INTEGER off;
    DWORD digest[5];
    ULONG cb;
    NTSTATUS st;

    off.QuadPart = 0;
    iosb.Information = 0;
    st = NtReadFile(hFile, NULL, NULL, NULL, &iosb, pHdr, 0x1c, &off);
    if (NT_SUCCESS(st)) {
        if (iosb.Information == 0x1c) {
            cb = pHdr[6];
            if (cb > XCSF_HDR_MAX)
                cb = XCSF_HDR_MAX;
            st = NtReadFile(hFile, NULL, NULL, NULL, &iosb, pHdr + 7, cb - 0x1c, NULL);
            if (!NT_SUCCESS(st))
                goto fail;
            if (iosb.Information == cb - 0x1c) {
                if (pHdr[5] != XCSF_MAGIC) {
                    SetLastError(0xd);
                    return FALSE;
                }
                if (cb < XCSF_HDR_MAX)
                    memset((PBYTE)pHdr + cb, 0, XCSF_HDR_MAX - cb);
                if (!fVerify)
                    return TRUE;
                if (!SignComputeDigest(hFile, dwKeyId, pHdr, (PUCHAR)digest))
                    return FALSE;
                if (memcmp(digest, pHdr, sizeof digest) == 0)
                    return TRUE;
                SetLastError(5);
                return FALSE;
            }
        }
        st = 0xc0000010;
    }
fail:
    SignSetErrorFromStatus(st);
    return FALSE;
}

/* 0x420181: (re)sign the header of an open content file. */
static BOOL SignContentFile(DWORD dwTitleId, HANDLE hFile, DWORD dwFlags)
{
    DWORD hdr[XCSF_HDR_MAX / 4];
    IO_STATUS_BLOCK iosb;
    LARGE_INTEGER off;
    ULONG cb;
    NTSTATUS st;

    if (!SignReadHeader(hFile, 0, (~dwFlags) & 1, hdr))
        return FALSE;
    if (dwTitleId != 0)
        hdr[9] = dwTitleId;                 /* +0x24 */
    if ((dwFlags & 2) == 0)
        hdr[8] &= ~1UL;                     /* +0x20 */
    else
        hdr[8] |= 1;
    if (!SignComputeDigest(hFile, 0, hdr, (PUCHAR)hdr))
        return FALSE;
    off.QuadPart = 0;
    cb = hdr[6];
    if (cb > XCSF_HDR_MAX)
        cb = XCSF_HDR_MAX;
    st = NtWriteFile(hFile, NULL, NULL, NULL, &iosb, hdr, cb, &off);
    if (!NT_SUCCESS(st)) {
        SignSetErrorFromStatus(st);
        return FALSE;
    }
    return TRUE;
}

HRESULT HrSignContent(LPCSTR sz, LPSTR szResp, DWORD cchResp, PDM_CMDCONT pdmcc)
{
    char szName[0x141];
    DWORD dwTitleId;
    HANDLE hFile;
    NTSTATUS st;
    BOOL fOk;

    if (!FGetSzParam(sz, "name", szName, sizeof szName)) {
        strcpy(szResp, "missing name");
        return 0x8002 << 16 | 0x4005;       /* retail: -0x7fffbffb */
    }
    if (!FGetDwParam(sz, "titleid", &dwTitleId))
        dwTitleId = 0;
    st = FCreateFile(&hFile, 0xc0100000, szName, NULL, 0, 0, 1, 0x20);
    if (!NT_SUCCESS(st))
        return HrFromStatus(st, 0x82db000e);
    fOk = SignContentFile(dwTitleId, hFile, 3);
    NtClose(hFile);
    return fOk ? XBDM_NOERR : E_FAIL;
}

/* ---- D3D / GPU debugging commands ------------------------------------ */
/* g_dmgd5849.pfnD3DAccess is a callback supplied by the title's D3D; the
 * opcodes below select what it reads or writes. */
#define D3DACC(op, pv)  (g_dmgd5849.pfnD3DAccess((op), (pv)))

DWORD g_dwMovieCapture;                 /* 0x459884 */
static PDWORD g_pdwCrcTable;            /* 0x45983c */

/* 0x40f5f1: the running title's D3D must speak the 0xabcdefxx protocol. */
static HRESULT CheckD3DVersion(LPSTR szResp)
{
    if (g_dmgd5849.dwD3DVersion < 0xabcdef00 || g_dmgd5849.dwD3DVersion > 0xabcdefff) {
        sprintf(szResp, "The currently running application has an incompatable version of D3D: %08x",
            g_dmgd5849.dwD3DVersion);
        return 0x82db0050;
    }
    return XBDM_NOERR;
}

/* 0x40fbfe: one-shot binary reply */
static HRESULT __stdcall D3dOneShotData(PDM_CMDCONT pdmcc, LPSTR szResp, DWORD cchResp)
{
    DWORD cb = pdmcc->BytesRemaining;

    if (cb == 0) {
        DmFreePool(pdmcc->Buffer);
        pdmcc->Buffer = NULL;
        return 0x82db0104;
    }
    pdmcc->BytesRemaining = 0;
    pdmcc->DataSize = cb;
    return XBDM_NOERR;
}

/* 0x40f849: stream memory at the cursor */
static HRESULT __stdcall GetMem2Data(PDM_CMDCONT pdmcc, LPSTR szResp, DWORD cchResp)
{
    CCS *pccs = (CCS *)pdmcc->CustomData;
    DWORD cb = pdmcc->BytesRemaining;

    if (cb == 0) {
        DmFreePool(pdmcc->Buffer);
        pdmcc->Buffer = NULL;
        return 0x82db0104;
    }
    if (cb >= pdmcc->BufferSize)
        cb = pdmcc->BufferSize;
    memcpy(pdmcc->Buffer, pccs->Mem2.Cur, cb);
    pdmcc->BytesRemaining -= cb;
    pdmcc->DataSize = cb;
    pccs->Mem2.Cur += cb;
    return XBDM_NOERR;
}

HRESULT HrGetMem2(LPCSTR sz, LPSTR szResp, DWORD cchResp, PDM_CMDCONT pdmcc)
{
    CCS *pccs = (CCS *)pdmcc->CustomData;
    DWORD dwAddr, dwLength;

    if (!FGetNamedDwParam(sz, "ADDR", &dwAddr, szResp) ||
        !FGetNamedDwParam(sz, "LENGTH", &dwLength, szResp))
        return E_FAIL;
    pccs->Mem2.Pad[4] = 0;
    pccs->Mem2.Cur = (PBYTE)dwAddr;
    pdmcc->BufferSize = 0x2000;
    pdmcc->Buffer = DmAllocatePool(0x2000);
    pdmcc->BytesRemaining = dwLength;
    pdmcc->HandlingFunction = GetMem2Data;
    return XBDM_BINRESPONSE;
}

/* 0x40f91d: CRC table (poly 0x04c11db7, MSB first) */
static VOID InitCrcTable(PDWORD pTable)
{
    DWORD i, j, v;

    for (i = 0; i < 0x100; i++) {
        v = i << 24;
        for (j = 0; j < 8; j++)
            v = ((int)v < 0) ? ((v << 1) ^ 0x04c11db7) : (v << 1);
        pTable[i] = v;
    }
}

/* 0x40f94f: CRC over cb bytes (multiple of 8) at p */
static DWORD CrcBlock(DWORD crc, const BYTE *p, DWORD cb, const DWORD *tbl)
{
    DWORD n;

    ASSERT(((DWORD)p & 7) == 0);
    ASSERT((cb & 7) == 0);
    for (n = cb; n != 0; n--) {
        crc = (crc << 8) ^ tbl[(crc >> 24) ^ *p++];
    }
    return crc;
}

/* 0x40fa76 */
static HRESULT __stdcall GetSumData(PDM_CMDCONT pdmcc, LPSTR szResp, DWORD cchResp)
{
    CCS *pccs = (CCS *)pdmcc->CustomData;
    DWORD cb = pdmcc->BytesRemaining, n;
    PDWORD pOut;

    if (cb == 0) {
        DmFreePool(pdmcc->Buffer);
        pdmcc->Buffer = NULL;
        return 0x82db0104;
    }
    if (cb >= pdmcc->BufferSize)
        cb = pdmcc->BufferSize;
    pOut = (PDWORD)pdmcc->Buffer;
    for (n = cb >> 2; n != 0; n--) {
        *pOut++ = CrcBlock(0xffffffff, (const BYTE *)pccs->Sum.Addr, pccs->Sum.BlockSize, g_pdwCrcTable);
        pccs->Sum.Addr += pccs->Sum.BlockSize;
    }
    pdmcc->BytesRemaining -= cb;
    pdmcc->DataSize = cb;
    return XBDM_NOERR;
}

HRESULT HrGetSum(LPCSTR sz, LPSTR szResp, DWORD cchResp, PDM_CMDCONT pdmcc)
{
    CCS *pccs = (CCS *)pdmcc->CustomData;
    DWORD dwAddr, dwLength, dwBlock;

    if (!FGetNamedDwParam(sz, "ADDR", &dwAddr, szResp) ||
        !FGetNamedDwParam(sz, "LENGTH", &dwLength, szResp) ||
        !FGetNamedDwParam(sz, "BLOCKSIZE", &dwBlock, szResp))
        return E_FAIL;
    pccs->Sum.BlockSize = dwBlock;
    pccs->Sum.Addr = dwAddr;
    if (g_pdwCrcTable == NULL) {
        g_pdwCrcTable = (PDWORD)DmAllocatePool(0x400);
        if (g_pdwCrcTable == NULL)
            return E_FAIL;
        InitCrcTable(g_pdwCrcTable);
    }
    pdmcc->BufferSize = 0x2000;
    pdmcc->Buffer = DmAllocatePool(0x2000);
    pdmcc->BytesRemaining = (dwLength / dwBlock) << 2;
    pdmcc->HandlingFunction = GetSumData;
    return XBDM_BINRESPONSE;
}

/* "getgamma" 0x40fbb4 */
HRESULT HrGetGamma(LPCSTR sz, LPSTR szResp, DWORD cchResp, PDM_CMDCONT pdmcc)
{
    HRESULT hr = CheckD3DVersion(szResp);

    if (hr >= 0) {
        pdmcc->BufferSize = 0x300;
        pdmcc->Buffer = DmAllocatePool(0x300);
        pdmcc->HandlingFunction = D3dOneShotData;
        pdmcc->BytesRemaining = 0x300;
        D3DACC(0x88000011, pdmcc->Buffer);
        hr = XBDM_BINRESPONSE;
    }
    return hr;
}

/* "getpalette" 0x40fc30 */
HRESULT HrGetPalette(LPCSTR sz, LPSTR szResp, DWORD cchResp, PDM_CMDCONT pdmcc)
{
    DWORD dwStage;
    HRESULT hr = CheckD3DVersion(szResp);

    if (hr < 0)
        return hr;
    if (!FGetNamedDwParam(sz, "STAGE", &dwStage, szResp))
        return E_FAIL;
    if (dwStage >= 4) {
        sprintf(szResp, "stage==%d, which is not < 4.", dwStage);
        return E_FAIL;
    }
    pdmcc->BufferSize = 0x404;
    pdmcc->Buffer = DmAllocatePool(0x404);
    pdmcc->HandlingFunction = D3dOneShotData;
    pdmcc->BytesRemaining = 0x404;
    hr = D3DACC(dwStage | 0x8b000000, pdmcc->Buffer);
    if (hr < 0) {
        sprintf(szResp, "D3DINT_GET_PALETTE returned 0x%08x.", hr);
        DmFreePool(pdmcc->Buffer);
        pdmcc->Buffer = NULL;
        return hr;
    }
    return XBDM_BINRESPONSE;
}

/* "getd3dstate" 0x40fce8 */
HRESULT HrGetD3DState(LPCSTR sz, LPSTR szResp, DWORD cchResp, PDM_CMDCONT pdmcc)
{
    PDWORD pdw;
    DWORD i, j, val;
    HRESULT hr = CheckD3DVersion(szResp);

    if (hr < 0)
        return hr;
    pdmcc->BufferSize = 0x49c;
    pdw = (PDWORD)DmAllocatePool(0x49c);
    pdmcc->Buffer = pdw;
    pdmcc->HandlingFunction = D3dOneShotData;
    pdmcc->BytesRemaining = pdmcc->BufferSize;
    pdw[0] = 0x49c;
    for (i = 0; i < 0xa6; i++) {
        if (D3DACC(i | 0x89000000, &pdw[1 + i]) < 0)
            pdw[1 + i] = 0;
    }
    pdw += 0xa7;
    for (i = 0; i < 4; i++) {
        for (j = 0; j < 0x20; j++) {
            if (D3DACC((((i | 0xff8a0000) << 8) | j), &val) < 0)
                val = 0;
            *pdw++ = val;
        }
    }
    return XBDM_BINRESPONSE;
}

/* "getsurf" 0x40f625 */
HRESULT HrGetSurf(LPCSTR sz, LPSTR szResp, DWORD cchResp, PDM_CMDCONT pdmcc)
{
    DWORD rgop[10] = { 0x88000002, 0x88000004, 0x88000001, 0x88000003, 0x88000005,
                       0x88000006, 0x88000007, 0x88000008, 0x88000013, 0x88000014 };
    DWORD dwId, dwStart, surf[6], data, dwPut, i;
    struct { DWORD Flags, Start, Length, Unused[3]; } rgn;  /* D3D fills all 24 bytes */
    DWORD *pSurf;
    HRESULT hr;

    hr = CheckD3DVersion(szResp);
    if (hr < 0)
        return hr;
    if (!FGetNamedDwParam(sz, "id", &dwId, szResp)) {
        strcpy(szResp, "id missing");
        return 0x80004005;
    }
    D3DACC(0x87000001, NULL);
    dwStart = *KeTickCount;
    while (*g_dmgd.FlipCounter != *g_dmgd.FrameCounter) {
        Sleep(50);
        if (*KeTickCount - dwStart > 1999) {
            strcpy(szResp, "Couldn't stop GPU.");
            return 0x80004005;
        }
    }
    if (dwId < 10) {
        pSurf = NULL;
        hr = D3DACC(rgop[dwId], &pSurf);
        if (hr < 0 || pSurf == NULL) {
            sprintf(szResp, "No such surface id=%d hr=%d", dwId, hr);
            return 0x82db0051;
        }
    } else {
        DWORD page = dwId & 0xfffff000;

        if (!MmIsAddressValid((PVOID)page) ||
            (page != page + 0x17 && !MmIsAddressValid((PVOID)(page + 0x17)))) {
            sprintf(szResp, "Invalid address 0x%08x", dwId);
            return 0x82db0051;
        }
        pSurf = (DWORD *)dwId;
    }
    memcpy(surf, pSurf, sizeof surf);
    data = surf[1] & 0xfffffff;
    rgop[2] = 0x88000009; rgop[3] = 0x8800000a; rgop[4] = 0x8800000b; rgop[5] = 0x8800000c;
    rgop[6] = 0x8800000d; rgop[7] = 0x8800000e; rgop[8] = 0x8800000f; rgop[9] = 0x88000010;
    i = 0;
    while (D3DACC(rgop[i + 2], &rgn) < 0 ||
           data < (rgn.Start & 0xfffffff) ||
           rgn.Length + (rgn.Start & 0xfffffff) <= data) {
        i++;
        dwPut = data;
        if (i > 7)
            goto report;
    }
    dwPut = data | 0x80000000;
    if (rgn.Flags & 1)
        dwPut = data | 0xc0000000;
report:
    {
        DWORD pb = 0;
        D3DACC(0x88000012, &pb);
        sprintf(szResp, "size=0x%08x format=0x%08x data=0x%08x pushBufferPut=0x%08x",
            surf[4], surf[3], dwPut, pb);
    }
    return XBDM_NOERR;
}

/* "pbsnap" 0x410528 */
HRESULT HrPbSnap(LPCSTR sz, LPSTR szResp, DWORD cchResp, PDM_CMDCONT pdmcc)
{
    DWORD dwStart, dwOp;

    if (g_dwMovieCapture != 0) {
        strcpy(szResp, "This tool cannot be used while a movie capture is occurring.");
        return 0x80004005;
    }
    if (*g_dmgd.pdwOpcode != 0) {
        sprintf(szResp, "D3D snapshot client in invalid state (%08x)", *g_dmgd.pdwOpcode);
        return 0x80004005;
    }
    *g_dmgd.pdwOpcode = 0x31000000;
    dwStart = *KeTickCount;
    for (;;) {
        dwOp = *g_dmgd.pdwOpcode & 0xff000000;
        if (dwOp == 0x33000000) {
            *g_dmgd.pdwOpcode = 0x35000000;
            return XBDM_NOERR;
        }
        if (dwOp == 0x34000000)
            break;
        Sleep(50);
        if (*KeTickCount - dwStart > 1999 && dwOp == 0x31000000) {
            sprintf(szResp, "Opcode timeout:%08x  Xbox app is not responding.  This tool only works with debug and profile versions of Xbox apps.", 0x31000000);
            goto fail;
        }
    }
    if ((*g_dmgd.pdwOpcode & 0xffffff) != 3)
        sprintf(szResp, "D3D snapshot client returned error %d.", *g_dmgd.pdwOpcode & 0xffffff);
    else
        sprintf(szResp, "Debugger wasn't able to allocate memory.");
fail:
    *g_dmgd.pdwOpcode = 0;
    return 0x80004005;
}

/* d3dopcode replies */
static HRESULT __stdcall D3dOpcodeStream(PDM_CMDCONT pdmcc, LPSTR szResp, DWORD cchResp)
{
    CCS *pccs = (CCS *)pdmcc->CustomData;      /* 0x41104a */

    if (pdmcc->BytesRemaining == 0) {
        *g_dmgd.pdwOpcode = pccs->D3dOp.Opcode;
        return 0x82db0104;
    }
    if (pccs->D3dOp.fFirst != 0) {
        sprintf((char *)pdmcc->Buffer, "size=%d", pdmcc->BytesRemaining);
        pdmcc->DataSize = 0xffffffff;
        pccs->D3dOp.fFirst = 0;
    } else {
        PDWORD *pp = &pccs->D3dOp.Cur;

        pdmcc->Buffer = (PBYTE)**pp;        /* region base */
        *pp += 1;
        pdmcc->DataSize = **pp;             /* region length */
        pdmcc->BufferSize = pdmcc->DataSize;
        *pp += 1;
        pdmcc->BytesRemaining -= pdmcc->DataSize;
    }
    return XBDM_NOERR;
}

static HRESULT __stdcall D3dOpcodeBlock(PDM_CMDCONT pdmcc, LPSTR szResp, DWORD cchResp)
{
    CCS *pccs = (CCS *)pdmcc->CustomData;      /* 0x40fda2 */

    if (pdmcc->BytesRemaining == 0) {
        pdmcc->Buffer = NULL;
        *g_dmgd.pdwOpcode = pccs->D3dOp.Opcode;
        return 0x82db0104;
    }
    pdmcc->BytesRemaining = 0;
    return XBDM_NOERR;
}

/* ---- pixel/vertex shader snapshots, xray and movie capture ------------- */
/* All of these drive the title's debug D3D through *pdwOpcode; the top byte is
 * the state and the low 24 bits carry an error code. */
#define SNAP_OP(dw)     ((dw) & 0xff000000)
#define SNAP_ERR(dw)    ((dw) & 0x00ffffff)

static const char szTimeoutDebug[] = "Opcode timeout:%08x  Xbox app is not responding.  This tool only works with debug versions of Xbox apps.";
static const char szTimeout[] = "Opcode timeout:%08x  Xbox app is not responding.";
static const char szBadState[] = "D3D snapshot client in invalid state (%08x)";
static const char szMovieBusy[] = "This tool cannot be used while a movie capture is occurring.";
static const char szNoMemory[] = "Debugger wasn't able to allocate memory.";

static DWORD g_cbMovieFrame;            /* 0x450e04 */

typedef struct {
    DWORD dw0, dw1;                     /* pssnap: x, y; vssnap: first, last */
    DWORD dwFlags;
    DWORD dwMarker;
} SNAPARGS;

/* Poll until D3D acknowledges, fails or two seconds pass.  *pdwOp is the last state seen. */
static BOOL FWaitSnapOp(DWORD dwAck, DWORD dwError, DWORD *pdwOp)
{
    DWORD dwStart = *KeTickCount;

    for (;;) {
        *pdwOp = SNAP_OP(*g_dmgd.pdwOpcode);
        if (*pdwOp == dwAck || *pdwOp == dwError)
            return TRUE;
        Sleep(50);
        if (*KeTickCount - dwStart >= 2000)
            return FALSE;
    }
}

static HRESULT HrSnapFail(void)
{
    *g_dmgd.pdwOpcode = 0;
    return E_FAIL;
}

/* 0x4101c2: movie capture error replies */
static HRESULT HrMovieError(LPSTR szResp)
{
    DWORD dwErr = SNAP_ERR(*g_dmgd.pdwOpcode);

    if (dwErr == 3)
        sprintf(szResp, "Movie capture client reports out of memory error.");
    else if (dwErr == 4)
        sprintf(szResp, "Movie capture client reports file open error.");
    else
        sprintf(szResp, "D3D movie capture client returned error %d", dwErr);
    return HrSnapFail();
}

/* 0x4103bc / 0x410138: vssnap and xray error replies */
static HRESULT HrVSSnapError(LPSTR szResp, BOOL fSnap)
{
    DWORD dwErr = SNAP_ERR(*g_dmgd.pdwOpcode);

    if (dwErr == 2)
        sprintf(szResp, "Debugger doesn't support an Xbox app using a Pure Device - Remove D3DCREATE_PUREDEVICE");
    else if (dwErr == 3 && fSnap)
        sprintf(szResp, szNoMemory);
    else
        sprintf(szResp, "D3D snapshot client returned error %d", dwErr);
    return HrSnapFail();
}

/* The checks every snapshot does before it starts; TRUE when the client is idle. */
static BOOL FSnapIdle(LPSTR szResp, BOOL fMovieCheck)
{
    if (fMovieCheck && g_dwMovieCapture != 0) {
        sprintf(szResp, szMovieBusy);
        return FALSE;
    }
    if (*g_dmgd.pdwOpcode != 0) {
        sprintf(szResp, szBadState, *g_dmgd.pdwOpcode);
        return FALSE;
    }
    return TRUE;
}

/* Send one block from D3D's snapshot buffer, then hand it back with dwDoneOp. */
static HRESULT HrSnapReply(PDM_CMDCONT pdmcc, DWORD cb, DWORD dwDoneOp)
{
    pdmcc->BufferSize = cb;
    pdmcc->Buffer = *g_dmgd.ppSnapshotBuffer;
    pdmcc->BytesRemaining = cb;
    pdmcc->DataSize = cb;
    pdmcc->HandlingFunction = D3dOpcodeBlock;
    ((CCS *)pdmcc->CustomData)->D3dOp.Opcode = dwDoneOp;
    return XBDM_BINRESPONSE;
}

/* "pssnap" 0x40fdd1 */
HRESULT HrPSSnap(LPCSTR sz, LPSTR szResp, DWORD cchResp, PDM_CMDCONT pdmcc)
{
    SNAPARGS args;
    DWORD dwOp;

    if (!FGetDwParam(sz, "x", &args.dw0)) {
        strcpy(szResp, "Missing X parameter");
        return E_FAIL;
    }
    if (!FGetDwParam(sz, "y", &args.dw1)) {
        strcpy(szResp, "Missing Y parameter");
        return E_FAIL;
    }
    if (!FGetDwParam(sz, "flags", &args.dwFlags))
        args.dwFlags = 0;
    if (!FGetDwParam(sz, "marker", &args.dwMarker))
        args.dwMarker = 0;
    if (!FSnapIdle(szResp, TRUE))
        return E_FAIL;

    *g_dmgd.ppSnapshotBuffer = (PBYTE)&args;
    *g_dmgd.pdwOpcode = 0x01000000;
    if (!FWaitSnapOp(0x03000000, 0x04000000, &dwOp)) {
        sprintf(szResp, szTimeoutDebug, dwOp);
        return HrSnapFail();
    }
    if (dwOp == 0x03000000)
        return HrSnapReply(pdmcc, 0x8000, 0x05000000);

    switch (SNAP_ERR(*g_dmgd.pdwOpcode)) {
    case 1:
        sprintf(szResp, "The Application is using an unsupported framebuffer format.  Only A8R8G8B8 and X8R8G8B8 are supported.");
        break;
    case 2:
        sprintf(szResp, "Debugger doesn't support an Xbox app using a Pure Device - Remove D3DCREATE_PUREDEVICE.");
        break;
    case 3:
        sprintf(szResp, szNoMemory);
        break;
    case 5:
        sprintf(szResp, "The specified pixel is outside the boundaries of the backbuffer.");
        break;
    default:
        sprintf(szResp, "D3D snapshot client returned error %d.", SNAP_ERR(*g_dmgd.pdwOpcode));
        break;
    }
    return HrSnapFail();
}

/* "vssnap" 0x40ff94: the top bits of flags select xray and movie-capture requests */
HRESULT HrVSSnap(LPCSTR sz, LPSTR szResp, DWORD cchResp, PDM_CMDCONT pdmcc)
{
    SNAPARGS args;
    DWORD dwOp, i, cb;

    if (!FGetDwParam(sz, "first", &args.dw0)) {
        strcpy(szResp, sz);
        return E_FAIL;
    }
    if (!FGetDwParam(sz, "last", &args.dw1)) {
        strcpy(szResp, "Missing Last parameter");
        return E_FAIL;
    }
    if (!FGetDwParam(sz, "flags", &args.dwFlags))
        args.dwFlags = 0;
    if (!FGetDwParam(sz, "marker", &args.dwMarker))
        args.dwMarker = 0;

    switch (args.dwFlags & 0x7f000000) {
    case 0x01000000:                    /* 0x4104a3: stop the movie capture */
        *g_dmgd.pdwOpcode = 0x23000000;
        if (!FWaitSnapOp(0x24000000, 0x25000000, &dwOp))
            goto timeout;
        if (dwOp == 0x25000000)
            return HrMovieError(szResp);
        *g_dmgd.pdwOpcode = 0;
        g_dwMovieCapture = 0;
        return XBDM_NOERR;

    case 0x02000000:                    /* 0x4103d7: start a movie capture */
        if (!FSnapIdle(szResp, FALSE))
            return E_FAIL;
        *g_dmgd.pdwOpcode = 0x21000000;
        *g_dmgd.ppSnapshotBuffer = (PBYTE)&args;
        if (!FWaitSnapOp(0x22000000, 0x25000000, &dwOp))
            goto timeout;
        if (dwOp == 0x25000000)
            return HrMovieError(szResp);
        *g_dmgd.pdwOpcode = 0;
        g_dwMovieCapture = 1;
        g_cbMovieFrame = ((DWORD *)*g_dmgd.ppSnapshotBuffer)[5];
        return HrSnapReply(pdmcc, 0x28, 0);

    case 0x04000000:                    /* 0x410338: end an xray sequence */
        if (!FSnapIdle(szResp, TRUE))
            return E_FAIL;
        *g_dmgd.pdwOpcode = 0x13000000;
        if (!FWaitSnapOp(0x14000000, 0x15000000, &dwOp))
            goto timeoutdebug;
        if (dwOp == 0x15000000)
            return HrVSSnapError(szResp, FALSE);
        *g_dmgd.pdwOpcode = 0;
        return XBDM_NOERR;

    case 0x08000000:                    /* 0x410266: begin an xray sequence */
        if (!FSnapIdle(szResp, TRUE))
            return E_FAIL;
        *g_dmgd.pdwOpcode = 0x11000000;
        *g_dmgd.ppSnapshotBuffer = (PBYTE)&args;
        if (!FWaitSnapOp(0x12000000, 0x15000000, &dwOp))
            goto timeoutdebug;
        if (dwOp == 0x15000000)
            return HrVSSnapError(szResp, FALSE);
        *g_dmgd.pdwOpcode = 0;
        return XBDM_NOERR;

    case 0x10000000:                    /* 0x4101f5: fetch the next movie frame */
        for (i = 0; *g_dmgd.pdwOpcode != 0x26000000; ) {
            Sleep(1);
            if (i++ >= 500) {
                strcpy(szResp, "No response from Xbox");
                return 0x82db000e;
            }
        }
        cb = g_cbMovieFrame;
        HrSnapReply(pdmcc, cb, 0);
        *g_dmgd.pdwOpcode = 0x28000000;
        return XBDM_BINRESPONSE;

    case 0x20000000:                    /* 0x41015f */
        *g_dmgd.pdwOpcode = 0x29000000;
        if (!FWaitSnapOp(0x2a000000, 0x25000000, &dwOp))
            goto timeout;
        if (dwOp == 0x25000000)
            return HrMovieError(szResp);
        *g_dmgd.pdwOpcode = 0;
        return XBDM_NOERR;
    }

    /* a plain vertex shader snapshot */
    if (!FSnapIdle(szResp, TRUE))
        return E_FAIL;
    *g_dmgd.ppSnapshotBuffer = (PBYTE)&args;
    *g_dmgd.pdwOpcode = 0x81000000;
    if (!FWaitSnapOp(0x83000000, 0x84000000, &dwOp))
        goto timeoutdebug;
    if (dwOp == 0x84000000)
        return HrVSSnapError(szResp, TRUE);
    return HrSnapReply(pdmcc, 0x8000, 0x85000000);

timeout:
    sprintf(szResp, szTimeout, dwOp);
    return HrSnapFail();
timeoutdebug:
    sprintf(szResp, szTimeoutDebug, dwOp);
    return HrSnapFail();
}

/* "d3dopcode" 0x4110b8 */
HRESULT HrD3DOpcode(LPCSTR sz, LPSTR szResp, DWORD cchResp, PDM_CMDCONT pdmcc)
{
    CCS *pccs = (CCS *)pdmcc->CustomData;
    DWORD args[6];
    char szKey[4];
    DWORD i, dwStart, dwTimeout, dwOp;
    PDWORD pdwRegion;

    szKey[0] = 'p'; szKey[1] = '0'; szKey[2] = 0; szKey[3] = 0;
    for (i = 0; i < 6; i++) {
        szKey[1] = (char)('0' + i);
        if (!FGetDwParam(sz, szKey, &args[i])) {
            sprintf(szResp, "Missing %s parameter", szKey);
            return 0x80004005;
        }
    }
    if (g_dmgd.pdwOpcode == NULL) {
        strcpy(szResp, "D3D state not initialized");
        return 0x80004005;
    }
    if (args[0] == 4 || args[0] == 5) {
        if (*g_dmgd.pdwOpcode != 0x47000000) {
            sprintf(szResp, "D3D not in Realtime mode (%08x)", *g_dmgd.pdwOpcode);
            return 0x80004005;
        }
    } else if (*g_dmgd.pdwOpcode != 0) {
        sprintf(szResp, "D3D in invalid state (%08x)", *g_dmgd.pdwOpcode);
        return 0x80004005;
    }
    if (args[0] == 1 || args[0] == 3 || args[0] == 5 || args[0] == 4) {
        args[1] = (DWORD)szResp;
        dwTimeout = 2000;
    } else {
        dwTimeout = 3600000;
    }
    *g_dmgd.ppSnapshotBuffer = (PBYTE)args;
    *g_dmgd.pdwOpcode = 0x41000000;
    dwStart = *KeTickCount;
    do {
        dwOp = *g_dmgd.pdwOpcode & 0xff000000;
        if (dwOp == 0x43000000) {
            if (args[0] != 1) {
                if (args[0] == 2) {
                    strcpy(szResp, "Timing Record Successful");
                    *g_dmgd.pdwOpcode = 0;
                    return XBDM_NOERR;
                }
                if (args[0] == 3) {
                    *g_dmgd.pdwOpcode = 0x47000000;
                    return XBDM_NOERR;
                }
                if (args[0] != 4) {
                    if (args[0] == 5) {
                        DWORD cb = 0;

                        pdwRegion = (PDWORD)(*g_dmgd.ppSnapshotBuffer + 0x28);
                        pccs->D3dOp.Cur = pdwRegion;
                        for (; *pdwRegion != 0; pdwRegion += 2)
                            cb += pdwRegion[1];
                        pdmcc->BytesRemaining = cb;
                        pccs->D3dOp.Opcode = 0x47000000;
                        pccs->D3dOp.fFirst = 1;
                        pdmcc->HandlingFunction = D3dOpcodeStream;
                    } else {
                        pdmcc->BufferSize = 0x8000;
                        pdmcc->DataSize = 0x8000;
                        pdmcc->BytesRemaining = 0x8000;
                        pccs->D3dOp.Opcode = 0x45000000;
                        pdmcc->HandlingFunction = D3dOpcodeBlock;
                    }
                    pdmcc->Buffer = *g_dmgd.ppSnapshotBuffer;
                    return XBDM_BINRESPONSE;
                }
            }
            *g_dmgd.pdwOpcode = 0;
            return XBDM_NOERR;
        }
        if (dwOp == 0x44000000) {
            if ((*g_dmgd.pdwOpcode & 0xffffff) != 3)
                sprintf(szResp, "D3D returned error %d.", *g_dmgd.pdwOpcode & 0xffffff);
            else
                sprintf(szResp, "Debugger wasn't able to allocate memory.");
            *g_dmgd.pdwOpcode = 0;
            return 0x80004005;
        }
        Sleep(50);
    } while (*KeTickCount - dwStart < dwTimeout);
    sprintf(szResp, "Opcode timeout:%08x  Xbox app is not responding.  This tool only works with debug or profile versions of Xbox apps.", dwOp);
    *g_dmgd.pdwOpcode = 0;
    return 0x80004005;
}
