/*
 * crashdmp.c - hardware crash dump (xbdm.dll 5849.4: 0x414702, 0x414a4d,
 * 0x414b2f, 0x414b6d, 0x414b87, 0x414c1f, 0x414c8d, 0x414e56, 0x41466a,
 * 0x4146c0).
 *
 * At startup InitCrashDump() moves a dump left in the dump partitions by the
 * previous session into e:\crashdump.xdmp and reserves a work buffer.  When
 * the debugger decides the machine is lost, DmpCrashDumpNow() freezes the
 * system, captures the CPU state, builds a private page directory and writes
 * all of RAM straight to the disk with PIO, then resets the console.
 */
#include "dmp.h"
#include <ntdddisk.h>
#undef DeleteFile
#include <stdio.h>
#include <string.h>

extern PVOID DmpGetHwbpTable(void);
extern ULONG *KiBugCheckData;           /* kernel data export: the import slot holds its address */

PVOID g_pvCrashDump;                    /* 0x458404 */

#define CD_TAG              0x64436d44          /* 'DmCd' */
#define CD_HDR_MAGIC        0x97315286
#define CD_HDR_TRAILER      0xaa550000
#define CD_ENTRY_MAGIC      0xf8e2e4ed
#define CD_ENTRIES          0x29

/* layout of the work buffer */
#define CD_OFF_HDR          0x200       /* copy of the partition header sector */
#define CD_OFF_TRAILER      0x3f8
#define CD_OFF_CTRL         0x400       /* control block written to the disk */
#define CD_OFF_PAGES        0x418       /* physical page count */
#define CD_OFF_PART3        0x600
#define CD_OFF_PART4        0x608
#define CD_OFF_PD           0x2000      /* private page directory */
#define CD_OFF_BITMAP       0x3000      /* pages already written */

static inline void CdOutB(unsigned short port, unsigned char v)
{ __asm__ volatile("outb %0,%1" : : "a"(v), "Nd"(port)); }
static inline void CdOutW(unsigned short port, unsigned short v)
{ __asm__ volatile("outw %0,%1" : : "a"(v), "Nd"(port)); }
static inline unsigned char CdInB(unsigned short port)
{ unsigned char v; __asm__ volatile("inb %1,%0" : "=a"(v) : "Nd"(port)); return v; }
static inline unsigned short CdInW(unsigned short port)
{ unsigned short v; __asm__ volatile("inw %1,%0" : "=a"(v) : "Nd"(port)); return v; }

/* 0x414b2f: write one byte to an SMC register over the SMBus controller */
static void CdSmcWrite(unsigned char reg, unsigned char val)
{
    unsigned short st;

    CdOutB(0xc004, 0x20);
    CdOutB(0xc008, reg);
    CdOutW(0xc006, val);
    st = CdInW(0xc000);
    CdOutW(0xc000, st);
    CdOutB(0xc002, 0x0a);
    do {
        st = CdInW(0xc000);
    } while (st & 8);
}

/* 0x414b87: one 512-byte PIO transfer (LBA28, drive 0) */
static void CdAtaSector(ULONG lba, PVOID buf, int fWrite)
{
    unsigned char st;

    CdOutB(0x1f6, 0xa0);
    do {
        st = CdInB(0x1f7);
    } while ((st & 0x80) || !(st & 0x40));
    CdOutB(0x1f6, ((lba >> 24) & 0xf) | 0xe0);
    CdOutB(0x1f3, (unsigned char)lba);
    CdOutB(0x1f4, (unsigned char)(lba >> 8));
    CdOutB(0x1f5, (unsigned char)(lba >> 16));
    CdOutB(0x1f2, 1);
    CdOutB(0x1f7, fWrite ? 0x30 : 0x20);
    do {
        st = CdInB(0x1f7);
    } while (st & 0x80);
    for (;;) {
        if (st & 8) {
            if (fWrite)
                WRITE_PORT_BUFFER_ULONG((PULONG)0x1f0, (PULONG)buf, 0x80);
            else
                READ_PORT_BUFFER_ULONG((PULONG)0x1f0, (PULONG)buf, 0x80);
            return;
        }
        if (st & 1)
            return;
        st = CdInB(0x1f7);
    }
}

