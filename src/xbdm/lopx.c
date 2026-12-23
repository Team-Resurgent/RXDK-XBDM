/*
 * lopx.c - CPU sampling profiler ("CPX"), exports 86/87 and the "lop" command.
 *
 * Reconstructed from xbdm.dll 5849.4 (functions 0x41bfe4 - 0x41d8f4; the
 * original source file is ntos\dm\lop\lopx.cpp).  The profiler maps a shadow
 * local APIC, programs a P6 performance counter, hooks IDT vectors 0x2c and
 * 0x2f and on every counter overflow records the interrupted EIP plus a call
 * stack into lock-free 64 KB buffers that a writer thread streams to a file.
 */
#include "dmp.h"
#include "dmext.h"
#include "csapi.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define LOP_NBUFFERS     100
#define LOP_BUFSIZE      0x10000
#define LOP_OUTSIZE      0x640000
#define LOP_NSPARE       200
#define LOP_CPU_HZ       0x2bb5c755          /* 733333333 */
#define LOP_FLUSH_MS     300
#define LOP_VEC_PERF     0x2c
#define LOP_VEC_SPURIOUS 0x2f

extern const unsigned long g_LopIntervalTable[0x401];
extern const unsigned long g_LopRngInit[0x265];

extern void __cdecl LopSpuriousIsr(void);
extern void __cdecl LopInterruptThunk(void);
NTSYSAPI VOID NTAPI RtlAssert(PVOID, PVOID, ULONG, PCHAR);
#define LOPASSERT(c) do { if (!(c)) RtlAssert((PVOID)#c, (PVOID)"lopx.cpp", __LINE__, NULL); } while (0)

/* ------------------------------------------------------------------ */
/* Lock-free stacks of buffer nodes (head = { offset, count|tag })      */
/* ------------------------------------------------------------------ */
typedef volatile unsigned long long LOPHEAD;
typedef struct _LOPNODE { LONG Next; LONG Reserved; } LOPNODE;

typedef struct _LOPBUFFERS {
    DWORD    Reserved0;            /* 0x000 */
    volatile LONG State;           /* 0x004 1 = running, 2 = stopping */
    BYTE     Pad[0x18];            /* 0x008 */
    LOPHEAD  Active;               /* 0x020 buffers with room */
    LOPHEAD  Full;                 /* 0x028 buffers waiting to be written */
    LOPNODE  Nodes[LOP_NBUFFERS];  /* 0x030 */
    volatile LONG Fill[LOP_NBUFFERS]; /* 0x350 */
    BYTE     Pad2[0x4e0 - 0x350 - LOP_NBUFFERS * 4];
    LOPHEAD  Spare;                /* 0x4e0 */
    LOPNODE  SpareNodes[LOP_NSPARE]; /* 0x4e8 */
    BYTE     Pad3[0x4368 - 0x4e8 - LOP_NSPARE * 8];
    PBYTE    Buf[LOP_NBUFFERS];    /* 0x4368 */
} LOPBUFFERS;

static LOPBUFFERS g_Lop;
#define LOPBASE ((PBYTE)&g_Lop)

static void LopHeadInit(void *p)         /* 0x41d484 */
{
    ((DWORD *)p)[0] = 0xffffffff;
    ((DWORD *)p)[1] = 0;
}

static void LopPush(LOPHEAD *head, LOPNODE *node)   /* 0x41d493 */
{
    DWORD hi = (DWORD)(*head >> 32), lo = (DWORD)*head;
    for (;;) {
        unsigned long long old = ((unsigned long long)hi << 32) | lo, nw, got;
        node->Next = lo;
        nw = ((unsigned long long)(hi + 0x10001) << 32) | (DWORD)((PBYTE)node - LOPBASE);
        got = __sync_val_compare_and_swap(head, old, nw);
        if (got == old) return;
        hi = (DWORD)(got >> 32); lo = (DWORD)got;
    }
}

static LOPNODE *LopPop(LOPHEAD *head)               /* 0x41d4ba */
{
    DWORD hi = (DWORD)(*head >> 32), lo = (DWORD)*head;
    for (;;) {
        unsigned long long old = ((unsigned long long)hi << 32) | lo, nw, got;
        if (lo == 0xffffffff) return NULL;
        nw = ((unsigned long long)(hi + 0xffff) << 32) | *(DWORD *)(LOPBASE + lo);
        got = __sync_val_compare_and_swap(head, old, nw);
        if (got == old) return (LOPNODE *)(LOPBASE + lo);
        hi = (DWORD)(got >> 32); lo = (DWORD)got;
    }
}

static void LopTakeAll(LOPHEAD *head)               /* 0x41d4f2 */
{
    DWORD hi = (DWORD)(*head >> 32), lo = (DWORD)*head;
    for (;;) {
        unsigned long long old = ((unsigned long long)hi << 32) | lo, nw, got;
        nw = ((unsigned long long)((hi & 0xffff0000) + 0x10000) << 32) | 0xffffffff;
        got = __sync_val_compare_and_swap(head, old, nw);
        if (got == old) return;
        hi = (DWORD)(got >> 32); lo = (DWORD)got;
    }
}

