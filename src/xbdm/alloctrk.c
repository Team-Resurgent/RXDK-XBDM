/*
 * alloctrk.c - title allocation tracking (DmRegisterAllocationType and
 * friends).  Behaviour reconstructed from xbdm.dll 5849.4.
 */
#include "dmp.h"
#undef DeleteFile
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

NTSYSAPI VOID NTAPI RtlAssert(PVOID, PVOID, ULONG, PCHAR);

#define DM_TRACK_MASK 0x01FF
#define ATK_TAG 'xmem'
#define ATK_MAX_TYPES 0x10000
#define ATK_FIRST_USER_TYPE 14

typedef struct _ATK_ENTRY {
    struct _ATK_ENTRY *Next;
    USHORT Type;
    SIZE_T Size;            /* unaligned, at offset 6 */
    PVOID Ptr;              /* unaligned, at offset 10 */
    ULONG Stack[1];
} __attribute__((packed)) ATK_ENTRY, *PATK_ENTRY;

/* set by the (unported) memtrack command / ini line */
DWORD g_dwMemTrackFlags;
DWORD g_dwMemTrackStackDepth;
/* persisted (ini) values; applied to the live values at startup */
DWORD g_dwMemTrackIniFlags;
DWORD g_dwMemTrackIniDepth;
/* depth requested by "memtrack cmd=enableonce" (0x457be4) */
DWORD g_dwMemTrackOnceDepth;

static PATK_ENTRY g_pHistory;
static DWORD g_cHistory;
static DWORD g_cTypes = ATK_FIRST_USER_TYPE;
static LPSTR *g_rgszTypeNames;

static const char *const g_rgszInternalTypes[ATK_FIRST_USER_TYPE] = {
    "heap", "virtual-mapped memory", "contiguous memory", "system memory",
    "debugger memory", "kernel pool", "directory object", "event", "file",
    "I/O completion", "mutex", "semaphore", "timer", "thread"
};

static const char *AtkTypeName(DWORD t)
{
    if (t < ATK_FIRST_USER_TYPE) return g_rgszInternalTypes[t];
    return g_rgszTypeNames ? g_rgszTypeNames[t] : "";
}

/* Table of every type name, indexed by type (0x457bf0). */
static BOOL AtkEnsureTable(void)
{
    DWORD i;

    if (g_rgszTypeNames == NULL) {
        g_rgszTypeNames = (LPSTR *)DmAllocatePool(ATK_MAX_TYPES * sizeof(LPSTR));
        if (g_rgszTypeNames == NULL)
            return FALSE;
        for (i = 0; i < ATK_FIRST_USER_TYPE; i++)
            g_rgszTypeNames[i] = (LPSTR)g_rgszInternalTypes[i];
    }
    return TRUE;
}

static void AtkReport(const char *fmt, ...)
{
    char buf[0x200];
    va_list ap;
    va_start(ap, fmt);
    if (_vsnprintf(buf, sizeof(buf), fmt, ap) < 0) buf[sizeof(buf) - 1] = 0;
    va_end(ap);
    if (!(g_dwMemTrackFlags & 0x100))
        DbgPrint("DM: %s\n", buf);
    else
        RtlAssert(buf, "alloctrk.c", 0x6f, NULL);
}

static BOOL AtkTypeEnabled(USHORT t)
{
    if (t == 0) return g_dwMemTrackFlags & 1;
    if (t == 1) return (g_dwMemTrackFlags >> 1) & 1;
    if (t < ATK_FIRST_USER_TYPE) return TRUE;
    return (g_dwMemTrackFlags >> 7) & 1;
}

