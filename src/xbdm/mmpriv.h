/*
 * Memory manager definitions the debug monitor reads, cut down from
 * Microsoft's private mi.h.  Copyright (c) 1989-2002 Microsoft Corporation.
 */
#ifndef _MMPRIV_
#define _MMPRIV_

#include <ntos.h>
#include <pci.h>
#include <av.h>
#include <xlaunch.h>
#include <zwapi.h>

/* host bridge register: last accessible byte of memory */
#define CR_CPU_MEMTOP_LIMIT         0x87

typedef struct _MMPTE {
    union {
        ULONG Long;
        HARDWARE_PTE Hard;
        struct {
            ULONG Valid : 1;
            ULONG OneEntry : 1;
            ULONG NextEntry : 30;
        } List;
    };
} MMPTE, *PMMPTE;

typedef enum _MMPFN_BUSY_TYPE {
    MmUnknownUsage,
    MmStackUsage,
    MmVirtualPageTableUsage,
    MmSystemPageTableUsage,
    MmPoolUsage,
    MmVirtualMemoryUsage,
    MmSystemMemoryUsage,
    MmImageUsage,
    MmFsCacheUsage,
    MmContiguousUsage,
    MmDebuggerUsage,
    MmMaximumUsage
} MMPFN_BUSY_TYPE;

typedef struct _MMPFNFREE {
    USHORT PackedPfnFlink;              // low bit must be clear
    USHORT PackedPfnBlink;              // low bit must be clear
} MMPFNFREE, *PMMPFNFREE;

typedef struct _MMPFN {
    union {
        ULONG Long;
        MMPTE Pte;
        MMPFNFREE Free;
        struct {
            ULONG LockCount : 16;       // low bit must be clear
            ULONG Busy : 1;
            ULONG Reserved : 1;
            ULONG PteIndex : 10;
            ULONG BusyType : 4;
        } Busy;
        struct {
            ULONG LockCount : 16;       // low bit must be clear
            ULONG Busy : 1;
            ULONG ElementIndex : 11;
            ULONG BusyType : 4;
        } FsCache;
        struct {
            ULONG LockCount : 16;       // low bit must be clear
            ULONG Busy : 1;
            ULONG NumberOfUsedPtes : 11;
            ULONG BusyType : 4;
        } Directory;
    };
} MMPFN, *PMMPFN;

#define MiGetPdeAddress(va) ((PMMPTE)(((((ULONG)(va)) >> 22) << 2) + PDE_BASE))
#define MiGetPteAddress(va) ((PMMPTE)(((((ULONG)(va)) >> 12) << 2) + PTE_BASE))

/* Exported by the kernel; only the two counters are used here. */
typedef struct _MMGLOBALDATA {
    PVOID RetailPfnRegion;
    PVOID SystemPteRange;
    PULONG AvailablePages;
    PFN_COUNT *AllocatedPagesByUsage;
    PVOID AddressSpaceLock;
    PVOID VadRoot;
    PVOID VadHint;
    PVOID VadFreeHint;
} MMGLOBALDATA, *PMMGLOBALDATA;

#endif
