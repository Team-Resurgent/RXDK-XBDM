/* Debug-monitor entry points added after the 4400 source (xbdm 5849 exports 73-88).
 * Declarations mirror the public XDK xbdm.h of that era. */
#ifndef _DMEXT_H
#define _DMEXT_H

/* DM_MEMORY_STATISTICS, DM_UTILITY_DRIVE_INFO and their flags come from the SDK xbdm.h. */
#ifndef DMTITLE_PERSIST
#define DMTITLE_PERSIST   0x0001
#define DMTITLE_UNPERSIST 0x0002
#endif

HRESULT DmSetTitleEx(LPCSTR szDir, LPCSTR szTitle, LPCSTR szCmdLine, DWORD dwFlags);
HRESULT DmQueryMemoryStatistics(PDM_MEMORY_STATISTICS pdmms);
HRESULT DmEnableStackTrace(BOOL fEnable);
HRESULT DmGetFileAccessCount(LPDWORD lpdwFileAccessCount);

HRESULT DmStartProfiling(LPCSTR szLogFileName, DWORD dwDataBufferSize);
HRESULT DmStopProfiling(VOID);
HRESULT DmIsFastCAPEnabled(VOID);
HRESULT DmGetUtilityDriveInfo(PDM_UTILITY_DRIVE_INFO pdmudi);

HRESULT DmQueryAllocationTypeName(USHORT AllocationType, LPSTR pszName, SIZE_T nSize);
HRESULT DmRegisterAllocationType(LPCSTR pszName, USHORT *pType);
HRESULT DmInsertAllocationEntry(PVOID AllocPtr, SIZE_T AllocSize, USHORT AllocType);
HRESULT DmRemoveAllocationEntry(PVOID AllocPtr, SIZE_T AllocSize, USHORT AllocType);

HRESULT DmCaptureStackBackTrace(DWORD dwFrames, PVOID *rgpvFrames);
/* 5849 DM_THREADINFO: size-prefixed, grown over time (0x10 is the minimum
 * accepted, 0x24 returns everything). */
typedef struct _DM_THREADINFOX {
    DWORD Size;
    DWORD SuspendCount;
    DWORD Priority;
    LPVOID TlsBase;
    PVOID StartAddress;
    PVOID StackBase;
    PVOID StackLimit;
    LARGE_INTEGER CreateTime;
} DM_THREADINFOX, *PDM_THREADINFOX;

HRESULT DmGetXbeInfoEx(LPCSTR szName, PDM_XBE pxbe, BOOL fOnDiskOnly);
HRESULT DmCrashDump(VOID);
HRESULT DmpMemTrackTitleLoad(void);
VOID DmpCrashDumpNow(DWORD dwReason, DWORD dwParam1, DWORD dwParam2);
void DmpMemTrackFromIni(LPCSTR szLine);
extern DWORD g_dwMemTrackFlags, g_dwMemTrackStackDepth;
extern DWORD g_dwMemTrackIniFlags, g_dwMemTrackIniDepth;

extern BOOL g_fTitleImageLoaded;
HRESULT DmLopStart(DWORD dwEvent, DWORD dwCounter, LPCSTR szFile, BOOL fMode);
HRESULT DmLopStop(BOOL fMode);

extern DWORD g_dwDbgOptions, g_dwServName, g_dwPid;
extern BOOL g_fServName;

extern PBYTE g_pDvdPerf;

extern DWORD g_dwNetUse, g_dwNetSubnet, g_dwNetGateway;
ULONG DmpAllocTrackInsert(ULONG skip, PVOID p, SIZE_T cb, USHORT type);
ULONG DmpAllocTrackRemove(PVOID p, SIZE_T cb, USHORT type);

#endif
