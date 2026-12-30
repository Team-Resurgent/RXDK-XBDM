/*
 *
 * dmfile.c
 *
 * Utility functions for dealing with filenames and 
 * files.
 *
 */

#include "dmp.h"

void MapDebugDrive(OCHAR chDrive, PCOSTR szPrefix);

//-----------------------------------------------------------------------------------------------------
// Table for converting drive names to object manager names
//-----------------------------------------------------------------------------------------------------
const OCHAR EDRIVE_OBNAME[]=OTEXT("\\Device\\Harddisk0\\Partition1\\Devkit");
const OCHAR SDRIVE_OBNAME[]=OTEXT("\\Device\\Harddisk0\\Partition1\\TDATA");
const OCHAR VDRIVE_OBNAME[]=OTEXT("\\Device\\Harddisk0\\Partition1\\UDATA");
const OCHAR CDROM_OBNAME[]=OTEXT("\\Device\\Cdrom0");
const OCHAR CDDEVKIT_OBNAME[]=OTEXT("\\Device\\Cdrom0\\Devkit");
const OCHAR ILLEGAL_OBNAME[]=OTEXT("\\Badpath");
const OCHAR MEDIABOARD_OBNAME[]=OTEXT("\\Device\\MediaBoard\\Partition0");
const OCHAR PDRIVE_OBNAME[]=OTEXT("\\Device\\Harddisk0\\Partition5");
const OCHAR QDRIVE_OBNAME[]=OTEXT("\\Device\\Harddisk0\\Partition4");
const OCHAR RDRIVE_OBNAME[]=OTEXT("\\Device\\Harddisk0\\Partition3");
const OCHAR SYMLINK_OBNAME[]=OTEXT("\\??\\0:");

typedef struct _DRIVENAME_CONVERSION_ENTRY
{
    PCOSTR  ObjectName;
    ULONG   ObjectNameLength; //Without a terminating NULL
    OCHAR	DriveName;
    BOOL    Visible;
} DRIVENAME_TABLE_ENTRY, *PDRIVENAME_TABLE_ENTRY;

DRIVENAME_TABLE_ENTRY DriveNameConversionTable[] = 
{
    { EDRIVE_OBNAME, sizeof(EDRIVE_OBNAME)/sizeof(OCHAR)-1, 'E', 1 },
    { SDRIVE_OBNAME, sizeof(SDRIVE_OBNAME)/sizeof(OCHAR)-1, 'S', 1 },
    { VDRIVE_OBNAME, sizeof(VDRIVE_OBNAME)/sizeof(OCHAR)-1, 'V', 1 },
	{ CDROM_OBNAME, sizeof(CDROM_OBNAME)/sizeof(OCHAR)-1, 'A', 1, },
	// block the C, Y and B drives if they're mapped by the shell
    { ILLEGAL_OBNAME, sizeof(ILLEGAL_OBNAME)/sizeof(OCHAR)-1, 'C', 0 },
    { ILLEGAL_OBNAME, sizeof(ILLEGAL_OBNAME)/sizeof(OCHAR)-1, 'Y', 0 },
    { ILLEGAL_OBNAME, sizeof(ILLEGAL_OBNAME)/sizeof(OCHAR)-1, 'B', 0 },
    // the utility partitions (5849 table at 0x44ed68)
    { PDRIVE_OBNAME, sizeof(PDRIVE_OBNAME)/sizeof(OCHAR)-1, 'P', 1 },
    { QDRIVE_OBNAME, sizeof(QDRIVE_OBNAME)/sizeof(OCHAR)-1, 'Q', 1 },
    { RDRIVE_OBNAME, sizeof(RDRIVE_OBNAME)/sizeof(OCHAR)-1, 'R', 1 },
    // xbdm's own way to E:\devkit, for its files that stay there when E is
    // moved. Not a letter a debugger can see.
    { EDRIVE_OBNAME, sizeof(EDRIVE_OBNAME)/sizeof(OCHAR)-1, FIXED_DEVKIT, 0 },
    // include a drive for the use of recovery
	{ CDDEVKIT_OBNAME, sizeof(CDDEVKIT_OBNAME)/sizeof(OCHAR)-1, 1,  },
    // and space for more
    { NULL, 0, 0, 0, },
    { NULL, 0, 0, 0, },
    { NULL, 0, 0, 0, },
    { NULL, 0, 0, 0, },
    { NULL, 0, 0, 0, },
};