/* 0x414c1f: write one 4K page (8 sectors) unless already written */
static void CdWritePage(ULONG lbaBase, ULONG iPage, PBYTE pbPage)
{
    PBYTE pbMap = (PBYTE)g_pvCrashDump + CD_OFF_BITMAP;
    ULONG lba, i;

    if (iPage < 0x8000 && !(pbMap[iPage >> 3] & (1 << (iPage & 7)))) {
        lba = lbaBase + 0xc + iPage * 8;
        for (i = 0; i < 8; i++) {
            CdAtaSector(lba, pbPage, 1);
            pbPage += 0x200;
            lba++;
        }
        pbMap[iPage >> 3] |= (1 << (iPage & 7));
    }
}

/* 0x414c8d: runs on the private page directory and stack; never returns */
static void __attribute__((noreturn)) CdWriteAndReset(void)
{
    PBYTE dump = (PBYTE)g_pvCrashDump;
    ULONG *hdr = (ULONG *)(dump + CD_OFF_HDR);
    ULONG *ent, *first = NULL, *p;
    ULONG fPart, lba, i;
    unsigned char st;

    CdAtaSector(4, hdr, 0);
    if (hdr[0] == CD_HDR_MAGIC && *(ULONG *)(dump + CD_OFF_TRAILER) == CD_HDR_TRAILER &&
        hdr[1] == 2) {
        fPart = (hdr[4] == 0 || hdr[3] != 0) ? 0 : 1;
        ent = NULL;
        p = &hdr[2];
        for (i = 0; i < CD_ENTRIES; i++, p += 3) {
            if (p[2] == 0) {
                if (first == NULL)
                    first = p;
            } else if (p[1] == fPart) {
                ent = p;
                break;
            }
        }
        if (ent == NULL) {
            ent = first;
            if (ent == NULL) {
                ent = &hdr[2];
                if (hdr[4] != 0)
                    ent = &hdr[5];
            }
        }
    } else {
        memset(hdr, 0, 0x7f * 4);
        hdr[0] = CD_HDR_MAGIC;
        *(ULONG *)(dump + CD_OFF_TRAILER) = CD_HDR_TRAILER;
        hdr[1] = 2;
        ent = &hdr[2];
        fPart = (*(ULONG *)(*(ULONG *)(dump + CD_OFF_PART3) + 0xc) != 0) ? 1 : 0;
    }
    ent[0] = CD_ENTRY_MAGIC;
    ent[2] = 1;
    ent[1] = fPart;

    lba = *(ULONG *)(dump + CD_OFF_PART3 + 4 + fPart * 8);
    for (i = 0; i < *(ULONG *)(dump + CD_OFF_PAGES); i++)
        CdWritePage(lba, i, (PBYTE)(0xa0000000UL + i * 0x1000));

    *(ULONG *)(dump + CD_OFF_CTRL) = CD_ENTRY_MAGIC;
    *(ULONG *)(dump + CD_OFF_CTRL + 4) = 2;
    *(ULONG *)(dump + CD_OFF_PAGES) = 0x8000;
    *(ULONG *)(dump + CD_OFF_CTRL + 8) = 1;
    CdAtaSector(lba, dump + CD_OFF_CTRL, 1);
    CdAtaSector(lba + 1, dump, 1);
    for (i = 0; i < 8; i++)
        CdAtaSector(lba + 4 + i, dump + CD_OFF_BITMAP + i * 0x200, 1);
    CdAtaSector(4, dump + CD_OFF_HDR, 1);

    CdOutB(0x1f6, 0xa0);
    do {
        st = CdInB(0x1f7);
    } while ((st & 0x80) || !(st & 0x40));
    CdSmcWrite(7, 0);
    CdOutB(0xcf9, 0x0e);
    for (;;)
        __asm__ volatile("hlt");
}