static int LopNodeIndex(LOPNODE *n) { return (int)(((PBYTE)n - LOPBASE) - 0x30) >> 3; }

static void LopResetBuffers(void)                   /* 0x41d2c0 */
{
    int i;
    LOPNODE *n;
    LopTakeAll(&g_Lop.Active);
    LopTakeAll(&g_Lop.Full);
    LopTakeAll(&g_Lop.Spare);
    for (i = 0; i < LOP_NBUFFERS; i++) {
        n = &g_Lop.Nodes[i];
        if (g_Lop.Buf[i]) {
            LopHeadInit(n);
            LopPush(&g_Lop.Active, n);
            memset(g_Lop.Buf[i], 0, LOP_BUFSIZE);
            g_Lop.Fill[i] = 0;
        }
    }
    for (i = 0; i < LOP_NSPARE; i++) {
        LopHeadInit(&g_Lop.SpareNodes[i]);
        LopPush(&g_Lop.Spare, &g_Lop.SpareNodes[i]);
    }
}

static void LopInitBuffers(void)                    /* 0x41d44e */
{
    LopHeadInit((void *)&g_Lop.Active);
    LopHeadInit((void *)&g_Lop.Full);
    LopHeadInit((void *)&g_Lop.Spare);
    LopResetBuffers();
}

/* ------------------------------------------------------------------ */
/* File header (0x10000 bytes written at the start of the trace file)   */
/* ------------------------------------------------------------------ */
#pragma pack(push, 1)
typedef struct _LOPHEADER {
    DWORD Version;              /* 0x000  0x105 */
    DWORD r04, r08;
    DWORD r0c;                  /* 0x00c  0x16d9 */
    DWORD r10;
    DWORD WriteErrors;          /* 0x014 */
    DWORD Complete;             /* 0x018 */
    DWORD r1c;
    DWORD ShortFlushes;         /* 0x020 */
    DWORD KernelBuild;          /* 0x024 */
    DWORD CpuHzLo, CpuHzHi;     /* 0x028 */
    ULONGLONG StartTime;        /* 0x030 unix seconds */
    ULONGLONG EndTime;          /* 0x038 */
    DWORD RamBytes;             /* 0x040 */
    DWORD r44, r48, r4c;
    BYTE  r50[8];
    CHAR  Target[500];          /* 0x058 */
    DWORD s24c;                 /* 0x24c  statistics block (0x10 dwords) */
    DWORD StackRecords;         /* 0x250 */
    DWORD WalkFailures;         /* 0x254 */
    DWORD s258;                 /* 0x258 0x38 */
    DWORD MaxRecord;            /* 0x25c */
    DWORD MinRecord;            /* 0x260 */
    DWORD TotalStackBytes;      /* 0x264 */
    DWORD s268;                 /* 0x268 100 */
    DWORD Records;              /* 0x26c */
    DWORD Dropped;              /* 0x270 */
    DWORD Interrupts;           /* 0x274 */
    DWORD Eligible;             /* 0x278 */
    DWORD Skipped;              /* 0x27c */
    DWORD Walked;               /* 0x280 */
    DWORD s284, s288;
    CHAR  Product[100];         /* 0x28c */
    CHAR  ImagePath[500];       /* 0x2f0 */
    BYTE  r4e4[0x5e8 - 0x4e4];
    CHAR  BoxName[0x104];       /* 0x5e8 */
    BYTE  r6ec[0x7f0 - 0x6ec];
    DWORD Hz2Lo, Hz2Hi;         /* 0x7f0 */
    BYTE  r7f8[4];
    DWORD KernelMajor;          /* 0x7fc */
    DWORD KernelMinor;          /* 0x800 */
    DWORD r804;                 /* 0x804 2 */
    BYTE  r808[0x910 - 0x808];
    BYTE  Rest[0x10000 - 0x910];
} LOPHEADER;
#pragma pack(pop)

static LOPHEADER g_LopHdr;

/* ------------------------------------------------------------------ */
/* Globals                                                              */
/* ------------------------------------------------------------------ */
static volatile ULONGLONG g_LopStartTsc;     /* 0x450e20 */
static PVOID   g_LopImageSet;                /* 0x450e28 */
static HANDLE  g_LopFile = INVALID_HANDLE_VALUE; /* 0x450e2c */
static volatile DWORD *g_LopApic;            /* 0x450e30 */
static PBYTE   g_LopStackCtx;                /* 0x450e34 */
static PBYTE   g_LopOutBuf;                  /* 0x450e38 */
static volatile LONG g_LopRunning;           /* 0x4565e0 */
static HANDLE  g_LopThread;                  /* 0x4565e4 */
static DWORD   g_LopWriterTid = 0xffffffff;  /* 0x44eea4 */
static DWORD   g_LopPeriod = 0x1e8480;       /* 0x44eea8 */
static DWORD   g_LopRng[0x265];              /* 0x455338 */

static volatile LONG g_LopSession;           /* 0x457bc0 */
static volatile LONG g_LopInit;              /* 0x457bc4 */
LONG           g_LopMode;                    /* 0x457bbc */