static HRESULT AtkInsert(ULONG skip, PVOID p, SIZE_T cb, USHORT type)
{
    PATK_ENTRY e;
    KIRQL irql;

    if (!(g_dwMemTrackFlags & 0x1ff)) return 0x80070426;
    if (type >= g_cTypes) return E_INVALIDARG;
    if (!AtkTypeEnabled(type)) return 1;

    e = (PATK_ENTRY)DmAllocatePoolWithTag(g_dwMemTrackStackDepth * 4 + 0xe, ATK_TAG);
    if (!e) {
        AtkReport("unable to allocate buffer for allocation tracking");
        return E_OUTOFMEMORY;
    }
    e->Ptr = p;
    e->Size = cb;
    e->Type = type;
    if (g_dwMemTrackStackDepth) {
        ULONG hash;
        memset(e->Stack, 0, g_dwMemTrackStackDepth * 4);
        RtlCaptureStackBackTrace(skip, g_dwMemTrackStackDepth, (PVOID *)e->Stack, &hash);
    }
    irql = KeRaiseIrqlToDpcLevel();
    e->Next = g_pHistory;
    ++g_cHistory;
    g_pHistory = e;
    KfLowerIrql(irql);
    return 0;
}

static HRESULT AtkRemove(PVOID p, SIZE_T cb, USHORT type)
{
    PATK_ENTRY e, prev = NULL;
    KIRQL irql;
    HRESULT hr;

    if (!(g_dwMemTrackFlags & 0x1ff) || type >= g_cTypes || !AtkTypeEnabled(type))
        return 0;

    irql = KeRaiseIrqlToDpcLevel();
    for (e = g_pHistory; e; prev = e, e = e->Next)
        if (e->Ptr == p) break;

    if (!e) {
        AtkReport("no history tracking found freeing %s @ %p size %d", AtkTypeName(type), p, cb);
        hr = 0x80070490;
    } else if (e->Type != type) {
        AtkReport("mismatch allocator @ %p (was %s, expected %s)", p,
                  AtkTypeName(e->Type), AtkTypeName(type));
        hr = E_INVALIDARG;
    } else if (cb != 0 && cb != e->Size) {
        AtkReport("invalid size freeing %s @ %p", AtkTypeName(type), p);
        hr = 0x80070018;
    } else {
        if (prev) prev->Next = e->Next; else g_pHistory = e->Next;
        ASSERT(g_cHistory != 0);
        --g_cHistory;
        hr = 0;
    }
    KfLowerIrql(irql);
    if (hr >= 0 && e) DmFreePool(e);
    return hr;
}

HRESULT DmQueryAllocationTypeName(USHORT AllocationType, LPSTR pszName, SIZE_T nSize)
{
    const char *name;
    if (AllocationType >= g_cTypes) return E_INVALIDARG;
    name = AtkTypeName(AllocationType);
    strncpy(pszName, name, nSize);
    pszName[nSize - 1] = 0;
    return strlen(name) >= nSize ? 0x82DB0105 : XBDM_NOERR;
}

HRESULT DmRegisterAllocationType(LPCSTR pszName, USHORT *pType)
{
    LPSTR copy;
    if (!(g_dwMemTrackFlags & 0x1ff)) return 0x80070426;
    if (g_cTypes >= ATK_MAX_TYPES) return 0x800703FB;
    copy = (LPSTR)DmAllocatePool(strlen(pszName) + 1);
    if (!copy) return E_OUTOFMEMORY;
    strcpy(copy, pszName);
    if (!AtkEnsureTable()) { DmFreePool(copy); return E_OUTOFMEMORY; }
    g_rgszTypeNames[g_cTypes] = copy;
    *pType = (USHORT)g_cTypes++;
    return XBDM_NOERR;
}

HRESULT DmInsertAllocationEntry(PVOID AllocPtr, SIZE_T AllocSize, USHORT AllocType)
{
    if (AllocType < ATK_FIRST_USER_TYPE) return E_INVALIDARG;
    return AtkInsert(2, AllocPtr, AllocSize, AllocType);
}

HRESULT DmRemoveAllocationEntry(PVOID AllocPtr, SIZE_T AllocSize, USHORT AllocType)
{
    if (AllocType < ATK_FIRST_USER_TYPE) return E_INVALIDARG;
    return AtkRemove(AllocPtr, AllocSize, AllocType);
}

