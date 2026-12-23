/*++

Copyright (c) Microsoft Corporation.  All rights reserved.

Module Name:

    sysfileupd.c

Abstract:

    This module implements routines to update system files on XDK.

--*/

#include "dmp.h"
#undef DeleteFile

NTSTATUS
ReplaceFile(
    IN OBJECT_STRING* NewFileName,
    IN HANDLE ExistingHandle,
    IN PLARGE_INTEGER FileTime
    )
{
    NTSTATUS Status;
    OBJECT_ATTRIBUTES ObjA;
    HANDLE Handle;
    IO_STATUS_BLOCK IoStatusBlock;
    FILE_BASIC_INFORMATION BasicInfo;
    FILE_RENAME_INFORMATION RenameInfo;

    // Clear read-only file attribute as needed
    InitializeObjectAttributes(&ObjA, NewFileName, OBJ_CASE_INSENSITIVE, 0, 0);

    Status = NtOpenFile(&Handle, (ACCESS_MASK)FILE_WRITE_ATTRIBUTES | SYNCHRONIZE,
                &ObjA, &IoStatusBlock, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                FILE_SYNCHRONOUS_IO_NONALERT | FILE_OPEN_FOR_BACKUP_INTENT);

    if (NT_SUCCESS(Status)) {
        RtlZeroMemory(&BasicInfo,sizeof(BasicInfo));
        BasicInfo.FileAttributes = FILE_ATTRIBUTE_NORMAL;
        NtSetInformationFile(Handle, &IoStatusBlock, &BasicInfo, sizeof(BasicInfo),
            FileBasicInformation);
        NtClose(Handle);
    }

    // Rename the file
    RenameInfo.ReplaceIfExists = TRUE;
    RenameInfo.RootDirectory = 0;
    RenameInfo.FileName.Length = NewFileName->Length;
    RenameInfo.FileName.MaximumLength = NewFileName->MaximumLength;
    RenameInfo.FileName.Buffer = NewFileName->Buffer;

    Status = NtSetInformationFile(ExistingHandle, &IoStatusBlock, &RenameInfo,
        sizeof(RenameInfo), FileRenameInformation);

    // Stamp the requested file times (and clear attributes) on the renamed file
    BasicInfo.CreationTime = *FileTime;
    BasicInfo.LastAccessTime = *FileTime;
    BasicInfo.LastWriteTime = *FileTime;
    BasicInfo.ChangeTime = *FileTime;
    BasicInfo.FileAttributes = FILE_ATTRIBUTE_NORMAL;
    NtSetInformationFile(ExistingHandle, &IoStatusBlock, &BasicInfo,
        sizeof(BasicInfo), FileBasicInformation);

    return Status;
}

HRESULT HrReceiveSystemFile(PDM_CMDCONT pdmcc, LPSTR szResponse, DWORD cchResponse)
{
    CCS *pccs = (CCS *)pdmcc->CustomData;
    FILE_DISPOSITION_INFORMATION fdi;
    IO_STATUS_BLOCK IoStatusBlock;
    NTSTATUS Status;

    if (pdmcc->DataSize) {
        pccs->sysupd.BytesReceived += pdmcc->DataSize;
        ASSERT(pccs->sysupd.BytesReceived <= DISK_BUF_SIZE);
        pdmcc->BytesRemaining -= pdmcc->DataSize;
    } else if (pdmcc->BytesRemaining) {
        DmFreePool(pccs->sysupd.FileBuffer);
        fdi.DeleteFile = TRUE;
        NtSetInformationFile(pccs->sysupd.FileHandle, &IoStatusBlock, &fdi,
            sizeof(fdi), FileDispositionInformation);
        _snprintf(szResponse, cchResponse, "Unexpected data size");
        szResponse[cchResponse - 1] = 0;
        return E_UNEXPECTED;
    }

    // See if we're ready for a disk write
    if (!pdmcc->BytesRemaining || pccs->sysupd.BytesReceived == DISK_BUF_SIZE) {

        pccs->sysupd.Crc = Crc32(pccs->sysupd.Crc, pccs->sysupd.FileBuffer,
            pccs->sysupd.BytesReceived);

        Status = NtWriteFile(pccs->sysupd.FileHandle, NULL, NULL,
            NULL, &IoStatusBlock, pccs->sysupd.FileBuffer,
            pccs->sysupd.BytesReceived, NULL);

        if (!NT_SUCCESS(Status)) {
cleanup:
            fdi.DeleteFile = TRUE;
            NtSetInformationFile(pccs->sysupd.FileHandle, &IoStatusBlock,
                &fdi, sizeof(fdi), FileDispositionInformation);
            NtClose(pccs->sysupd.FileHandle);
            pccs->sysupd.FileHandle = NULL;
            _snprintf(szResponse, cchResponse, "File write error");
            szResponse[cchResponse - 1] = 0;
            return HrFromStatus(Status, XBDM_CANNOTCREATE);
        } else if (!pdmcc->BytesRemaining) {
            if (pccs->sysupd.Crc != pccs->sysupd.ExpectedCrc) {
                _snprintf(szResponse, cchResponse, "Invalid CRC");
                szResponse[cchResponse - 1] = 0;
                goto cleanup;
            }
            Status = ReplaceFile(&pccs->sysupd.FileName, pccs->sysupd.FileHandle, &pccs->sysupd.FileTime);
            if (!NT_SUCCESS(Status)) {
                _snprintf(szResponse, cchResponse, "Replace file failed (0x%X)", Status);
                szResponse[cchResponse - 1] = 0;
                goto cleanup;
            }
            NtClose(pccs->sysupd.FileHandle);
        }

        pccs->sysupd.BytesReceived = 0;

        if (!pdmcc->BytesRemaining) {
            DmFreePool(pccs->sysupd.FileBuffer);
            pccs->sysupd.FileBuffer = NULL;
        }
    }

    // Make sure the buffer pointer is set up
    pdmcc->Buffer = pccs->sysupd.FileBuffer + pccs->sysupd.BytesReceived;
    pdmcc->BufferSize = DISK_BUF_SIZE - pccs->sysupd.BytesReceived;
    return XBDM_NOERR;
}