/* 0x4188e6: arcade boards (Chihiro) boot from the media board, so there the A
 * drive is its first partition instead of the DVD. */
void InitDriveTable(void)
{
	/* A kernel data export: the import slot holds its address. */
	const ULONG *pulFlags = *(const ULONG **)&XboxHardwareInfo;
	PDRIVENAME_TABLE_ENTRY pdte;

	if(!(*pulFlags & 0x100))
		return;
	for(pdte = DriveNameConversionTable; pdte->ObjectName; ++pdte)
		if(pdte->DriveName == 'A') {
			pdte->ObjectName = MEDIABOARD_OBNAME;
			pdte->ObjectNameLength = sizeof(MEDIABOARD_OBNAME)/sizeof(OCHAR)-1;
			break;
		}
}

/* Debuggers see the devkit folder as xE:. RXDK-XShell can list its programs
 * from another data partition, and keeps that in the console's xlaunch.ini as
 * ProgramsDrive="F" or "G"; xE: goes with it. With no file, no such line or no
 * such drive, it is E:'s. Read when the monitor starts and again before a
 * reboot, since a warm reboot leaves the monitor loaded. */
static OCHAR oszMovedDevkit[] = OTEXT("\\Device\\Harddisk0\\Partition0\\Devkit");
#define MOVED_PARTITION (sizeof(OTEXT("\\Device\\Harddisk0\\Partition"))/sizeof(OCHAR)-1)

#define XLAUNCH_MAX 0x4000  /* the most XShell reads of it */

/* The file is UTF-16 with a byte order mark, one Name="value" to a line */
static OCHAR ChDevkitPartition(void)
{
	static OCHAR oszFile[] = OTEXT("\\Device\\Harddisk0\\Partition2\\xlaunch.ini");
	static const char szName[] = "ProgramsDrive=\"";
	const int cchName = sizeof(szName) - 1;
	OBJECT_STRING name;
	OBJECT_ATTRIBUTES oa;
	IO_STATUS_BLOCK iosb;
	HANDLE h;
	WCHAR *pwch;
	int cwch, iwch, ich;
	OCHAR chPartition = 0;

	RtlInitObjectString(&name, oszFile);
	InitializeObjectAttributes(&oa, &name, OBJ_CASE_INSENSITIVE, NULL, NULL);
	if(!NT_SUCCESS(NtCreateFile(&h, GENERIC_READ | SYNCHRONIZE, &oa, &iosb, NULL,
		0, FILE_SHARE_READ, FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT)))
		return 0;
	pwch = DmAllocatePoolWithTag(XLAUNCH_MAX, 'mdbX');
	if(pwch && NT_SUCCESS(NtReadFile(h, NULL, NULL, NULL, &iosb, pwch,
		XLAUNCH_MAX, NULL)))
	{
		cwch = (int)(iosb.Information / sizeof(WCHAR));
		/* Each line starts after the mark or a line feed */
		for(iwch = 1; iwch + cchName < cwch; ++iwch) {
			if(iwch != 1 && pwch[iwch - 1] != '\n')
				continue;
			for(ich = 0; ich < cchName; ++ich)
				if(pwch[iwch + ich] != (WCHAR)szName[ich])
					break;
			if(ich < cchName)
				continue;
			if(pwch[iwch + cchName] == 'F')
				chPartition = '6';
			else if(pwch[iwch + cchName] == 'G')
				chPartition = '7';
			break;
		}
	}
	if(pwch)
		DmFreePool(pwch);
	NtClose(h);
	return chPartition;
}

