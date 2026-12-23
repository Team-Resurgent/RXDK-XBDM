/*++

Copyright (c) Microsoft Corporation.  All rights reserved.

Module Name:

    dmcap.c

Abstract:

    This module implements routines to collect call-attributed profile (CAP)
    data for Xbox titles.

--*/

#include "dmp.h"

//
// Default profiling data buffer size is 32MB
//

#define XPROF_DEFAULT_BUFSIZE 32

#define XProfpCalcBufferSize(param) \
    ((((param) & 0xffff) ? ((param) & 0xffff) : \
        XPROF_DEFAULT_BUFSIZE) * 1024*1024)

//
// Acquire and release global access lock
//

#define XProfpLock() InterlockedCompareExchange(&DmProfileData->lock, 1, 0)
#define XProfpUnlock() (DmProfileData->lock = 0)

//
// Disable/enable interrupts
//

#define XProfpDisableInterrupts() KfRaiseIrql(HIGH_LEVEL)
#define XProfpRestoreInterrupts(irql) KfLowerIrql(irql)

BOOL DmProfileEnable;
XProfpGlobals *DmProfileData;
PSWAP_CONTEXT_NOTIFY_ROUTINE DmProfileSavedCtxSwapNotify;

__declspec(naked)
VOID
__stdcall
_CAP_Start_Profiling(
    VOID* caller,
    VOID* callee
    )
{
    /*
        ULONG* buf;

    loop:
        buf = DmProfileData->bufnext
        if buf >= DmProfileData->bufend, return
        Atomical incremnt DmProfileData->bufnext by 4 ULONGs
        if failed, goto loop

        buf[0] = timestamp-high
        buf[1] = timestamp-low
        buf[2] = caller
        buf[3] = callee

     */

    __asm {
        push    ecx
        mov     ecx, DmProfileData
        test    ecx, ecx
        jz      ret2

        push    eax
        push    edx
        mov     eax, [ecx]          ; eax = DmProfileData->bufnext
loop1:
        cmp     eax, [ecx+4]        ; DmProfileData->bufnext >= DmProfileData->bufend?
        jae     ret1
        lea     edx, [eax+16]       ; DmProfileData->bufnext += 4
        cmpxchg [ecx], edx
        jnz     loop1

        mov     ecx, eax
        rdtsc
        mov     [ecx], edx          ; timestamp-high
        mov     [ecx+4], eax        ; timestamp-low
        mov     eax, [esp+16]       ; caller - 3 pushes + return address
        mov     [ecx+8], eax
        mov     eax, [esp+20]       ; callee
        mov     [ecx+12], eax

ret1:
        pop     edx
        pop     eax
ret2:
        pop     ecx
        ret     8
    }
}

__declspec(naked)
VOID
__stdcall
_CAP_End_Profiling(
    VOID* caller
    )
{
    // Same logic as above, except the record is smaller by 1 ULONG

    __asm {
        push    ecx
        mov     ecx, DmProfileData
        test    ecx, ecx
        jz      ret2

        push    eax
        push    edx
        mov     eax, [ecx]          ; eax = DmProfileData->bufnext
loop1:
        cmp     eax, [ecx+4]        ; DmProfileData->bufnext >= DmProfileData->bufend?
        jae     ret1
        lea     edx, [eax+12]       ; DmProfileData->bufnext += 3
        cmpxchg [ecx], edx
        jnz     loop1

        mov     ecx, eax
        rdtsc
        bts     edx, 29             ; timestamp-high | XPROFREC_FASTCAP_END
        mov     [ecx], edx
        mov     [ecx+4], eax        ; timestamp-low
        mov     eax, [esp+16]       ; caller
        mov     [ecx+8], eax

ret1:
        pop     edx
        pop     eax
ret2:
        pop     ecx
        ret     4
    }
}

__declspec(naked)
VOID
__stdcall
DmProfileEmitControlRecord(
    ULONG type,
    ULONG param
    )
{
    // Identical to _CAP_Start_Profiling except
    // the record is marked as XPROFREC_CONTROL.

    __asm {
        push    eax
        push    ecx
        push    edx
        mov     ecx, DmProfileData
        mov     eax, [ecx]          ; eax = DmProfileData->bufnext
loop1:
        cmp     eax, [ecx+4]        ; DmProfileData->bufnext >= DmProfileData->bufend?
        jae     ret1
        lea     edx, [eax+16]       ; DmProfileData->bufnext += 4
        cmpxchg [ecx], edx
        jnz     loop1

        mov     ecx, eax
        rdtsc
        or      edx, XPROFREC_CONTROL
        mov     [ecx], edx          ; timestamp-high
        mov     [ecx+4], eax        ; timestamp-low
        mov     eax, [esp+16]       ; caller - 3 pushes + return address
        mov     [ecx+8], eax
        mov     eax, [esp+20]       ; callee
        mov     [ecx+12], eax

ret1:
        pop     edx
        pop     ecx
        pop     eax
        ret     8
    }
}