VOID
CreateDirectoryFromPath(
    IN CONST OBJECT_STRING* Path
    )
{
    NTSTATUS Status;
    OBJECT_ATTRIBUTES ObjA;
    HANDLE Handle;
    OBJECT_STRING FileName;
    IO_STATUS_BLOCK IoStatusBlock;
    WORD Length;

    FileName.Buffer = Path->Buffer;
    Length = FileName.Length = Path->Length;
    FileName.MaximumLength = Path->MaximumLength;
    InitializeObjectAttributes(&ObjA, &FileName, OBJ_CASE_INSENSITIVE, 0, 0);

    // REVIEW: there should be a better way to do this
    for (FileName.Length=1; FileName.Length<Length; FileName.Length++) {
        if (FileName.Buffer[FileName.Length] != '\\') {
            continue;
        }

        Status = NtCreateFile(&Handle, FILE_LIST_DIRECTORY | SYNCHRONIZE,
            &ObjA, &IoStatusBlock, NULL, FILE_ATTRIBUTE_NORMAL,
            FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_CREATE,
            FILE_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT | \
            FILE_OPEN_FOR_BACKUP_INTENT);

        if (NT_SUCCESS(Status)) {
            NtClose(Handle);
        }
    }
}


static HRESULT HrSysFromStatus(NTSTATUS Status)
{
    if (RtlNtStatusToDosError(Status) > 0) {
        return (RtlNtStatusToDosError(Status) & 0xffff) | 0x80070000;
    }
    return RtlNtStatusToDosError(Status);
}

// Query size and last-write time of an existing file
static HRESULT HrQuerySystemFile(OBJECT_STRING* Name, LPSTR szResp, DWORD cchResp)
{
    HANDLE h = NULL;
    OBJECT_ATTRIBUTES ObjA;
    IO_STATUS_BLOCK Iosb;
    FILE_NETWORK_OPEN_INFORMATION info;
    NTSTATUS Status;
    HRESULT hr;

    InitializeObjectAttributes(&ObjA, Name, OBJ_CASE_INSENSITIVE, 0, 0);
    Status = NtOpenFile(&h, GENERIC_READ | SYNCHRONIZE, &ObjA, &Iosb, FILE_SHARE_READ,
        FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE);
    if (NT_SUCCESS(Status)) {
        Status = NtQueryInformationFile(h, &Iosb, &info, sizeof(info),
            (FILE_INFORMATION_CLASS)0x22);
    }
    if (h) {
        NtClose(h);
    }
    hr = HrSysFromStatus(Status);
    if ((LONG)hr < 0) {
        _snprintf(szResp, cchResp, "HRESULT 0x%x", hr);
    } else {
        _snprintf(szResp, cchResp, "0x%I64x 0x%I64x",
            info.EndOfFile.QuadPart, info.LastWriteTime.QuadPart);
        hr = XBDM_NOERR;
    }
    szResp[cchResp - 1] = 0;
    return hr;
}