void ApplyDevkitDrive(void)
{
	OCHAR chPartition = ChDevkitPartition();
	OBJECT_STRING name;
	OBJECT_ATTRIBUTES oa;
	IO_STATUS_BLOCK iosb;
	HANDLE h;

	if(chPartition) {
		oszMovedDevkit[MOVED_PARTITION] = chPartition;
		RtlInitObjectString(&name, oszMovedDevkit);
		InitializeObjectAttributes(&oa, &name, OBJ_CASE_INSENSITIVE, NULL, NULL);
		/* The folder is made if the drive has none yet */
		if(NT_SUCCESS(NtCreateFile(&h, FILE_LIST_DIRECTORY | SYNCHRONIZE, &oa,
			&iosb, NULL, FILE_ATTRIBUTE_DIRECTORY,
			FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_OPEN_IF,
			FILE_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT)))
		{
			NtClose(h);
			MapDebugDrive('E', oszMovedDevkit);
			return;
		}
	}
	MapDebugDrive('E', EDRIVE_OBNAME);
}

void MapDebugDrive(OCHAR chDrive, PCOSTR szPrefix)
{
	PDRIVENAME_TABLE_ENTRY pdte;

	for(pdte = DriveNameConversionTable; pdte->ObjectName; ++pdte)
		if(pdte->DriveName == chDrive)
			break;

	/* Only fill it in if we're prior to the last entry */
	if((BYTE *)(pdte + 1) < (BYTE *)DriveNameConversionTable +
		sizeof DriveNameConversionTable)
	{
		pdte->ObjectName = szPrefix;
		if(szPrefix) {
			pdte->ObjectNameLength = ocslen(szPrefix);
			pdte->DriveName = chDrive;
            pdte->Visible = TRUE;
		} else if(pdte[1].ObjectName) {
			/* We've unmapped a drive in the middle of the table */
			PDRIVENAME_TABLE_ENTRY pdteLast;
			for(pdteLast = pdte; pdteLast[1].ObjectName; ++pdteLast);
			*pdte = *pdteLast;
			pdteLast->ObjectName = NULL;
		}
	}
}

VOID
FObNameToFileName(
    IN POBJECT_STRING objectName,
    OUT LPSTR pszFileName,
    int cchMax
    )
/*++
    Routine Description:
        Uses the conversion table to subsitute the object manager
        path with a common drive letter exposed by the debugger.
        
        This routine also converts OBJECT_STRING (OCHAR) to CHAR.
--*/
{
    PCOSTR pocSource;
    CHAR  *pcDestination = pszFileName;
    ULONG ulCount;
    PDRIVENAME_TABLE_ENTRY pDriveNameEntry = DriveNameConversionTable;

    cchMax--;  //save room for the NULL termination
    while(pDriveNameEntry->ObjectName)
    {
        if(pDriveNameEntry->DriveName != FIXED_DEVKIT &&
            objectName->Length >= pDriveNameEntry->ObjectNameLength * sizeof(OCHAR)) 
        {
            if(0 == _ocsnicmp(pDriveNameEntry->ObjectName, objectName->Buffer,
				pDriveNameEntry->ObjectNameLength))
            {
			   *pcDestination++ = (char)pDriveNameEntry->DriveName;
			   *pcDestination++ = ':';
			   cchMax -= 2;
               ulCount = objectName->Length-pDriveNameEntry->ObjectNameLength;
               pocSource = objectName->Buffer+pDriveNameEntry->ObjectNameLength;
               while(ulCount-- && (cchMax-- > 0)) *pcDestination++ = (CHAR)*pocSource++;
               *pcDestination = 0; //NULL terminate
               return;
            }
        }
        pDriveNameEntry++;
    }
    //
    //  If we haven't converted it, just copy it.
    //
    ulCount = objectName->Length;
    pocSource = objectName->Buffer;
    while(ulCount-- && (cchMax-- > 0)) *pcDestination++ = (CHAR)*pocSource++;
    *pcDestination = 0; //NULL terminate
    return;
}