/* 0x414e56: freeze, snapshot the CPU, switch to a private address space */
VOID DmpCrashDumpNow(DWORD dwReason, DWORD dwParam1, DWORD dwParam2)
{
    PBYTE dump = (PBYTE)g_pvCrashDump;
    volatile ULONG *pte;
    ULONG cr3, cr3Dump, esp, ebp, dr[6], i, phys;
    struct { USHORT Limit; ULONG Base; } __attribute__((packed)) gdt;
    PULONG pdSrc, pdDst, pdeSelf, pdeMem;

    if (dump == NULL)
        return;
    __asm__ volatile("cli");
    g_dmi.Flags |= 0x40;

    CdSmcWrite(8, 0xfa);
    CdSmcWrite(7, 1);

    /* make the work buffer's pages writable and uncached */
    pte = (volatile ULONG *)(((((ULONG)dump) >> 10) & 0x3ffffc) + 0xc0000000UL);
    for (i = 0; i < 4; i++)
        pte[i] = (pte[i] & 0xfffffde7UL) | 0x63;

    __asm__ volatile("mov %%cr3,%0\n\tmov %0,%%cr3" : "=r"(cr3) : : "memory");
    __asm__ volatile("sgdt %0" : "=m"(gdt));
    __asm__ volatile("mov %%esp,%0" : "=r"(esp));
    __asm__ volatile("mov %%ebp,%0" : "=r"(ebp));
    __asm__ volatile("mov %%db0,%0" : "=r"(dr[0]));
    __asm__ volatile("mov %%db1,%0" : "=r"(dr[1]));
    __asm__ volatile("mov %%db2,%0" : "=r"(dr[2]));
    __asm__ volatile("mov %%db3,%0" : "=r"(dr[3]));
    __asm__ volatile("mov %%db6,%0" : "=r"(dr[4]));
    __asm__ volatile("mov %%db7,%0" : "=r"(dr[5]));

    *(ULONG *)(dump + 0x428) = cr3;
    *(ULONG *)(dump + 0x434) = ebp;
    *(ULONG *)(dump + 0x430) = esp;
    *(ULONG *)(dump + 0x424) = gdt.Base;
    *(ULONG *)(dump + 0x40c) = dwReason;
    *(ULONG *)(dump + 0x438) = dwParam2;
    *(ULONG *)(dump + 0x43c) = dwParam1;
    memcpy(dump + 0x440, (const void *)KiBugCheckData, 5 * sizeof(ULONG));
    for (i = 0; i < 6; i++)
        *(ULONG *)(dump + 0x454 + i * 4) = dr[i];
    *(PVOID *)(dump + 0x46c) = DmpGetHwbpTable();

    /* private page directory: copy of the live one, self-mapped, plus the
     * first physical memory mapped at 0xa0000000 with 4MB pages */
    pdDst = (PULONG)(dump + CD_OFF_PD);
    pdSrc = (PULONG)0xc0300000UL;
    memcpy(pdDst, pdSrc, 0x1000);
    phys = *(volatile ULONG *)(((((ULONG)pdDst) >> 10) & 0x3ffffc) + 0xc0000000UL) & 0xfffff000UL;
    pdeSelf = &pdDst[0x300];
    *pdeSelf = phys | 0x63;
    pdeMem = (PULONG)(dump + 0x2a00);
    for (i = 0; i < *(ULONG *)(dump + CD_OFF_PAGES); i += 0x400)
        *pdeMem++ = ((i << 12) | 0xe3);
    cr3Dump = phys;

    /* switch address space and stack, then run the writer */
    {
        PULONG sp = (PULONG)(dump + CD_OFF_PD);

        sp[-1] = (ULONG)DmpCrashDumpNow;        /* fake return address */
        sp[-2] = ebp;
        __asm__ volatile(
            "mov %0,%%cr3\n\t"
            "mov %1,%%esp\n\t"
            "call *%2"
            : : "r"(cr3Dump), "r"(sp - 2), "r"(CdWriteAndReset)
            : "memory");
    }
    for (;;)
        ;
}

/* ---- startup: consume the previous crash dump (0x41466a, 0x414702) ----- */
static char g_szPartition[] = "\\Device\\Harddisk0\\Partition0";

/* 0x41466a: look up a partition device; out[0] = device, out[1] = start */
static void CdOpenPartition(int iPart, PULONG out)
{
    OBJECT_STRING os;
    PARTITION_INFORMATION pi;
    NTSTATUS st;

    out[1] = 0;
    g_szPartition[0x1b] = (char)('0' + iPart);
    os.Buffer = g_szPartition;
    os.Length = 0x1c;
    os.MaximumLength = 0x1d;
    st = ObReferenceObjectByName(&os, 0x40, NULL, NULL, (PVOID *)out);
    if (!NT_SUCCESS(st)) {
        out[0] = 0;
    } else {
        /*
         * Ask the disk driver for the start instead of reading it out of the
         * device extension (+0x14 in the 5849 monitor).  Kernels with large
         * disk support (Cerbios) lay the extension out differently: there
         * +0x14 is the high half of a 64-bit partition length, so it reads 0
         * and the dump would overwrite the partition table in sector 0.
         */
        st = IoSynchronousDeviceIoControlRequest(IOCTL_DISK_GET_PARTITION_INFO,
            (PDEVICE_OBJECT)out[0], NULL, 0, &pi, sizeof pi, NULL, FALSE);
        if (NT_SUCCESS(st))
            out[1] = (ULONG)(pi.StartingOffset.QuadPart >> 9);
        ObfDereferenceObject((PVOID)out[0]);
    }
}