// Copy a file that already lives on the console and stamp it with ftime
static HRESULT HrCopyLocalSystemFile(OBJECT_STRING* Src, OBJECT_STRING* Dst,
    PLARGE_INTEGER FileTime)
{
    HANDLE hSrc = NULL, hDst = NULL;
    PVOID Buf;
    OBJECT_ATTRIBUTES ObjA;
    IO_STATUS_BLOCK Iosb;
    FILE_NETWORK_OPEN_INFORMATION info;
    FILE_BASIC_INFORMATION Basic;
    LARGE_INTEGER Alloc, Off;
    UCHAR fDelete;
    NTSTATUS Status;

    CreateDirectoryFromPath(Dst);
    Buf = MmAllocateSystemMemory(0x10000, PAGE_READWRITE);
    if (!Buf) {
        Status = STATUS_NO_MEMORY;
    } else {
        InitializeObjectAttributes(&ObjA, Src, OBJ_CASE_INSENSITIVE, 0, 0);
        Status = NtOpenFile(&hSrc, GENERIC_READ | SYNCHRONIZE, &ObjA, &Iosb, FILE_SHARE_READ,
            FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE | 0x40);
        if (NT_SUCCESS(Status)) {
            Status = NtQueryInformationFile(hSrc, &Iosb, &info, sizeof(info),
                (FILE_INFORMATION_CLASS)0x22);
        }
        if (NT_SUCCESS(Status)) {
            InitializeObjectAttributes(&ObjA, Dst, OBJ_CASE_INSENSITIVE, 0, 0);
            Status = NtCreateFile(&hDst, GENERIC_WRITE | DELETE | SYNCHRONIZE, &ObjA, &Iosb,
                &info.EndOfFile, FILE_ATTRIBUTE_NORMAL, 0, FILE_OVERWRITE_IF, 100);
        }
        if (NT_SUCCESS(Status)) {
            Alloc = info.EndOfFile;
            Status = NtSetInformationFile(hDst, &Iosb, &Alloc, sizeof(Alloc),
                FileEndOfFileInformation);
        }
        if (NT_SUCCESS(Status)) {
            Off.QuadPart = 0;
            while ((ULONGLONG)Off.QuadPart < (ULONGLONG)info.EndOfFile.QuadPart) {
                Status = NtReadFile(hSrc, NULL, NULL, NULL, &Iosb, Buf, 0x10000, &Off);
                if (!NT_SUCCESS(Status)) break;
                Status = NtWriteFile(hDst, NULL, NULL, NULL, &Iosb, Buf,
                    (ULONG)Iosb.Information, &Off);
                if (!NT_SUCCESS(Status)) break;
                Off.QuadPart += Iosb.Information;
            }
        }
        if (NT_SUCCESS(Status)) {
            Basic.CreationTime = *FileTime;
            Basic.LastAccessTime = *FileTime;
            Basic.LastWriteTime = *FileTime;
            Basic.ChangeTime = *FileTime;
            Basic.FileAttributes = info.FileAttributes;
            Status = NtSetInformationFile(hDst, &Iosb, &Basic, sizeof(Basic),
                FileBasicInformation);
        }
        if (!NT_SUCCESS(Status) && hDst) {
            fDelete = 1;
            NtSetInformationFile(hDst, &Iosb, &fDelete, 1, FileDispositionInformation);
        }
    }
    if (Buf) {
        MmFreeSystemMemory(Buf, 0x10000);
    }
    if (hSrc) {
        NtClose(hSrc);
    }
    if (hDst) {
        NtClose(hDst);
    }
    return HrSysFromStatus(Status);
}