/* 0x41bb67: dump the raw history list to a file. */
static HRESULT DmpMemTrackSave(LPCSTR szFile)
{
    HANDLE h = NULL;
    IO_STATUS_BLOCK iosb;
    NTSTATUS st;
    PATK_ENTRY e;
    ULONG cb;
    HRESULT hr;

    if (!(g_dwMemTrackFlags & 0x1ff))
        return 0x80070426;
    st = FCreateFile(&h, 0x40110000, szFile, NULL, 0x80, 1, 5, 0x20);
    if (NT_SUCCESS(st)) {
        cb = g_dwMemTrackStackDepth * 4 + 0xe;
        DmStop();
        for (e = g_pHistory; e; e = e->Next) {
            st = NtWriteFile(h, NULL, NULL, NULL, &iosb, e, cb, NULL);
            if (!NT_SUCCESS(st))
                break;
        }
        DmGo();
    }
    if (h != NULL) {
        if (!NT_SUCCESS(st)) {
            FILE_DISPOSITION_INFORMATION fdi;
            fdi.DeleteFile = TRUE;
            NtSetInformationFile(h, &iosb, &fdi, sizeof fdi, FileDispositionInformation);
        }
        NtClose(h);
    }
    hr = (HRESULT)RtlNtStatusToDosError(st);
    if (hr > 0)
        hr = (hr & 0xffff) | 0x80070000;
    return hr;
}

/* Called when the ini file contains a "memtrack" line. */
void DmpMemTrackFromIni(LPCSTR szLine)
{
    FGetDwParam(szLine, "flags", &g_dwMemTrackIniFlags);
    FGetDwParam(szLine, "stackdepth", &g_dwMemTrackIniDepth);
    g_dwMemTrackIniFlags &= 0x7fffffff;
}

/* memtrack cmd=enable|enableonce|disable|save|queryflags|querystackdepth|querytype */
HRESULT HrMemTrack(LPCSTR sz, LPSTR szResp, DWORD cchResp, PDM_CMDCONT pdmcc)
{
    char szCmd[32];
    DWORD depth, flags, type;
    HRESULT hr;

    if (!FGetSzParam(sz, "cmd", szCmd, sizeof szCmd))
        goto bad;
    if (!_stricmp(szCmd, "enable") || !_stricmp(szCmd, "enableonce")) {
        BOOL fOnce = !_stricmp(szCmd, "enableonce");
        depth = 0;
        flags = DM_TRACK_MASK;
        FGetDwParam(sz, "stackdepth", &depth);
        FGetDwParam(sz, "flags", &flags);
        if (depth > 0x20 || (flags & 0xff) == 0)
            goto bad;
        if (fOnce) {
            g_dwMemTrackIniFlags |= 0x80000000;
            g_dwMemTrackOnceDepth = depth;
            g_dwMemTrackFlags = flags;
        } else {
            g_dwMemTrackIniDepth = depth;
            g_dwMemTrackIniFlags = (g_dwMemTrackIniFlags & ~DM_TRACK_MASK) | flags;
            WriteIniFile();
        }
        return XBDM_NOERR;
    }
    if (!_stricmp(szCmd, "disable")) {
        g_dwMemTrackIniFlags &= ~DM_TRACK_MASK;
        WriteIniFile();
        return XBDM_NOERR;
    }
    if (!_stricmp(szCmd, "save")) {
        char szFile[0x140];

        if (!FGetSzParam(sz, "filename", szFile, sizeof szFile))
            goto bad;
        hr = DmpMemTrackSave(szFile);
        if (hr < 0) {
            _snprintf(szResp, cchResp, "HRESULT 0x%x", hr);
            szResp[cchResp - 1] = 0;
            return hr;
        }
        return XBDM_NOERR;
    }
    if (!_stricmp(szCmd, "querystackdepth")) {
        _snprintf(szResp, cchResp, "0x%x", g_dwMemTrackStackDepth);
        szResp[cchResp - 1] = 0;
        return XBDM_NOERR;
    }
    if (!_stricmp(szCmd, "queryflags")) {
        _snprintf(szResp, cchResp, "0x%x", g_dwMemTrackFlags);
        szResp[cchResp - 1] = 0;
        return XBDM_NOERR;
    }
    if (!_stricmp(szCmd, "querytype")) {
        if (!FGetDwParam(sz, "type", &type))
            goto bad;
        hr = DmQueryAllocationTypeName((USHORT)type, szResp, cchResp);
        return hr;
    }
bad:
    _snprintf(szResp, cchResp, "HRESULT 0x%x", E_INVALIDARG);
    szResp[cchResp - 1] = 0;
    return E_INVALIDARG;
}