static void LopFatal(const char *s)
{
    DbgPrint("%s", s);
    DbgPrint("CPX: please try to free up disk space or memory\n");
    DbgBreakPoint();
}

/* ------------------------------------------------------------------ */
/* Sampling interval generator (lagged Fibonacci, 0x41d7c7 - 0x41d8b9)  */
/* ------------------------------------------------------------------ */
static DWORD LopRngNext(DWORD *r)                    /* 0x41d7c7 */
{
    LONG i = r[0x264], j = r[0x262], k = r[0x263];
    DWORD n1 = r[0] + 1;
    DWORD a = r[i + 2], b = r[k + 2];
    r[j + 2] = a + b;
    r[0x262] = (j + 1) % n1;
    r[0x263] = (k + 1) % n1;
    r[0x264] = (i + 1) % n1;
    return a + b;
}

static LONGLONG LopRngInterval(DWORD *r, DWORD period)   /* 0x41d823 */
{
    LONGLONG extra = 0, t;
    DWORD v = LopRngNext(r), w, idx;
    while ((v & 0x3ff) == 0x3ff) {
        t = (LONGLONG)((ULONGLONG)g_LopIntervalTable[0x3ff] * period) / 0x100000;
        extra += t;
        v = LopRngNext(r);
    }
    w = LopRngNext(r);
    idx = v & 0x3ff;
    t = (LONGLONG)(((ULONGLONG)(w % ((g_LopIntervalTable[idx + 1] - g_LopIntervalTable[idx]) - 1U)
                    + 1 + g_LopIntervalTable[idx])) * period) / 0x100000;
    return extra + t;
}

static DWORD LopInterval(DWORD *r, DWORD period, int fRandom)   /* 0x41d8b9 */
{
    LONGLONG v = LopRngInterval(r, period);
    if (!fRandom) return period;
    if (v >= 0) {
        if ((DWORD)(v >> 32) != 0) return 0xffffffff;
        if ((DWORD)v > 9) return (DWORD)v;
    }
    return 10;
}

/* ------------------------------------------------------------------ */
/* MSR / APIC / IDT helpers                                             */
/* ------------------------------------------------------------------ */
static void LopWrmsr(DWORD msr, DWORD value)         /* 0x41d7ad */
{
    __asm__ volatile("wrmsr" :: "c"(msr), "a"(value), "d"(0xffffffffu));
}

static void LopArm(DWORD event, DWORD period)        /* 0x41ce3f */
{
    DWORD iv;
    g_LopPeriod = period;
    iv = LopInterval(g_LopRng, period, 0);
    LopWrmsr(0x186, event);
    LopWrmsr(0xc1, (DWORD)-(LONG)iv);
}

#pragma pack(push, 1)
typedef struct { USHORT Limit; ULONG Base; } LOPIDTR;
#pragma pack(pop)

static volatile DWORD *LopIdtEntry(int vec, DWORD *lo, DWORD *hi)   /* 0x41cc0f */
{
    LOPIDTR idtr;
    volatile DWORD *e;
    __asm__ volatile("sidt %0" : "=m"(idtr));
    LOPASSERT(8 * vec + 7 <= idtr.Limit);
    e = (volatile DWORD *)(idtr.Base + vec * 8);
    *lo = e[0]; *hi = e[1];
    return e;
}

static void LopSetIdtHandler(int vec, DWORD handler, DWORD typeBits)   /* 0x41ccaa */
{
    DWORD lo, hi, nlo, nhi;
    volatile DWORD *e = LopIdtEntry(vec, &lo, &hi);
    unsigned long long old, nw;
    nlo = (handler & 0xffff) | (lo & 0xffff0000);
    nhi = (handler & 0xffff0000) | (hi & 0xffff);
    if (typeBits)
        nhi = (handler & 0xffff0000) | (hi & 0xfff) | typeBits;
    old = ((unsigned long long)hi << 32) | lo;
    nw = ((unsigned long long)nhi << 32) | nlo;
    LOPASSERT(__sync_bool_compare_and_swap((volatile unsigned long long *)e, old, nw));
}

static void LopCopyIdtVectors(void)                  /* 0x41cc6c */
{
    LOPIDTR idtr;
    volatile DWORD *idt;
    __asm__ volatile("sidt %0" : "=m"(idtr));
    idt = (volatile DWORD *)idtr.Base;
    idt[0x160 / 4] = idt[0x180 / 4];
    idt[0x164 / 4] = idt[0x184 / 4];
    idt[0x178 / 4] = idt[0x180 / 4];
    idt[0x17c / 4] = idt[0x184 / 4];
}