VOID
FASTCALL
DmProfileThreadSwitchNotifyCallback(
    HANDLE OldThreadId,
    HANDLE NewThreadId
    )
{
    DmProfileEmitControlRecord(XPROF_THREAD_SWITCH, (ULONG) NewThreadId);

    // Call the original notification function
    if (DmProfileSavedCtxSwapNotify) {
        (*DmProfileSavedCtxSwapNotify)(OldThreadId, NewThreadId);
    }
}

//
// Caller of the first DPC notification seen during a session.  The 5849 build
// records this in the profile file header (it is otherwise unused).
//
ULONG DmProfileDpcFirstCaller;

VOID
FASTCALL
DmProfileDpcDispatchNotifyCallback(
    VOID* dpcproc,
    ULONG param
    )
{
    if (!DmProfileDpcFirstCaller) {
        DmProfileDpcFirstCaller = (ULONG) __builtin_return_address(0);
    }
    DmProfileEmitControlRecord(XPROF_DPC_BEGIN+param, (ULONG)dpcproc);
}

//
// Profile log file (.cap) support.  The log file name is supplied by
// DmStartProfiling and the data is written when profiling is stopped.
//
#define DMCAP_FILENAME_MAX 0x104
#define DMCAP_DEFAULT_BUFSIZE 0x2000000

static CHAR DmProfileFileName[DMCAP_FILENAME_MAX];
static LARGE_INTEGER DmProfileStartTime;

#define DMCAP_HRBUSY        ((HRESULT)0x800700AA)  // HRESULT_FROM_WIN32(ERROR_BUSY)
#define DMCAP_HRNOMEM       ((HRESULT)0x80070008)  // HRESULT_FROM_WIN32(ERROR_NOT_ENOUGH_MEMORY)
#define DMCAP_HRNOTACTIVE   ((HRESULT)0x82DB0018)  // no profiling session to stop
#define DMCAP_HRRESTARTED   ((HRESULT)0x02DB0006)  // session restarted while running
#define DMCAP_HRNOTIMPL     ((HRESULT)0x82DB0000)

//
// Profile data file header: one 4K page.
//
typedef struct _DMCAP_FILE_HEADER {
    ULONG version;                              // 0x000
    ULONG module_count;                         // 0x004
    struct {                                    // 0x008 + 16 * 0x40
        ULONG loadaddr;
        ULONG size;
        ULONG timestamp;
        ULONG reserved;
        CHAR name[XPROF_MAX_MODULE_NAMELEN];
    } modules[XPROF_MAX_MODULES];
    LARGE_INTEGER start_time;                   // 0x408 system time at start
    ULONG dpc_first_caller;                     // 0x410
    CHAR xbox_name[0x100];                      // 0x414
    struct {                                    // 0x514 + 16 * 0x18
        ULONG signature;                        //  NB10 or RSDS
        ULONG data[5];
    } debuginfo[XPROF_MAX_MODULES];
    UCHAR reserved[0x1000-0x694];               // .... = 0x1000
} DMCAP_FILE_HEADER;

#define DMCAP_SIG_NB10 0x3031424e
#define DMCAP_SIG_RSDS 0x53445352
#define DMCAP_HR_NOTFOUND ((HRESULT)0x80070490)  // HRESULT_FROM_WIN32(ERROR_NOT_FOUND)

// Fields of the in-memory XBE image header that postdate the xbeimage.h
// layout we build against.
#define DMCAP_XBE_BASE            0x10000
#define DMCAP_XBE_HEADER_SIZE     (*(PULONG)(DMCAP_XBE_BASE + 0x110))
#define DMCAP_XBE_NT_SIZEOFIMAGE  (*(PULONG)(DMCAP_XBE_BASE + 0x140))
#define DMCAP_XBE_NT_TIMESTAMP    (*(PULONG)(DMCAP_XBE_BASE + 0x148))
#define DMCAP_XBE_PDB_INFO        (*(PULONG*)(DMCAP_XBE_BASE + 0x180))

