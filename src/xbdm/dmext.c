/* Entry points added to xbdm after the 4400 source; behaviour recovered from
 * the retail 5849.4 binary. */
#include "dmp.h"

/* Nonzero when allocation tracking should record call stacks. */
BOOL g_fStackTrace;

/* MmGlobalData: root of the memory manager's state; field 3 points at the
 * per-usage allocated page counts. */
typedef struct _DMMMGLOBALDATA {
    PVOID RetailPfnRegion;
    PVOID SystemPteRange;
    PULONG AvailablePages;
    PULONG AllocatedPagesByUsage;
} DMMMGLOBALDATA;
extern DMMMGLOBALDATA *MmGlobalData;    /* kernel data export: the import slot holds its address */

HRESULT DmEnableStackTrace(BOOL fEnable)
{
    g_fStackTrace = fEnable;
    return XBDM_NOERR;
}

HRESULT DmGetFileAccessCount(LPDWORD lpdwFileAccessCount)
{
    *lpdwFileAccessCount = g_dwFileAccessCount;
    return XBDM_NOERR;
}

HRESULT DmQueryMemoryStatistics(PDM_MEMORY_STATISTICS pdmms)
{
    MM_STATISTICS mms;
    NTSTATUS st;
    PULONG pulUsage;

    if(pdmms->cbSize != sizeof(DM_MEMORY_STATISTICS))
        return E_INVALIDARG;

    mms.Length = sizeof mms;
    st = MmQueryStatistics(&mms);
    if(!NT_SUCCESS(st))
        return (HRESULT)(st | 0x10000000);

    pulUsage = MmGlobalData->AllocatedPagesByUsage;
    pdmms->TotalPages = mms.TotalPhysicalPages;
    pdmms->AvailablePages = mms.AvailablePages;
    pdmms->StackPages = pulUsage[1];
    pdmms->VirtualPageTablePages = pulUsage[2];
    pdmms->SystemPageTablePages = pulUsage[3];
    pdmms->PoolPages = pulUsage[4];
    pdmms->VirtualMappedPages = pulUsage[5];
    pdmms->ImagePages = pulUsage[7];
    pdmms->FileCachePages = pulUsage[8];
    pdmms->ContiguousPages = pulUsage[9];
    pdmms->DebuggerPages = pulUsage[10];
    return XBDM_NOERR;
}

/* Layout of the utility-drive configuration sector (sector 4 of partition 0):
 * magic, version, 41 {titleid, drive index, flags} entries, and a signature
 * word at byte 0x1f8. */
#define UTILDRV_MAGIC      0x97315286
#define UTILDRV_VERSION    2
#define UTILDRV_SIGNATURE  0xAA550000
#define UTILDRV_MAXENTRIES 0x29


HRESULT DmGetUtilityDriveInfo(PDM_UTILITY_DRIVE_INFO pdmudi)
{
    HANDLE h;
    NTSTATUS st;
    OBJECT_ATTRIBUTES oa;
    OBJECT_STRING ost;
    IO_STATUS_BLOCK iosb;
    LARGE_INTEGER liOffset;
    ULONG rgul[128];
    ULONG cEntries;
    ULONG *pulEntry;

    pdmudi->dwFlags = DM_UTILITY_DRIVE_0_NEVER_USED | DM_UTILITY_DRIVE_1_NEVER_USED |
        DM_UTILITY_DRIVE_2_NEVER_USED;
    pdmudi->rgdwTitleId[0] = 0;
    pdmudi->rgdwTitleId[1] = 0;
    pdmudi->rgdwTitleId[2] = 0;

    RtlInitObjectString(&ost, "\\Device\\Harddisk0\\partition0");
    InitializeObjectAttributes(&oa, &ost, OBJ_CASE_INSENSITIVE, NULL, NULL);
    st = NtOpenFile(&h, GENERIC_READ | SYNCHRONIZE, &oa, &iosb,
        FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_SYNCHRONOUS_IO_NONALERT);
    if(NT_SUCCESS(st)) {
        liOffset.LowPart = 0x800;
        liOffset.HighPart = 0;
        st = NtReadFile(h, NULL, NULL, NULL, &iosb, rgul, sizeof rgul, &liOffset);
        NtClose(h);
        if(NT_SUCCESS(st)) {
            if(rgul[0] == UTILDRV_MAGIC && rgul[126] == UTILDRV_SIGNATURE &&
                    rgul[1] == UTILDRV_VERSION) {
                cEntries = *HalDiskCachePartitionCount;
                if(cEntries > UTILDRV_MAXENTRIES)
                    cEntries = UTILDRV_MAXENTRIES;
                for(pulEntry = &rgul[2]; cEntries; --cEntries, pulEntry += 3) {
                    ULONG iDrive = pulEntry[1];
                    if(iDrive < 3 && (pdmudi->dwFlags & (1 << iDrive))) {
                        pdmudi->dwFlags &= ~(1 << iDrive);
                        pdmudi->rgdwTitleId[iDrive] = pulEntry[0];
                        if(pulEntry[2] == 0)
                            pdmudi->dwFlags |= 0x10 << iDrive;
                    }
                }
            }
            return XBDM_NOERR;
        }
    }
    return HrFromStatus(st, XBDM_CANNOTACCESS);
}

/* Set once the title image's load event has been processed.  The 5849 build
 * sets it from the debug-event handler when the image at 0x10000 (the XBE) or
 * its NT base is reported loaded; that handler has not been ported yet, so
 * DmIsFastCAPEnabled reports "not enabled" until it is. */
BOOL g_fTitleImageLoaded;

#define XBDM_FASTCAPENABLED ((HRESULT)0x02DB0007)

extern VOID __stdcall _CAP_Start_Profiling(VOID *caller, VOID *callee);
extern VOID __stdcall _CAP_End_Profiling(VOID *caller);

/* Reports whether the running title was built with fastcap: its XBE imports
 * _CAP_Start_Profiling or _CAP_End_Profiling from xbdm.dll. */
HRESULT DmIsFastCAPEnabled(VOID)
{
    PXBEIMAGE_IMPORT_DESCRIPTOR pxid;
    PIMAGE_THUNK_DATA pitd;

    if(!g_fTitleImageLoaded)
        return XBDM_UNDEFINED;

    for(pxid = XeImageHeader()->ImportDirectory; ; ++pxid) {
        if(!pxid || !pxid->ImageThunkData)
            return XBDM_UNDEFINED;
        if(_wcsicmp(pxid->ImageName, L"xbdm.dll") != 0)
            continue;
        for(pitd = pxid->ImageThunkData; pitd->u1.Function; ++pitd) {
            if((PVOID)pitd->u1.Function == (PVOID)_CAP_Start_Profiling ||
                    (PVOID)pitd->u1.Function == (PVOID)_CAP_End_Profiling)
                return XBDM_FASTCAPENABLED;
        }
    }
}

/* Export 82: returns XBDM_NOERR if at least one frame was captured. */
HRESULT DmCaptureStackBackTrace(DWORD dwFrames, PVOID *rgpvFrames)
{
    ULONG hash;
    memset(rgpvFrames, 0, dwFrames * sizeof(PVOID));
    return RtlCaptureStackBackTrace(1, dwFrames, rgpvFrames, &hash) != 0
        ? XBDM_NOERR : 0x82DB0017;
}

/* Export 83 / 0x4166a1 (builder lives in crashdmp.c) */
HRESULT DmCrashDump(VOID)
{
    DmpCrashDumpNow(1, 0, 0);
    return S_OK;
}