static void LopSetupApic(void)                       /* 0x41cd36 */
{
    DWORD lo, hi, i;
    volatile DWORD *page;
    DWORD *src;
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(0x1b));
    page = (volatile DWORD *)MmMapIoSpace((lo & 0xfffff000) + 0x8000, 0x400, PAGE_READWRITE | PAGE_NOCACHE);
    if (!page)
        LopFatal("CPX: Fatal error. Unable to access APIC!\n");
    src = (DWORD *)(lo & 0xfffff000);
    for (i = 0; i < 0x100; i++) page[i] = src[i];
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(0x1b));
    __asm__ volatile("wrmsr" :: "c"(0x1b), "a"((DWORD)page | 0x800), "d"(0));
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(0x1b));
    g_LopApic = page;
    LopSetIdtHandler(LOP_VEC_SPURIOUS, (DWORD)LopSpuriousIsr, 0);
    g_LopApic[0x3c] = (g_LopApic[0x3c] & 0xfffffd2f) | 0x12f;
    g_LopApic[0xd4] = (g_LopApic[0xd4] & 0xfffe5fff) | 0x700;
    g_LopApic[0xd8] = (g_LopApic[0xd8] & 0xfffe5cff) | 0x400;
    LopSetIdtHandler(LOP_VEC_PERF, (DWORD)LopInterruptThunk, 0);
    g_LopApic[0xd0] = LOP_VEC_PERF;
}

/* ------------------------------------------------------------------ */
/* Record log                                                           */
/* ------------------------------------------------------------------ */
static DWORD *LopAllocSpace(DWORD cb, LONG *pIdx)     /* 0x41d37d */
{
    LOPNODE *n;
    if (cb > LOP_BUFSIZE) return NULL;
    while ((n = LopPop(&g_Lop.Active)) != NULL) {
        int idx = LopNodeIndex(n);
        PBYTE base = g_Lop.Buf[idx];
        PBYTE cur = base + g_Lop.Fill[idx];
        PBYTE end = base + LOP_BUFSIZE;
        if (cur + cb <= end) {
            g_Lop.Fill[idx] += cb;
            *pIdx = idx;
            return (DWORD *)cur;
        }
        if (cur < end) memset(cur, 0, end - cur);
        g_Lop.Fill[idx] = 0;
        LopPush(&g_Lop.Full, &g_Lop.Nodes[idx]);
    }
    *pIdx = 0;
    return NULL;
}

static void LopWriteRecord(DWORD *rec, DWORD cb)      /* 0x41c5ce */
{
    ULONGLONG tsc = __builtin_ia32_rdtsc();
    LONG idx;
    DWORD *dst;
    rec[1] = (DWORD)tsc;
    rec[2] = (DWORD)(tsc >> 32);
    dst = LopAllocSpace(cb, &idx);
    if (!dst) { ++g_LopHdr.Dropped; return; }
    ++g_LopHdr.Records;
    memcpy(dst, rec, cb);
    LopPush(&g_Lop.Active, &g_Lop.Nodes[idx]);
}

static PDWORD LopDrain(LOPHEAD *from, LOPHEAD *to, PDWORD out)   /* 0x41c3ff */
{
    LOPHEAD tmp;
    LOPNODE *n;
    LopHeadInit((void *)&tmp);
    while ((n = LopPop(from)) != NULL)
        LopPush(&tmp, n);
    while ((n = LopPop(&tmp)) != NULL) {
        int idx = LopNodeIndex(n);
        PDWORD buf = (PDWORD)g_Lop.Buf[idx];
        if (*buf != 0) {
            memcpy(out, buf, LOP_BUFSIZE);
            out += LOP_BUFSIZE / 4;
        }
        memset(buf, 0, LOP_BUFSIZE);
        LopPush(to, n);
    }
    return out;
}

static void LopFlush(void)                           /* 0x41c637 via 0x41c4b3 */
{
    PDWORD end;
    DWORD cb;
    NTSTATUS st;
    IO_STATUS_BLOCK iosb;

    end = LopDrain(&g_Lop.Full, &g_Lop.Active, (PDWORD)g_LopOutBuf);
    if (g_Lop.State != 1)
        end = LopDrain(&g_Lop.Active, &g_Lop.Active, end);
    cb = (DWORD)((PBYTE)end - g_LopOutBuf);
    st = NtWriteFile(g_LopFile, NULL, NULL, NULL, &iosb, g_LopOutBuf, cb, NULL);
    if (!NT_SUCCESS(st) || iosb.Information != cb)
        g_LopHdr.WriteErrors++;
}

static void LopWriterWait(void)                      /* 0x41c6b9 */
{
    while (g_Lop.State != 2) {
        Sleep(LOP_FLUSH_MS);
        LopFlush();
    }
    LopFlush();
}

static DWORD WINAPI LopWriterThread(LPVOID pv)       /* 0x41c6c7 */
{
    ULONGLONG tsc, secs;
    LARGE_INTEGER off;
    IO_STATUS_BLOCK iosb;
    NTSTATUS st;

    g_LopWriterTid = (DWORD)PsGetCurrentThreadId();
    LopWriterWait();
    tsc = __builtin_ia32_rdtsc();
    secs = (tsc - g_LopStartTsc) / LOP_CPU_HZ;
    g_LopHdr.EndTime = secs + g_LopHdr.StartTime;
    g_LopHdr.Complete = 1;
    off.QuadPart = 0;
    st = NtWriteFile(g_LopFile, NULL, NULL, NULL, &iosb, &g_LopHdr, sizeof g_LopHdr, &off);
    if (!NT_SUCCESS(st) || iosb.Information != sizeof g_LopHdr)
        LopFatal("CPX: Fatal error. Error updating header file!\n");
    g_LopWriterTid = 0xffffffff;
    return 0;
}