/* kernel "tell" entry points (DMTELL 10/11): no user-type restriction */
ULONG DmpAllocTrackInsert(ULONG skip, PVOID p, SIZE_T cb, USHORT type) { return AtkInsert(skip, p, cb, type); }
ULONG DmpAllocTrackRemove(PVOID p, SIZE_T cb, USHORT type) { return AtkRemove(p, cb, type); }

/* ---- title-load kernel allocator hooks (0x41ba30 / 0x41b8ba) ---------- */
#define KERN_BASE 0x80010000UL

static PIMAGE_EXPORT_DIRECTORY KernelExportDir(void)
{
    PIMAGE_DOS_HEADER dos = (PIMAGE_DOS_HEADER)KERN_BASE;
    PIMAGE_NT_HEADERS nt = (PIMAGE_NT_HEADERS)(KERN_BASE + dos->e_lfanew);

    return (PIMAGE_EXPORT_DIRECTORY)(KERN_BASE +
        nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT].VirtualAddress);
}

/* 0x41b9f6: address of the kernel export with the given ordinal */
static PVOID KernelExportByOrdinal(ULONG ord)
{
    PIMAGE_EXPORT_DIRECTORY exp = KernelExportDir();
    ULONG idx = ord - exp->Base;
    PULONG eat = (PULONG)(KERN_BASE + exp->AddressOfFunctions);

    if (idx < exp->NumberOfFunctions && eat[idx] != 0)
        return (PVOID)(KERN_BASE + eat[idx]);
    return NULL;
}

/* 0x41b884: ordinal of the kernel export at the given address, or -1 */
static LONG KernelOrdinalOf(PIMAGE_EXPORT_DIRECTORY exp, ULONG addr)
{
    PULONG eat = (PULONG)(KERN_BASE + exp->AddressOfFunctions);
    ULONG i;

    for (i = 0; i < exp->NumberOfFunctions; i++)
        if (eat[i] == addr - KERN_BASE)
            return (LONG)(i + exp->Base);
    return -1;
}

static PVOID (__stdcall *g_pfnExAllocatePool)(SIZE_T);              /* 0x457bd0 */
static PVOID (__stdcall *g_pfnExAllocatePoolWithTag)(SIZE_T, ULONG); /* 0x457bcc */
static VOID (__stdcall *g_pfnExFreePool)(PVOID);                    /* 0x457bc8 */

static PVOID __stdcall HookMmAllocateContiguousMemory(SIZE_T cb)
{
    PVOID p = MmAllocateContiguousMemory(cb);
    if (p) AtkInsert(2, p, cb, 2);
    return p;
}

static PVOID __stdcall HookMmAllocateContiguousMemoryEx(SIZE_T cb, ULONG_PTR lo, ULONG_PTR hi, ULONG_PTR al, ULONG prot)
{
    PVOID p = MmAllocateContiguousMemoryEx(cb, lo, hi, al, prot);
    if (p) AtkInsert(2, p, cb, 2);
    return p;
}

static VOID __stdcall HookMmFreeContiguousMemory(PVOID p)
{
    AtkRemove(p, 0, 2);
    MmFreeContiguousMemory(p);
}

static PVOID __stdcall HookMmAllocateSystemMemory(SIZE_T cb, ULONG prot)
{
    PVOID p = MmAllocateSystemMemory(cb, prot);
    if (p) AtkInsert(2, p, cb, 3);
    return p;
}

static ULONG __stdcall HookMmFreeSystemMemory(PVOID p, SIZE_T cb)
{
    AtkRemove(p, cb, 3);
    return MmFreeSystemMemory(p, cb);
}

static PVOID __stdcall HookExAllocatePool(SIZE_T cb)
{
    PVOID p = g_pfnExAllocatePool(cb);
    if (p) AtkInsert(2, p, cb, 5);
    return p;
}