static PIMAGE_NT_HEADERS DmCapImageNtHeader(PVOID base)
{
    PIMAGE_DOS_HEADER dos = (PIMAGE_DOS_HEADER)base;
    PIMAGE_NT_HEADERS nt;

    if (!dos || dos == (PIMAGE_DOS_HEADER)-1 || dos->e_magic != IMAGE_DOS_SIGNATURE)
        return NULL;
    nt = (PIMAGE_NT_HEADERS)((PUCHAR)base + dos->e_lfanew);
    return (nt->Signature == IMAGE_NT_SIGNATURE) ? nt : NULL;
}

//
// Locate the CodeView record of a loaded image.
//
static PULONG DmCapFindCodeView(PVOID base)
{
    PIMAGE_DEBUG_DIRECTORY dir;
    ULONG size, count;
    PULONG rec = NULL;

    dir = (PIMAGE_DEBUG_DIRECTORY)RtlImageDirectoryEntryToData(base, TRUE,
        IMAGE_DIRECTORY_ENTRY_DEBUG, &size);
    if (!dir)
        return NULL;
    for (count = size / sizeof(IMAGE_DEBUG_DIRECTORY); count--; ) {
        if (dir[count].Type == IMAGE_DEBUG_TYPE_CODEVIEW)
            rec = (PULONG)((PUCHAR)base + dir[count].PointerToRawData);
    }
    if (rec && (rec[0] == DMCAP_SIG_NB10 || rec[0] == DMCAP_SIG_RSDS))
        return rec;
    return NULL;
}

//
// Fetch the debug signature (NB10/RSDS record) for a loaded module.
//
static HRESULT DmCapGetDebugInfo(PLDR_DATA_TABLE_ENTRY entry, ULONG out[6])
{
    PULONG rec;
    ULONG i;

    if ((entry->Flags & LDRP_ENTRY_XE_IMAGE) && DMCAP_XBE_HEADER_SIZE > 0x180 &&
            DMCAP_XBE_PDB_INFO) {
        rec = DMCAP_XBE_PDB_INFO;
    } else {
        rec = DmCapFindCodeView(entry->DllBase);
    }
    if (!rec)
        return DMCAP_HR_NOTFOUND;

    out[0] = rec[0];
    if (rec[0] == DMCAP_SIG_NB10) {
        out[1] = rec[1];
        out[2] = rec[2];
        out[3] = rec[3];
    } else if (rec[0] == DMCAP_SIG_RSDS) {
        for (i = 1; i <= 5; i++)
            out[i] = rec[i];
    } else {
        return DMCAP_HR_NOTFOUND;
    }
    return XBDM_NOERR;
}

static DMCAP_FILE_HEADER* DmCapGetFileHeader(VOID)
{
    DMCAP_FILE_HEADER* hdr;
    PLIST_ENTRY head, list;
    ULONG count = 0;
    DWORD cch;

    hdr = (DMCAP_FILE_HEADER*) MmAllocateSystemMemory(sizeof(*hdr), PAGE_READWRITE);
    if (!hdr)
        return NULL;
    memset(hdr, 0, sizeof(*hdr));
    hdr->version = XPROF_FILE_VERSION;

    head = g_dmi.LoadedModuleList;
    for (list = head->Flink; list != head && count < XPROF_MAX_MODULES;
            list = list->Flink) {
        PLDR_DATA_TABLE_ENTRY entry =
            CONTAINING_RECORD(list, LDR_DATA_TABLE_ENTRY, InLoadOrderLinks);
        ULONG len = entry->BaseDllName.Length / sizeof(WCHAR);
        PIMAGE_NT_HEADERS nt;
        WCHAR* wstr;
        CHAR* str;

        hdr->modules[count].loadaddr = (ULONG) entry->DllBase;
        if (entry->Flags & LDRP_ENTRY_XE_IMAGE) {
            hdr->modules[count].size = DMCAP_XBE_NT_SIZEOFIMAGE;
            hdr->modules[count].timestamp = DMCAP_XBE_NT_TIMESTAMP;
        } else {
            hdr->modules[count].size = entry->SizeOfImage;
            nt = DmCapImageNtHeader(entry->DllBase);
            hdr->modules[count].timestamp = nt ? nt->FileHeader.TimeDateStamp : 0;
        }
        if (len >= XPROF_MAX_MODULE_NAMELEN-1) {
            // The base DLL name is too long; skip this module.
            continue;
        }
        wstr = entry->BaseDllName.Buffer;
        str = hdr->modules[count].name;
        while (len--)
            *str++ = (CHAR) *wstr++;
        *str = 0;
        if (FAILED(DmCapGetDebugInfo(entry, &hdr->debuginfo[count].signature)))
            hdr->debuginfo[count].signature = 0;
        count++;
    }
    hdr->module_count = count;
    hdr->start_time = DmProfileStartTime;
    hdr->dpc_first_caller = DmProfileDpcFirstCaller;
    cch = sizeof(hdr->xbox_name);
    DmGetXboxName(hdr->xbox_name, &cch);
    return hdr;
}