static void LopWriteHeader(void)                     /* 0x41c53e */
{
    IO_STATUS_BLOCK iosb;
    NTSTATUS st;
    g_LopHdr.r10 = 0;
    g_LopHdr.WriteErrors = 0;
    g_LopHdr.Complete = 0;
    g_LopHdr.r1c = 0;
    g_LopHdr.ShortFlushes = 0;
    memset(&g_LopHdr.s24c, 0, 0x40);
    g_LopHdr.s258 = 0x38;
    g_LopHdr.s268 = 100;
    g_LopHdr.MinRecord = 0xffffffff;
    st = NtWriteFile(g_LopFile, NULL, NULL, NULL, &iosb, &g_LopHdr, sizeof g_LopHdr, NULL);
    if (!NT_SUCCESS(st) || iosb.Information != sizeof g_LopHdr) {
        DbgPrint("CPX: Fatal error. Error writing file header!\n");
        LopFatal("CPX: please try to free up disk space or memory\n");
    }
}

static BOOL LopOpenFile(LPCSTR name)                 /* 0x41c7d0 */
{
    NTSTATUS st = FCreateFile(&g_LopFile, GENERIC_WRITE | 0x100080, name, NULL,
        FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ, FILE_OVERWRITE_IF,
        FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE);
    if (!NT_SUCCESS(st)) { g_LopFile = INVALID_HANDLE_VALUE; return FALSE; }
    LopWriteHeader();
    g_Lop.State = 1;
    g_LopThread = CreateThread(NULL, 0, LopWriterThread, NULL, 0, NULL);
    return g_LopThread != NULL;
}

/* ------------------------------------------------------------------ */
/* Module and sample records                                            */
/* ------------------------------------------------------------------ */
static PBYTE LopFindDebugRecord(PVOID base)            /* 0x41c023 */
{
    PIMAGE_DEBUG_DIRECTORY dir;
    ULONG size, n;
    PBYTE rec = NULL;
    dir = (PIMAGE_DEBUG_DIRECTORY)RtlImageDirectoryEntryToData(base, TRUE,
            IMAGE_DIRECTORY_ENTRY_DEBUG, &size);
    if (dir) {
        n = size / sizeof(IMAGE_DEBUG_DIRECTORY);
        while (n) {
            n--;
            if (dir[n].Type == 2)
                rec = (PBYTE)base + dir[n].PointerToRawData;
        }
        if (rec && (*(DWORD *)rec == 0x3031424e || *(DWORD *)rec == 0x53445352))
            return rec;
    }
    return NULL;
}

HRESULT DmpGetDebugInfo(PVOID base, DWORD *out)   /* 0x41c087 */
{
    PLIST_ENTRY ple;
    PLDR_DATA_TABLE_ENTRY e = NULL;
    PBYTE rec;
    PBYTE xbe = (PBYTE)XeImageHeader();

    for (ple = g_dmi.LoadedModuleList->Flink;; ple = ple->Flink) {
        if (ple == g_dmi.LoadedModuleList) return E_INVALIDARG;
        e = CONTAINING_RECORD(ple, LDR_DATA_TABLE_ENTRY, InLoadOrderLinks);
        if (e->DllBase == base) break;
    }
    if ((e->Flags & LDRP_ENTRY_XE_IMAGE) && *(DWORD *)(xbe + 0x110) >= 0x181 && *(DWORD *)(xbe + 0x180))
        rec = (PBYTE)*(DWORD *)(xbe + 0x180);
    else
        rec = LopFindDebugRecord(base);
    if (!rec) return 0x80070490;
    out[0] = *(DWORD *)rec;
    if (out[0] == 0x3031424e) {
        out[1] = ((DWORD *)rec)[1]; out[2] = ((DWORD *)rec)[2]; out[3] = ((DWORD *)rec)[3];
        return XBDM_NOERR;
    }
    if (out[0] == 0x53445352) {
        int i;
        for (i = 1; i <= 5; i++) out[i] = ((DWORD *)rec)[i];
        return XBDM_NOERR;
    }
    return 0x80070490;
}

static void LopModuleRecord(const char *name, PVOID base, DWORD size, DWORD stamp)   /* 0x41c9be */
{
    DWORD rec[0x50];
    DWORD dbg[6];
    DWORD cb;
    int i;
    memset(rec, 0, sizeof rec);
    for (i = 0; i < 0x104 && name[i]; i++) ((char *)rec)[0x28 + i] = name[i];
    rec[0] = 0xcdcdcd3;
    rec[3] = (DWORD)base;
    rec[4] = (DWORD)base;
    rec[5] = size;
    rec[6] = 0x43505820;
    rec[7] = (DWORD)PsGetCurrentThreadId();
    rec[8] = stamp;
    memset(dbg, 0, sizeof dbg);
    if (DmpGetDebugInfo(base, dbg) < 0) {
        cb = 0x128;
    } else {
        rec[0] = 0xcdcdceb;
        memcpy((PBYTE)rec + 0x128, dbg, sizeof dbg);
        cb = 0x140;
    }
    LopWriteRecord(rec, cb);
}