BOOL FFileNameToObName(LPCSTR sz, OCHAR *osz, int cchMax)
{
	int ich;
	OCHAR chDrive;
	PCOSTR oszPrefix;
	PDRIVENAME_TABLE_ENTRY pdte;

    if(!sz)
        return FALSE;

	/* The file name must start with drive letter, then ':' then '\' for us
	 * to consider it valid.  If we have a filename of the form "XC:\...",
	 * we'll accept that as well */
	if(sz[0] == 'x' || sz[0] == 'X' && sz[1] != ':')
		++sz;
	if(sz[1] != ':' || sz[2] != '\\')
		return FALSE;
	chDrive = sz[0];
	if(chDrive >= 'a' && chDrive <= 'z')
		chDrive -= 'a' - 'A';
	/* Look in the table to find a map for this drive letter */
	oszPrefix = NULL;
	for(pdte = DriveNameConversionTable; pdte->ObjectName; ++pdte)
		if(chDrive == pdte->DriveName) {
			oszPrefix = pdte->ObjectName;
			chDrive = 0;
			break;
		}
	
	/* If we didn't find a match, we use DosDevices, as long as it's a valid
     * drive */
    if(!oszPrefix) {
	    if(chDrive < 'A' || chDrive > 'Z')
		    return FALSE;
		oszPrefix = SYMLINK_OBNAME;
    }

	for(ich = 0; oszPrefix[ich]; ++ich)
		osz[ich] = oszPrefix[ich];
	if(chDrive)
		osz[ich - 2] = chDrive;
	sz += 2;
	while(*sz && ich < cchMax)
		osz[ich++] = *sz++;
	osz[ich] = 0;
	return TRUE;
}


NTSTATUS
FCreateFile(
    OUT PHANDLE FileHandle,
    IN ACCESS_MASK DesiredAccess,
    IN LPCSTR FileName,
    IN PLARGE_INTEGER AllocationSize OPTIONAL,
    IN ULONG FileAttributes,
    IN ULONG ShareAccess,
    IN ULONG CreateDisposition,
    IN ULONG CreateOptions
    )
/*++
    Routine Description:
        Wraps CreateFile to use ANSI names passed over the debugger protocol.

        1) Do any name conversion to the Object Manager Name.
        2) Initialize OBJECT_ATTRIBUTES structure.
        3) Call NtCreateFile
--*/
{
    OBJECT_STRING objectName;
    OBJECT_ATTRIBUTES objectAttributes;
    IO_STATUS_BLOCK ioStatusBlock;
    OCHAR oszObName[MAX_OBJ_PATH+1];
    NTSTATUS status;

    if(!FFileNameToObName(FileName, oszObName, sizeof(oszObName)/sizeof(OCHAR)))
    {
        status = STATUS_NO_SUCH_FILE;
    } else
    {
	    RtlInitObjectString(&objectName, oszObName);
        InitializeObjectAttributes(
            &objectAttributes,
            &objectName,
            OBJ_CASE_INSENSITIVE,
            NULL,
		    NULL
            );
        status = NtCreateFile(
                    FileHandle,
                    DesiredAccess,
                    &objectAttributes,
                    &ioStatusBlock,
                    AllocationSize,
                    FileAttributes,
                    ShareAccess,
                    CreateDisposition,
                    CreateOptions);
    }
    return status;
}

/* Mark an open file or directory so that closing it deletes it.  The flag is
 * passed as a plain BOOLEAN, which is all FILE_DISPOSITION_INFORMATION holds:
 * winbase.h's DeleteFile macro would rename the structure's field. */
NTSTATUS DmpDeleteOnClose(HANDLE h)
{
    IO_STATUS_BLOCK iosb;
    BOOLEAN fDelete = TRUE;

    return NtSetInformationFile(h, &iosb, &fDelete, sizeof fDelete,
        FileDispositionInformation);
}