/* 0x4146c0: start an asynchronous write through the file's device */
static NTSTATUS CdWriteFileAsync(PFILE_OBJECT fo, PVOID buf, ULONG cb, PLARGE_INTEGER off,
    PKEVENT pev, PIO_STATUS_BLOCK piosb)
{
    PIRP irp = IoBuildSynchronousFsdRequest(IRP_MJ_WRITE, fo->DeviceObject, buf, cb, off, pev, piosb);

    if (irp == NULL)
        return 0xc000009a;
    *(PVOID *)(*(PBYTE *)((PBYTE)irp + 0x5c) - 0xc) = fo;
    return IofCallDriver(fo->DeviceObject, irp);
}

static void CdConsumePreviousDump(void)
{
    ULONG hdr[0x80], part[2];
    LARGE_INTEGER off;
    ULONG *ent, i;
    int iPart;
    PBYTE buf[2], tmp;
    KEVENT ev[2];
    IO_STATUS_BLOCK iosb[2];
    HANDLE h = NULL;
    PFILE_OBJECT fo = NULL;
    LARGE_INTEGER cbAlloc;
    ULONG fShouldDelete = 1;
    NTSTATUS st;
    ULONG totalPages, done, cb, idx;
    LARGE_INTEGER woff;
    OBJECT_STRING osName;
    OBJECT_ATTRIBUTES oa;

    CdOpenPartition(0, part);
    if (part[0] == 0)
        return;
    off.QuadPart = 0x800;
    st = IoSynchronousFsdRequest(IRP_MJ_READ, (PDEVICE_OBJECT)part[0], hdr, 0x200, &off);
    if (!NT_SUCCESS(st))
        return;
    if (hdr[0] != CD_HDR_MAGIC || hdr[0x7e] != CD_HDR_TRAILER || hdr[1] != 2)
        return;
    ent = &hdr[2];
    for (i = 0; ent[2] == 0 || ent[0] != CD_ENTRY_MAGIC; ) {
        i++;
        ent += 3;
        if (i > 0x28)
            return;
    }
    iPart = (int)ent[1] + 3;
    ent[2] = 0;
    if (iPart < 0 || iPart > 9)
        return;
    off.QuadPart = 0x800;
    IoSynchronousFsdRequest(IRP_MJ_WRITE, (PDEVICE_OBJECT)part[0], hdr, 0x200, &off);

    tmp = (PBYTE)DmAllocatePool(0x10000);
    if (tmp == NULL)
        return;
    buf[0] = tmp;
    buf[1] = tmp + 0x8000;
    KeInitializeEvent(&ev[0], SynchronizationEvent, TRUE);
    KeInitializeEvent(&ev[1], SynchronizationEvent, TRUE);
    iosb[0].Status = 0;
    iosb[1].Status = 0;

    CdOpenPartition(iPart, part);
    if (part[0] == 0) {
        DmFreePool(tmp);
        return;
    }
    HalWriteSMBusValue(0x20, 8, FALSE, 0x4c);
    HalWriteSMBusValue(0x20, 7, FALSE, 1);

    cbAlloc.QuadPart = 0x8002000;
    st = FCreateFile(&h, 0x40010000, "e:\\crashdump.xdmp", &cbAlloc, 0, 0, 5, 0);
    if (NT_SUCCESS(st)) {
        st = ObReferenceObjectByHandle(h, NULL, (PVOID *)&fo);
        if (!NT_SUCCESS(st)) {
            NtClose(h);
            h = NULL;
            fo = NULL;
        } else {
            DbgPrint("Reading crash dump from partition%d\n", iPart);
            off.QuadPart = 0;
            st = IoSynchronousFsdRequest(IRP_MJ_READ, (PDEVICE_OBJECT)part[0], buf[0], 0x800, &off);
            if (NT_SUCCESS(st)) {
                ev[0].Header.SignalState = 0;
                woff.QuadPart = 0;
                st = CdWriteFileAsync(fo, buf[0], 0x800, &woff, &ev[0], &iosb[0]);
                if (st < 0) {
                    KeSetEvent(&ev[0], 0, FALSE);
                } else {
                    iosb[1].Status = 0;
                    idx = 1;
                    totalPages = 0x8000;
                    if (((PULONG)buf[0])[2] & 1)
                        totalPages = 0x8001;
                    done = 0;
                    off.QuadPart = 0;
                    while (done < totalPages) {
                        KeWaitForSingleObject(&ev[idx], Executive, KernelMode, FALSE, NULL);
                        if (iosb[idx].Status < 0)
                            goto abort;
                        cb = (totalPages - done) < 9 ? (totalPages - done) * 0x1000 : 0x8000;
                        woff.QuadPart = off.QuadPart + 0x800;
                        st = IoSynchronousFsdRequest(IRP_MJ_READ, (PDEVICE_OBJECT)part[0], buf[idx], cb, &woff);
                        if (st < 0)
                            goto abort;
                        woff.QuadPart = off.QuadPart + 0x1000;
                        st = CdWriteFileAsync(fo, buf[idx], cb, &woff, &ev[idx], &iosb[idx]);
                        if (st < 0)
                            goto abort;
                        done += 8;
                        off.QuadPart += 0x8000;
                        idx ^= 1;
                    }
                    fShouldDelete = 0;
                    goto wait;
abort:
                    KeSetEvent(&ev[idx], 0, FALSE);
                }
            }
        }
    }
wait:
    KeWaitForSingleObject(&ev[0], Executive, KernelMode, FALSE, NULL);
    KeWaitForSingleObject(&ev[1], Executive, KernelMode, FALSE, NULL);
    if (iosb[0].Status < 0 || iosb[1].Status < 0)
        fShouldDelete = 1;
    DbgPrint("ShouldDelete = %d\n", fShouldDelete);
    if (fo != NULL) {
        ObfDereferenceObject(fo);
        NtClose(h);
    }
    HalWriteSMBusValue(0x20, 7, FALSE, 0);
    DmFreePool(tmp);
    (void)osName; (void)oa;
}