static void LopRecordModules(void)                   /* 0x41ca6c */
{
    PDM_WALK_MODULES walk = NULL;
    DMN_MODLOAD ml;
    while (DmWalkLoadedModules(&walk, &ml) == XBDM_NOERR) {
        if (ml.BaseAddress) {
            LONG ec;
            LopModuleRecord(ml.Name, ml.BaseAddress, ml.Size, ml.TimeStamp);
            ec = CsapiImageSetAddModule(g_LopImageSet, 1, (ULONG)ml.BaseAddress, ml.Size, NULL);
            if (ec != 0)
                DbgPrint("CPX: Failed to add module %s (%p, %u, %u)\n", ml.Name,
                         ml.BaseAddress, ml.Size, ec);
        }
    }
    if (walk) DmCloseLoadedModules(walk);
}

static void LopSampleRecord(DWORD eip)               /* 0x41cbb4 */
{
    DWORD rec[8];
    ULONGLONG tsc = __builtin_ia32_rdtsc();
    memset(rec, 0, sizeof rec);
    rec[0] = 0xcdcdce3;
    rec[3] = (DWORD)tsc;
    rec[4] = (DWORD)(tsc >> 32);
    rec[5] = eip;
    rec[6] = (DWORD)PsGetCurrentThreadId();
    rec[7] = (g_LopWriterTid == rec[6]) ? 2 : 0;
    LopWriteRecord(rec, 0x20);
}

/* Stack-walk context buffer: [0]=lock, [4]=csapi ctx, [8]=count, [0xc..]=frames, [0x7dc]=record */
static PBYTE LopStackCtxGet(void)                    /* 0x41d12a / 0x41cb34 */
{
    if (!g_LopStackCtx) {
        PBYTE b = (PBYTE)DmAllocatePool(0xfe4);
        if (b) {
            PVOID mem, ctx = NULL;
            ULONG cbCtx = 0;
            memset(b, 0, 0xfe4);
            CsapiContextSize(&cbCtx, 0);
            mem = DmAllocatePool(cbCtx);
            if (mem) memset(mem, 0, cbCtx);   /* CSAPI needs zero-filled memory */
            if (!mem || CsapiContextInit(mem, &ctx, 0) != 0)
                LopFatal("CPX: Fatal error. Failed to initialize CSAPI!\n");
            *(PVOID *)(b + 4) = ctx;
            *(DWORD *)(b + 8) = 0x1f4;
            CsapiSetImageSet(ctx, g_LopImageSet);
            *(DWORD *)b = 0;
            g_LopStackCtx = b;
        }
    }
    return g_LopStackCtx;
}

static void LopWriteStack(PBYTE ctx, DWORD *frames, DWORD n)     /* 0x41c859 */
{
    DWORD *rec = (DWORD *)(ctx + 0x7dc);
    DWORD cb, i;
    __sync_fetch_and_add(&g_LopHdr.StackRecords, 1);
    memset(rec, 0, 0x70);
    rec[0] = 0xcdcdce8;
    rec[3] = n * 4 + 0x38;
    rec[5] = (DWORD)PsGetCurrentThreadId();
    for (i = 0; i < n; i++) ((DWORD *)(ctx + 0x814))[i] = frames[i];
    cb = rec[3];
    __sync_fetch_and_add(&g_LopHdr.TotalStackBytes, cb);
    if (g_LopHdr.MaxRecord < cb) g_LopHdr.MaxRecord = cb;
    if (cb < g_LopHdr.MinRecord) g_LopHdr.MinRecord = cb;
    LopWriteRecord(rec, cb);
}