static PVOID __stdcall HookExAllocatePoolWithTag(SIZE_T cb, ULONG tag)
{
    PVOID p = g_pfnExAllocatePoolWithTag(cb, tag);
    if (p) AtkInsert(2, p, cb, 5);
    return p;
}

static VOID __stdcall HookExFreePool(PVOID p)
{
    AtkRemove(p, 0, 5);
    g_pfnExFreePool(p);
}

static PVOID __stdcall HookMmDbgAllocateMemory(SIZE_T cb, ULONG prot)
{
    PVOID p = MmDbgAllocateMemory(cb, prot);
    if (p) AtkInsert(2, p, cb, 4);
    return p;
}

static ULONG __stdcall HookMmDbgFreeMemory(PVOID p, SIZE_T cb)
{
    AtkRemove(p, cb, 4);
    return MmDbgFreeMemory(p, cb);
}

static const struct { ULONG Ordinal; ULONG Flag; PVOID Hook; } g_rgHooks[10] = {
    { 0xa5,  4,    HookMmAllocateContiguousMemory },
    { 0xa6,  4,    HookMmAllocateContiguousMemoryEx },
    { 0xab,  4,    HookMmFreeContiguousMemory },
    { 0xa7,  8,    HookMmAllocateSystemMemory },
    { 0xac,  8,    HookMmFreeSystemMemory },
    { 0xe,   0x20, HookExAllocatePool },
    { 0xf,   0x20, HookExAllocatePoolWithTag },
    { 0x11,  0x20, HookExFreePool },
    { 0x176, 0x10, HookMmDbgAllocateMemory },
    { 0x177, 0x10, HookMmDbgFreeMemory },
};

/* 0x41b8ba: redirect the title's kernel thunks through the hooks above */
static HRESULT DmpHookTitleThunks(PULONG pThunk)
{
    PIMAGE_EXPORT_DIRECTORY exp = KernelExportDir();

    if (exp == NULL)
        return 0x800700b6;
    for (; *pThunk != 0; pThunk++) {
        LONG ord = KernelOrdinalOf(exp, *pThunk);
        ULONG i;

        for (i = 0; i < 10; i++)
            if (ord == (LONG)g_rgHooks[i].Ordinal && (g_dwMemTrackFlags & g_rgHooks[i].Flag))
                break;
        if (i < 10)
            *pThunk = (ULONG)g_rgHooks[i].Hook;
    }
    __asm__ volatile ("cpuid" : : "a"(0) : "ebx", "ecx", "edx", "memory");
    return 0;
}

/* 0x41ba30: called when the title image is loaded */
HRESULT DmpMemTrackTitleLoad(void)
{
    HRESULT hr;

    ASSERT(g_pHistory == NULL);
    ASSERT(g_cHistory == 0);
    g_pfnExAllocatePool = KernelExportByOrdinal(0xe);
    g_pfnExAllocatePoolWithTag = KernelExportByOrdinal(0xf);
    g_pfnExFreePool = KernelExportByOrdinal(0x11);
    if (!g_pfnExAllocatePool || !g_pfnExAllocatePoolWithTag || !g_pfnExFreePool)
        return 0x80070490;
    if ((g_dwMemTrackIniFlags & 0x800000ff) == 0)
        return 0x80070426;
    if (!AtkEnsureTable())
        return 0x8007000e;
    if ((LONG)g_dwMemTrackIniFlags < 0) {
        g_dwMemTrackStackDepth = g_dwMemTrackOnceDepth;
    } else {
        g_dwMemTrackStackDepth = g_dwMemTrackIniDepth;
        g_dwMemTrackFlags = g_dwMemTrackIniFlags;
    }
    hr = DmpHookTitleThunks(*(PULONG *)0x10158);
    if (hr < 0)
        DbgPrint("DM: Failed to enable allocation tracking (0x%x)\n", hr);
    else
        DbgPrint("DM: Allocation tracking enabled (flags=0x%x, stackdepth=%d)\n",
            g_dwMemTrackFlags, g_dwMemTrackStackDepth);
    return hr;
}