/* 0x414a4d: called once from DmInit */
void InitCrashDump(void)
{
    MM_STATISTICS mms;
    volatile ULONG *pte;
    PBYTE dump;
    KIRQL irql;
    ULONG i;

    CdConsumePreviousDump();
    dump = (PBYTE)DmAllocatePoolWithTag(0x5000, CD_TAG);
    g_pvCrashDump = dump;
    if (dump == NULL)
        return;
    memset(dump, 0, 0x4000);
    memset(&mms, 0, sizeof mms);
    mms.Length = sizeof mms;
    MmQueryStatistics(&mms);
    *(ULONG *)(dump + CD_OFF_PAGES) = mms.TotalPhysicalPages;
    *(PVOID *)(dump + 0x41c) = pprocSystem;
    *(PVOID *)(dump + 0x420) = g_dmi.LoadedModuleList;
    CdOpenPartition(3, (PULONG)(dump + CD_OFF_PART3));
    CdOpenPartition(4, (PULONG)(dump + CD_OFF_PART4));
    /* Never dump to sector 0: without a known start for both dump partitions
     * leave crash dumps off (DmpCrashDumpNow returns when there is no buffer). */
    if (*(PULONG)(dump + CD_OFF_PART3 + 4) == 0 || *(PULONG)(dump + CD_OFF_PART4 + 4) == 0) {
        DbgPrint("xbdm: no start sector for a dump partition, crash dumps are off\n");
        g_pvCrashDump = NULL;
        DmFreePool(dump);
        return;
    }
    irql = KeRaiseIrqlToDpcLevel();
    pte = (volatile ULONG *)(((((ULONG)dump) >> 10) & 0x3ffffc) + 0xc0000000UL);
    for (i = 0; i < 4; i++)
        pte[i] = (pte[i] & 0xfffffde5UL) | 0x61;
    KfLowerIrql(irql);
}