//
// Write the stopped profiling session to the log file and release the buffer.
//
static NTSTATUS DmCapWriteLogFile(XProfpGlobals* xprofData)
{
    BYTE* bufstart = (BYTE*) xprofData->bufstart;
    BYTE* bufend = (BYTE*) xprofData->bufnext_stopped;
    HANDLE file;
    DMCAP_FILE_HEADER* hdr;
    NTSTATUS status;
    IO_STATUS_BLOCK iosb;
    FILE_END_OF_FILE_INFORMATION endOfFile;
    FILE_ALLOCATION_INFORMATION allocation;
    ULONG count, bufsize;

    status = FCreateFile(&file, GENERIC_WRITE | SYNCHRONIZE, DmProfileFileName,
        NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ, FILE_OVERWRITE_IF,
        FILE_SYNCHRONOUS_IO_NONALERT);
    if (!NT_SUCCESS(status))
        return status;

    if (!bufstart || !bufend || bufend <= bufstart) {
        NtClose(file);
        return STATUS_UNSUCCESSFUL;
    }

    count = bufend - bufstart;
    ASSERT(((ULONG_PTR) bufstart % PAGE_SIZE) == 0);

    hdr = DmCapGetFileHeader();
    if (!hdr) {
        status = STATUS_NO_MEMORY;
    } else {
        status = NtWriteFile(file, NULL, NULL, NULL, &iosb, hdr, sizeof(*hdr), NULL);
        if (NT_SUCCESS(status))
            status = NtWriteFile(file, NULL, NULL, NULL, &iosb, bufstart,
                (count + 511) & ~511, NULL);
        if (NT_SUCCESS(status)) {
            count += sizeof(*hdr);
            endOfFile.EndOfFile.QuadPart = count;
            status = NtSetInformationFile(file, &iosb, &endOfFile,
                sizeof(endOfFile), FileEndOfFileInformation);
            if (NT_SUCCESS(status)) {
                allocation.AllocationSize.QuadPart = count;
                status = NtSetInformationFile(file, &iosb, &allocation,
                    sizeof(allocation), FileAllocationInformation);
            }
        }
    }
    NtClose(file);
    if (hdr)
        MmFreeSystemMemory(hdr, sizeof(*hdr));

    // The session is over: release the data buffer and reset the globals.
    bufsize = xprofData->start_param ? xprofData->start_param : DMCAP_DEFAULT_BUFSIZE;
    MmDbgFreeMemory(xprofData->bufstart, bufsize);
    memset(xprofData, 0, sizeof(*xprofData));
    return status;
}