HRESULT HrUpdateSystemFile(LPCSTR sz, LPSTR szResp, DWORD cchResp, PDM_CMDCONT pdmcc)
{
    CCS* pccs;
    NTSTATUS Status;
    OBJECT_ATTRIBUTES ObjA;
    OBJECT_STRING ObjS, SrcS;
    char buffer[512], srcbuf[512];
    LARGE_INTEGER FileSize;
    char* psz;
    IO_STATUS_BLOCK IoStatusBlock;
    FILE_END_OF_FILE_INFORMATION feof;
    UCHAR fDelete;
    DWORD dwQuery;
    HRESULT hr;

    if (!pdmcc) {
        return E_FAIL;
    }
    pccs = (CCS*)pdmcc->CustomData;

    pccs->sysupd.FileBuffer = DmAllocatePoolWithTag(DISK_BUF_SIZE + sizeof(buffer), 'ufsx');
    if (!pccs->sysupd.FileBuffer) {
        _snprintf(szResp, cchResp, "HRESULT 0x%x", E_OUTOFMEMORY);
        szResp[cchResp - 1] = 0;
        return E_OUTOFMEMORY;
    }
    pccs->sysupd.FileName.Length = 0;
    pccs->sysupd.FileName.MaximumLength = sizeof(buffer);
    pccs->sysupd.FileName.Buffer = (PCHAR)((ULONG_PTR)pccs->sysupd.FileBuffer + DISK_BUF_SIZE);

    hr = E_INVALIDARG;
    if (FGetSzParam(sz, "name", pccs->sysupd.FileName.Buffer, sizeof(buffer))) {
        pccs->sysupd.FileName.Length = (USHORT)strlen(pccs->sysupd.FileName.Buffer);
        ASSERT(pccs->sysupd.FileName.Length < sizeof(buffer));

        if (FGetDwParam(sz, "query", &dwQuery) && dwQuery) {
            hr = HrQuerySystemFile(&pccs->sysupd.FileName, szResp, cchResp);
        } else if (FGetNamedDwParam(sz, "ftimehi", (DWORD*)&pccs->sysupd.FileTime.HighPart, szResp) &&
                   FGetNamedDwParam(sz, "ftimelo", (DWORD*)&pccs->sysupd.FileTime.LowPart, szResp)) {
            if (FGetSzParam(sz, "localsrc", srcbuf, sizeof(srcbuf))) {
                RtlInitObjectString(&SrcS, srcbuf);
                hr = HrCopyLocalSystemFile(&SrcS, &pccs->sysupd.FileName,
                    &pccs->sysupd.FileTime);
            } else if (FGetNamedDwParam(sz, "size", &pdmcc->BytesRemaining, szResp) &&
                       FGetNamedDwParam(sz, "crc", &pccs->sysupd.ExpectedCrc, szResp)) {
                strcpy(buffer, pccs->sysupd.FileName.Buffer);
                psz = strrchr(buffer, '\\');
                if (!psz || (DWORD)(sizeof(buffer) - 1 - ((ULONG_PTR)psz - (ULONG_PTR)buffer)) < 0xe) {
                    hr = 0x8007007b;
                } else {
                    sprintf(psz, "\\temp%04x.tmp", (DWORD)*KeTickCount & 0xFFFF);
                    RtlInitObjectString(&ObjS, buffer);
                    InitializeObjectAttributes(&ObjA, &ObjS, OBJ_CASE_INSENSITIVE, 0, 0);
                    CreateDirectoryFromPath(&ObjS);

                    FileSize.QuadPart = pdmcc->BytesRemaining;
                    Status = NtCreateFile(&pccs->sysupd.FileHandle,
                        GENERIC_WRITE | DELETE | SYNCHRONIZE, &ObjA, &IoStatusBlock,
                        &FileSize, FILE_ATTRIBUTE_NORMAL,
                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, FILE_CREATE,
                        FILE_SYNCHRONOUS_IO_NONALERT | FILE_OPEN_FOR_BACKUP_INTENT);
                    if (NT_SUCCESS(Status)) {
                        feof.EndOfFile = FileSize;
                        Status = NtSetInformationFile(pccs->sysupd.FileHandle, &IoStatusBlock,
                            &feof, sizeof(feof), FileEndOfFileInformation);
                        if (NT_SUCCESS(Status)) {
                            pccs->sysupd.BytesReceived = 0;
                            pccs->sysupd.Crc = ~0UL;
                            pdmcc->Buffer = pccs->sysupd.FileBuffer;
                            pdmcc->BufferSize = DISK_BUF_SIZE;
                            pdmcc->HandlingFunction = HrReceiveSystemFile;
                            return XBDM_READYFORBIN;
                        }
                        fDelete = 1;
                        NtSetInformationFile(pccs->sysupd.FileHandle, &IoStatusBlock,
                            &fDelete, 1, FileDispositionInformation);
                        NtClose(pccs->sysupd.FileHandle);
                        pccs->sysupd.FileHandle = NULL;
                    }
                    hr = HrSysFromStatus(Status);
                }
            }
        }
    }

    DmFreePool(pccs->sysupd.FileBuffer);
    if ((LONG)hr < 0) {
        _snprintf(szResp, cchResp, "HRESULT 0x%x", hr);
        szResp[cchResp - 1] = 0;
    } else {
        hr = XBDM_NOERR;
    }
    return hr;
}