/* ------------------------------------------------------------------ */
/* Interrupt handler (called from LopInterruptThunk)                    */
/* ------------------------------------------------------------------ */
void NTAPI LopSampleHandler(PBYTE tf)                /* 0x41d169 */
{
    PBYTE pcr = (PBYTE)__readfsdword(0x1c);
    DWORD iv;

    LOPASSERT(tf[0x45] & 2);
    iv = LopInterval(g_LopRng, g_LopPeriod, 0);
    LopWrmsr(0xc1, (DWORD)-(LONG)iv);

    if (g_LopRunning) {
        PBYTE prcb, idle;
        BYTE irql;
        PVOID curthread;

        LopSampleRecord(*(DWORD *)(tf + 0x3c));
        g_LopHdr.Interrupts++;
        prcb = *(PBYTE *)(pcr + 0x20);
        idle = *(PBYTE *)(prcb + 8);
        irql = pcr[0x24];
        curthread = (PVOID)__readfsdword(0x28);
        if (irql < 3 && ((PVOID)idle != curthread || *(DWORD *)(idle + 0x30) != 0)) {
            PBYTE ctx;
            g_LopHdr.Eligible++;
            ctx = LopStackCtxGet();
            if (ctx && __sync_val_compare_and_swap((LONG *)ctx, 0, 1) == 0) {
                DWORD stackBase;
                *(DWORD *)((PBYTE)g_LopApic + 0xb0) = 0;
                if (irql == 2 && *(DWORD *)(idle + 0x30) != 0 && (PVOID)idle != curthread)
                    stackBase = *(DWORD *)(idle + 0x34);
                else
                    stackBase = *(DWORD *)(pcr + 4);
                *(DWORD *)(ctx + 8) = 500;
                if (CsapiWalk(*(PVOID *)(ctx + 4), *(DWORD *)(tf + 0x3c), *(DWORD *)(tf + 0x34),
                              (DWORD)(tf + 0x48), stackBase, 0, (PULONG)(ctx + 8), 0,
                              (PULONG)(ctx + 0xc), NULL, NULL, NULL) == 0)
                    LopWriteStack(ctx, (DWORD *)(ctx + 0xc), *(DWORD *)(ctx + 8));
                else
                    g_LopHdr.WalkFailures++;
                *(DWORD *)ctx = 0;
            }
            g_LopHdr.Walked++;
        } else {
            g_LopHdr.Skipped++;
        }
    }
    *(DWORD *)((PBYTE)g_LopApic + 0xb0) = 0;
}

/* ------------------------------------------------------------------ */
/* Start / stop                                                         */
/* ------------------------------------------------------------------ */
static BOOL LopAllocBuffers(void)                    /* 0x41c389 */
{
    BOOL fNew = FALSE;
    int i;
    memset(&g_Lop, 0, sizeof g_Lop);
    g_Lop.State = 1;
    for (i = 0; i < LOP_NBUFFERS; i++) {
        if (!g_Lop.Buf[i]) {
            g_Lop.Buf[i] = (PBYTE)DmAllocatePool(LOP_BUFSIZE);
            if (!g_Lop.Buf[i]) return FALSE;
            fNew = TRUE;
        }
    }
    if (fNew) LopInitBuffers();
    if (!g_LopOutBuf) {
        g_LopOutBuf = (PBYTE)DmAllocatePool(LOP_OUTSIZE);
        if (!g_LopOutBuf) return FALSE;
    }
    return TRUE;
}

static BOOL LopInitProfiler(const char *target)      /* 0x41ce8e */
{
    MM_STATISTICS mm;
    DWORD cch;
    PBYTE ver = (PBYTE)XboxKrnlVersion;

    if (!LopAllocBuffers()) return FALSE;
    memset(&g_LopHdr, 0, 0x910);
    mm.Length = sizeof mm;
    MmQueryStatistics(&mm);
    g_LopHdr.Version = 0x105;
    g_LopHdr.r0c = 0x16d9;
    g_LopHdr.KernelBuild = *(USHORT *)(ver + 4);
    g_LopHdr.CpuHzLo = LOP_CPU_HZ;
    g_LopHdr.CpuHzHi = 0;
    g_LopHdr.RamBytes = mm.TotalPhysicalPages << 12;
    g_LopHdr.r48 = 1;
    g_LopHdr.Target[499] = 0;
    strncpy(g_LopHdr.Target, target, 499);
    g_LopHdr.s258 = 0x38;
    g_LopHdr.s268 = 100;
    g_LopHdr.Product[99] = 0;
    strncpy(g_LopHdr.Product, "Microsoft CPU Profiler for Xbox", 99);
    cch = 0x104;
    DmGetXboxName(g_LopHdr.BoxName, &cch);
    g_LopHdr.Hz2Lo = LOP_CPU_HZ;
    g_LopHdr.KernelMajor = *(USHORT *)ver;
    g_LopHdr.KernelMinor = *(USHORT *)(ver + 2);
    g_LopHdr.r804 = 2;
    memcpy(g_LopRng, g_LopRngInit, sizeof g_LopRng);

    /* 0x41cacf: image set */
    {
        ULONG cbSet = 0;
        PVOID mem;
        CsapiImageSetSize(&cbSet, 0);
        mem = DmAllocatePool(cbSet);
        if (mem) memset(mem, 0, cbSet);
        if (!mem || CsapiImageSetInit(mem, &g_LopImageSet, 0) != 0)
            LopFatal("CPX: Fatal error. Failed to initialize CSAPI images!\n");
    }
    LopCopyIdtVectors();
    LopSetupApic();
    return TRUE;
}

static ULONGLONG LopUnixTime(void)                   /* 0x41c35a */
{
    LARGE_INTEGER t;
    KeQuerySystemTime(&t);
    return (ULONGLONG)(t.QuadPart + 0xfe624e212ac18000LL) / 10000000;
}