//
// Start, stop or annotate a profiling session.
//
//  XPROF_START:   szFile is the log file name, cbBuf the buffer size in bytes
//                 (0 selects the 32MB default)
//  XPROF_STOP:    stop collecting; the log is written by DmStopProfiling
//  XPROF_COMMENT: szFile carries the user-defined record parameter
//
static HRESULT DmpProfileControl(ULONG Action, LPCSTR szFile, ULONG cbBuf)
{
    HRESULT hr = XBDM_NOERR;
    KIRQL irql;
    ULONG tid;

    switch (Action) {
    case XPROF_COMMENT:
        DmProfileEmitControlRecord(XPROF_COMMENT, (ULONG) szFile);
        return XBDM_NOERR;
    case XPROF_START:
    case XPROF_STOP:
        break;
    default:
        return DMCAP_HRNOTIMPL;
    }

    if (XProfpLock() != 0)
        return DMCAP_HRBUSY;

    tid = (ULONG) PsGetCurrentThread()->UniqueThread;

    if (Action == XPROF_STOP) {
        if (!DmProfileData->bufstart || DmProfileData->bufnext_stopped) {
            hr = DMCAP_HRNOTACTIVE;
        } else {
            irql = XProfpDisableInterrupts();
            *g_dmi.CtxSwapNotifyRoutine = (PVOID)DmProfileSavedCtxSwapNotify;
            DmProfileSavedCtxSwapNotify = NULL;
            *g_dmi.DpcDispatchNotifyRoutine = NULL;
            DmProfileEmitControlRecord(XPROF_STOP, tid);
            DmProfileData->bufnext_stopped = DmProfileData->bufnext;
            DmProfileData->bufnext = DmProfileData->bufend;
            XProfpRestoreInterrupts(irql);
        }
    } else {
        ULONG oldsize = DmProfileData->start_param ?
            DmProfileData->start_param : DMCAP_DEFAULT_BUFSIZE;
        ULONG newsize = cbBuf ? cbBuf : DMCAP_DEFAULT_BUFSIZE;
        ULONG* buf = DmProfileData->bufstart;
        BOOL fWasRunning = FALSE;

        strncpy(DmProfileFileName, szFile, DMCAP_FILENAME_MAX);
        DmProfileFileName[DMCAP_FILENAME_MAX - 1] = 0;

        if (buf) {
            // An earlier session exists: discard it, reusing its buffer when
            // the size matches.
            fWasRunning = (DmProfileData->bufnext_stopped == NULL);
            irql = XProfpDisableInterrupts();
            DmProfileData->bufnext_stopped = NULL;
            DmProfileData->bufnext = NULL;
            DmProfileData->bufend = NULL;
            DmProfileData->bufstart = NULL;
            DmProfileData->start_param = 0;
            DmProfileData->start_type = 0;
            *g_dmi.CtxSwapNotifyRoutine = NULL;
            if (g_dmi.DpcDispatchNotifyRoutine)
                *g_dmi.DpcDispatchNotifyRoutine = NULL;
            XProfpRestoreInterrupts(irql);
            if (oldsize != newsize) {
                MmDbgFreeMemory(buf, oldsize);
                buf = NULL;
            }
        }
        if (!buf)
            buf = (ULONG*)MmDbgAllocateMemory(newsize, PAGE_READWRITE|PAGE_WRITECOMBINE);
        if (!buf) {
            hr = DMCAP_HRNOMEM;
        } else {
            irql = XProfpDisableInterrupts();
            DmProfileData->bufstart = buf;
            DmProfileData->bufnext = buf;
            DmProfileData->bufend = (ULONG*)((UCHAR*)buf + newsize - XPROFREC_MAXSIZE);
            DmProfileData->start_param = cbBuf;
            DmProfileData->start_type = 1;
            DmProfileEmitControlRecord(XPROF_START, tid);
            if (!fWasRunning) {
                DmProfileSavedCtxSwapNotify =
                    (PSWAP_CONTEXT_NOTIFY_ROUTINE)*g_dmi.CtxSwapNotifyRoutine;
                *g_dmi.CtxSwapNotifyRoutine = (PVOID)DmProfileThreadSwitchNotifyCallback;
                if (g_dmi.DpcDispatchNotifyRoutine)
                    *g_dmi.DpcDispatchNotifyRoutine = (PVOID)DmProfileDpcDispatchNotifyCallback;
            }
            XProfpRestoreInterrupts(irql);
            hr = fWasRunning ? DMCAP_HRRESTARTED : XBDM_NOERR;
        }
    }
    XProfpUnlock();
    return hr;
}

HRESULT DmStartProfiling(LPCSTR szLogFileName, DWORD dwDataBufferSize)
{
    KeQuerySystemTime(&DmProfileStartTime);
    return DmpProfileControl(XPROF_START, szLogFileName, dwDataBufferSize);
}

HRESULT DmStopProfiling(VOID)
{
    HRESULT hr = DmpProfileControl(XPROF_STOP, NULL, 0);

    if (SUCCEEDED(hr)) {
        // Prevent other threads from freeing the profile data buffer while it
        // is written to disk.
        if (XProfpLock() != 0)
            return DMCAP_HRBUSY;
        hr = DmCapWriteLogFile(DmProfileData);
        hr = RtlNtStatusToDosError(hr);
        if ((LONG) hr > 0)
            hr = (hr & 0xffff) | 0x80070000;
        DmProfileData->lock = 0;
        if (SUCCEEDED(hr))
            hr = XBDM_NOERR;
    }
    return hr;
}