static BOOL LopBegin(LPCSTR file, DWORD event, DWORD counter)    /* 0x41cfc1 */
{
    DWORD rec1[6];
    DWORD rec2[0x106];
    char tmp[0x40];
    POBJECT_STRING img = XeImageFileName;

    if (g_LopRunning) {
        DbgPrint("CPX: already start\n");
        return FALSE;
    }
    if (!LopOpenFile(file)) {
        DbgPrint("CPX: initialization failed\n");
        return FALSE;
    }
    memset(rec1, 0, sizeof rec1);
    rec1[0] = 0xcdcdcd1;
    rec1[3] = 1;
    LopWriteRecord(rec1, 0x18);
    memset(rec2, 0, sizeof rec2);
    LopWriteRecord(rec2, 0x418);
    LopRecordModules();
    FObNameToFileName(img, g_LopHdr.ImagePath, 500);       /* 0x41898c */
    sprintf(tmp, " EventID=0x%X Counter=%u", event, counter);
    strcat(g_LopHdr.ImagePath, tmp);
    g_LopHdr.StartTime = LopUnixTime();
    g_LopStartTsc = __builtin_ia32_rdtsc();
    LopArm(event, counter);
    g_LopRunning = 1;
    return TRUE;
}

static void LopEnd(void)                             /* 0x41d0db / 0x41c77e */
{
    g_LopRunning = 0;
    LopArm(0, 0);
    g_Lop.State = 2;
    if (WaitForSingleObject(g_LopThread, INFINITE) != 0)
        DbgPrint("CPX: WaitForSingleObject failed\n");
    if (!NT_SUCCESS(NtClose(g_LopFile)))
        DbgPrint("CPX: CloseHandle failed\n");
    g_LopHdr.Complete = 0;
    LopInitBuffers();
}

static void LopMakeDirs(LPCSTR name)                 /* 0x41adaa */
{
    char tmp[0x140];
    size_t i, len = strlen(name);
    for (i = 1; i < len && i < sizeof tmp - 1; i++) {
        if (name[i] == '\\') {
            HANDLE h;
            memcpy(tmp, name, i);
            tmp[i] = 0;
            if (NT_SUCCESS(FCreateFile(&h, 0x100001, tmp, NULL, FILE_ATTRIBUTE_NORMAL,
                    FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_OPEN_IF,
                    FILE_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT | 0x4000)))
                NtClose(h);
        }
    }
}

/* Export 86 */
HRESULT DmLopStart(DWORD dwEvent, DWORD dwCounter, LPCSTR szFile, BOOL fMode)   /* 0x41c12a */
{
    LONG old;
    if (!g_fTitleImageLoaded)
        return 0x82DB0106;
    old = __sync_val_compare_and_swap(&g_LopSession, 0, 1);
    if (old == 1)
        return 0x82DB0019;
    old = __sync_val_compare_and_swap(&g_LopInit, 0, 1);
    if (old == 0 && !LopInitProfiler("Xbox")) {
        g_LopSession = 0;
        g_LopInit = 0;
        return E_OUTOFMEMORY;
    }
    LopMakeDirs(szFile);
    if (!LopBegin(szFile, dwEvent, dwCounter)) {
        DWORD err;
        g_LopSession = 0;
        err = GetLastError();
        return ((LONG)err > 0) ? ((err & 0xffff) | 0x80070000) : err;
    }
    g_LopMode = (fMode != 0);
    return XBDM_NOERR;
}

/* Export 87 */
HRESULT DmLopStop(BOOL fMode)                        /* 0x41bfe4 */
{
    if (g_LopSession == 0)
        return 0x82DB0018;
    if ((fMode != 0) != g_LopMode)
        return 0x80070005;
    LopEnd();
    g_LopSession = 0;
    return XBDM_NOERR;
}

/* "lop" command: cmd=start event=<n> counter=<n> | stop | info */
HRESULT HrLop(LPCSTR sz, LPSTR szResp, DWORD cchResp, PDM_CMDCONT pdmcc)   /* 0x41c231 */
{
    char szCmd[32];
    DWORD dwEvent, dwCounter;
    HRESULT hr;

    if (!FGetSzParam(sz, "cmd", szCmd, sizeof szCmd)) {
        hr = E_INVALIDARG;
    } else if (!_stricmp(szCmd, "start")) {
        if (!FGetDwParam(sz, "event", &dwEvent) || !FGetDwParam(sz, "counter", &dwCounter))
            hr = E_INVALIDARG;
        else
            hr = DmLopStart(dwEvent, dwCounter, "e:\\ProfileData\\Xbox.lop", TRUE);
    } else if (!_stricmp(szCmd, "stop")) {
        hr = DmLopStop(TRUE);
    } else if (!_stricmp(szCmd, "info")) {
        if (g_LopSession != 0) {
            ULONGLONG tsc = __builtin_ia32_rdtsc();
            DWORD secs = (DWORD)((tsc - g_LopStartTsc) / LOP_CPU_HZ);
            _snprintf(szResp, cchResp, "0x%x 0x%x 0x%x", secs, g_LopHdr.Interrupts, g_LopHdr.Walked);
            szResp[cchResp - 1] = 0;
            return XBDM_NOERR;
        }
        hr = 0x82DB0018;
    } else {
        hr = E_INVALIDARG;
    }
    if (hr >= 0)
        return XBDM_NOERR;
    _snprintf(szResp, cchResp, "HRESULT 0x%x", hr);
    szResp[cchResp - 1] = 0;
    return hr;
}
