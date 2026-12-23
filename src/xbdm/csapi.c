/*++

Module Name:

    csapi.c

Abstract:

    CSAPI call-stack walking library (see csapi.h).

    This file is a port of the "CSAPI" code linked into the shipping
    xbdm.dll 5849.4 (source file lop\lopx.cpp, VA 0x41d52f - 0x41f8b7),
    reconstructed from the decompiled/disassembled binary.  The logic,
    structure layouts and offsets follow the original; names and comments
    are ours.

    How it works: for every pc on the stack the walker needs to know how
    far the stack pointer is from the return address.  There is no symbol
    or FPO data, so the code scans forward from the pc (breadth first,
    following branches through a small x86 decoder) until it hits a RET,
    tracking pushes, pops, "sub/add esp", prologue/epilogue idioms and
    calls to callees that unwind themselves.  The result (an "FPO" record)
    is cached per pc.  The next frame is computed from it, and sanity
    checked (the new pc must be inside a registered image, decodable, and
    preceded by a CALL).

    Address map of the original functions (for cross reference):

        41d52f CsapiContextSize     41d549 CsapiContextInit
        41d575 CsapiSetImageSet     41d590 CsapiWalk
        41d5f4 CsapiImageSetSize    41d60e CsapiImageSetInit
        41d647 CsapiImageSetAddModule
        41d90e CacheStore           41d969 CacheLookup
        41d9b0 CodeBytesValid       41d9de DecodeAt
        41da08 ContextReset         41da59 Successors
        41db03 SearchReach          41dc0d Reachable
        41dc47 SearchRet            41ddbe PcIsCode
        41ddec UnwindStep1          41de85 UnwindStep2
        41dee0 ScanInstruction      41e262 AnalyseFunction
        41e451 GetFpo               41e4ad StepFrame
        41e605 WalkFrames           41e766-41e920 containers / pools
        41e959 ImageSetFind         41e986 DecodeCached
        41e9bc-41ecf4 byte pattern matchers
        41ed30-41f8b7 x86 decoder (tables at 0x404318-0x407b38)

    The pool allocators (41e80e, 41e82a, 41e855, 41e87c, 41e8a8, 41e8d3,
    41e8ea, 41e901) are included here since they are tiny and share the
    static free lists with the walker.

--*/

#include "dmp.h"
#include "csapi.h"

/* ------------------------------------------------------------------------
 * Layout checks (negative array size => compile error)
 * --------------------------------------------------------------------- */

#define CS_ASSERT_SIZE(t, n)    typedef char cs_size_check_##t[(sizeof(t) == (n)) ? 1 : -1]
#define CS_ASSERT_OFS(t, f, o)  typedef char cs_ofs_check_##t##_##f[(FIELD_OFFSET(t, f) == (o)) ? 1 : -1]

/* ------------------------------------------------------------------------
 * x86 decoder structures
 * --------------------------------------------------------------------- */

/* Decoder CPU modes (passed to X86DecInit) */
#define X86_MODE_32             0x0d
#define X86_MODE_16             0x0e
#define X86_MODE_64             0x0f

/*
 * Opcode table entry (8 bytes).  Id >= 0 is a mnemonic id; negative ids
 * are table escapes:
 *    -1  invalid / prefix byte
 *    -2  Link is a table of 8 entries indexed by modrm.reg (or an x87 /
 *        3DNow / special escape)
 *    -3  Link is a 4 entry table selected by the F2/F3/66 prefix
 *        [none, F3, 66, F2]
 *    -4  Link is a 2 entry table [memory form, register form (mod==3)]
 *    -5  Link is a 2 entry table [normal, F0 (lock) form]
 */
typedef struct _X86_OPENTRY {
    SHORT Id;               /* mnemonic id or escape (see above) */
    SHORT Class;            /* operand class (see X86CLASS_*) */
    ULONG Link;             /* const X86_OPINFO * or const X86_OPENTRY * */
} X86_OPENTRY;

/* Operand info record (20 bytes, lives in the table blob) */
typedef struct _X86_OPINFO {
    ULONG ModRm;            /* 0 none, 1 modrm, 2 modrm mem only, 3 modrm reg only */
    ULONG ImmKind;          /* immediate size selector, see X86Decode */
    ULONG Operands[3];      /* operand descriptors, not used by the walker */
} X86_OPINFO;

CS_ASSERT_SIZE(X86_OPENTRY, 8);
CS_ASSERT_SIZE(X86_OPINFO, 0x14);

/* Mnemonic ids (index into the original mnemonic string table) */
#define X86MN_ADD       0x007
#define X86MN_CALL      0x01a
#define X86MN_LEA       0x10d
#define X86MN_LEAVE     0x10e
#define X86MN_MOV       0x129
#define X86MN_NOP       0x14d
#define X86MN_POP       0x18d
#define X86MN_PUSH      0x1ba
#define X86MN_RET       0x1c8
#define X86MN_SUB       0x1fa

/* Operand classes (X86_OPENTRY.Class) used by the walker */
#define X86CLASS_JMP_IND    0x07    /* indirect jmp (jmp r/m) */
#define X86CLASS_CALL_REL   0x0f    /* near call/jmp rel32 */
#define X86CLASS_CALL_IND   0x11    /* indirect call */

/*
 * Decoder object.  Lives at offset 0 of the CSAPI context (0xf0 bytes).
 */
typedef struct _X86DEC {
    ULONG Mode;                 /* 00 X86_MODE_xx */
    BYTE  Is64;                 /* 04 */
    BYTE  Pad05[3];
    ULONG Reserved08[8];        /* 08 */
    ULONG Pc;                   /* 28 address of the instruction (low) */
    ULONG PcHi;                 /* 2c address of the instruction (high) */
    ULONG DefAddrSize;          /* 30 default address size (2/4/8) */
    ULONG DefOpSize;            /* 34 default operand size */
    ULONG AltAddrSize;          /* 38 size selected by 67 prefix */
    ULONG AltOpSize;            /* 3c size selected by 66 prefix */
    const BYTE *pCursor;        /* 40 current read pointer */
    ULONG MaxLen;               /* 44 bytes available */
    ULONG Len;                  /* 48 bytes consumed (= instruction length) */
    BYTE  Bytes[16];            /* 4c copy of the instruction bytes */
    const X86_OPENTRY *pEntry;  /* 5c opcode table entry of the instruction */
    ULONG AddrSize;             /* 60 current address size */
    ULONG OpSize;               /* 64 current operand size */
    BYTE  SegPrefix;            /* 68 segment override prefix byte */
    BYTE  RepPrefix;            /* 69 lock/rep/repne prefix byte */
    BYTE  AddrOverride;         /* 6a 67 prefix seen */
    BYTE  OpOverride;           /* 6b 66 prefix seen */
    BYTE  RexPresent;           /* 6c */
    BYTE  RexW;                 /* 6d */
    BYTE  RexR;                 /* 6e */
    BYTE  RexX;                 /* 6f */
    BYTE  RexB;                 /* 70 */
    BYTE  Pad71[3];
    ULONG PrefixLen;            /* 74 offset of the opcode byte(s) */
    ULONG ModrmOff;             /* 78 offset of the modrm byte */
    ULONG ModrmLen;             /* 7c modrm + sib + displacement length */
    ULONG ImmOff;               /* 80 offset of the immediate */
    ULONG OpClass;              /* 84 X86_OPENTRY.Class of the instruction */
    BYTE  Pad88[0x60];          /* 88 */
    BYTE  Flag0E8;              /* e8 */
    BYTE  PadE9[7];
} X86DEC;

CS_ASSERT_SIZE(X86DEC, 0xf0);
CS_ASSERT_OFS(X86DEC, Pc, 0x28);
CS_ASSERT_OFS(X86DEC, Len, 0x48);
CS_ASSERT_OFS(X86DEC, Bytes, 0x4c);
CS_ASSERT_OFS(X86DEC, pEntry, 0x5c);
CS_ASSERT_OFS(X86DEC, OpOverride, 0x6b);
CS_ASSERT_OFS(X86DEC, PrefixLen, 0x74);
CS_ASSERT_OFS(X86DEC, OpClass, 0x84);
CS_ASSERT_OFS(X86DEC, Flag0E8, 0xe8);

/* ------------------------------------------------------------------------
 * Walker structures
 * --------------------------------------------------------------------- */

typedef struct _CSAPI_FRAME {
    ULONG Eip;
    ULONG Esp;
    ULONG Ebp;
} CSAPI_FRAME;

/*
 * "FPO" record (0x14 bytes): the unwind information for one pc, computed by
 * AnalyseFunction.  Field meanings (best-effort interpretation of the
 * original use):
 *    SaveSlot    offset (from the base chosen in UnwindStep1) of the
 *                saved-EBP slot
 *    EspAdjust   bytes to add to esp to reach the return address slot
 *    RetAdjust   bytes popped by the final RET (+4 for the return address)
 *    EbpAdjust   adjustment of EBP (add ebp, imm)
 *    Flags       see FPO_* below
 * The four bytes of Flags are also used individually.
 */
typedef struct _CSAPI_FPO {
    LONG  SaveSlot;                 /* 00 */
    LONG  EspAdjust;                /* 04 */
    LONG  RetAdjust;                /* 08 */
    LONG  EbpAdjust;                /* 0c */
    union {
        ULONG Flags;                /* 10 */
        struct {
            BYTE Anomalies;         /* 10 count of suspicious instructions */
            BYTE Nops;              /* 11 count of nops */
            BYTE Bits16;            /* 12 */
            BYTE Bits24;            /* 13 */
        };
    };
} CSAPI_FPO;

CS_ASSERT_SIZE(CSAPI_FPO, 0x14);

#define FPO_PHASE_MASK      0x00070000  /* prologue/epilogue phase: */
#define FPO_PHASE_NONE      0x00000000  /*   nothing seen */
#define FPO_PHASE_PUSH      0x00010000  /*   push ebp / mov [esp+x],ebp seen */
#define FPO_PHASE_MOVEBP    0x00020000  /*   mov ebp,esp (or lea) seen */
#define FPO_PHASE_MOVESP    0x00030000  /*   mov esp,ebp seen */
#define FPO_PHASE_DONE      0x00040000  /*   pop ebp / leave seen */
#define FPO_SEARCHING       0x00100000  /* scan has not reached a RET yet */
#define FPO_ESP_FROM_EBP    0x00400000  /* mov esp,ebp (or leave) seen */
#define FPO_EBP_SET         0x00800000  /* mov ebp,esp / lea ebp seen */
#define FPO_EBP_SAVED       0x01000000  /* saved EBP is on the stack */
#define FPO_PATH_MASK       0x38000000  /* which successor of a branch */
#define FPO_CALLEE_KNOWN    0x04000000  /* adjustment taken from a callee */

/* Work item of the breadth first scans: link word + pc + FPO state */
typedef struct _CSAPI_NODE {
    struct _CSAPI_NODE *Link;       /* 00 free list link */
    ULONG Pc;                       /* 04 */
    CSAPI_FPO Fpo;                  /* 08 */
} CSAPI_NODE;

CS_ASSERT_SIZE(CSAPI_NODE, 0x1c);

/* FIFO of ULONGs, 0x400c bytes.  Elements are consumed from pRead;
 * pWrite never wraps, so at most 0x1000 pushes are possible. */
#define CS_STACK_ENTRIES    0x1000
typedef struct _CSAPI_STACK {
    struct _CSAPI_STACK *Link;      /* 00 free list link */
    ULONG *pRead;                   /* 04 */
    ULONG *pWrite;                  /* 08 */
    ULONG Data[CS_STACK_ENTRIES];   /* 0c */
} CSAPI_STACK;

CS_ASSERT_SIZE(CSAPI_STACK, 0x400c);

/* Direct mapped tag table: Tag[key & 0x3ff] == key means "present" */
#define CS_TAG_ENTRIES      0x400
#define CS_TAG_MASK         (CS_TAG_ENTRIES - 1)
typedef struct _CSAPI_TAGSET {
    ULONG Reserved;                 /* 00 (free list link when pooled) */
    ULONG Tag[CS_TAG_ENTRIES];      /* 04 */
    ULONG Count;                    /* 1004 number of stores */
} CSAPI_TAGSET;

CS_ASSERT_SIZE(CSAPI_TAGSET, 0x1008);

/* Bump allocator arena, 1MB, resets on every frame step */
#define CS_POOL_SIZE        0x100000
typedef struct _CSAPI_POOL {
    BYTE *pNext;                    /* 00 next free byte */
    BYTE Arena[CS_POOL_SIZE];       /* 04 */
} CSAPI_POOL;

/* Caches */
#define CS_CACHE_ENTRIES    0x400
#define CS_CACHE_FPO        0       /* pc -> CSAPI_FPO */
#define CS_CACHE_REACH      1       /* pc -> CSAPI_REACH */

typedef struct _CSAPI_REACH {
    ULONG Start;                    /* start pc the search began from */
    ULONG Found;                    /* low byte: pc was reached */
} CSAPI_REACH;

typedef struct _CSAPI_IMAGERANGE {
    ULONG Base;
    ULONG End;
} CSAPI_IMAGERANGE;

#define CS_MAX_IMAGES       0x100
typedef struct _CSAPI_IMAGESET {
    CSAPI_IMAGERANGE Range[CS_MAX_IMAGES];  /* 000 */
    ULONG Count;                            /* 800 */
} CSAPI_IMAGESET;

CS_ASSERT_SIZE(CSAPI_IMAGESET, 0x804);

/*
 * The walker context (0x10b154 bytes).
 */
typedef struct _CSAPI_CONTEXT {
    X86DEC Decoder;                 /* 000000 decoder object */
    X86DEC *pDecoder;               /* 0000f0 (== &Decoder) */
    ULONG LastDecodedPc;            /* 0000f4 pc of the instruction in Decoder */
    ULONG StackHigh;                /* 0000f8 stack limit (exclusive) */
    ULONG StackLow;                 /* 0000fc stack base (initial esp) */
    ULONG Reserved100;              /* 000100 */
    CSAPI_IMAGESET *pImageSet;      /* 000104 */
    ULONG Reserved108;              /* 000108 */
    CSAPI_POOL Pool;                /* 00010c */
    CSAPI_FPO TmpFpo;               /* 100110 scratch record for GetFpo */
    CSAPI_REACH TmpReach;           /* 100124 scratch record for SearchReach */
    BYTE Pad12c[0x10213c - 0x10012c];
    CSAPI_TAGSET Tags[2];           /* 10213c tag tables of the two caches */
    BYTE FpoCache[CS_CACHE_ENTRIES][sizeof(CSAPI_FPO)];     /* 10414c */
    BYTE ReachCache[CS_CACHE_ENTRIES][sizeof(CSAPI_REACH)]; /* 10914c */
    BYTE *pCacheData[2];            /* 10b14c base of the two cache arrays */
} CSAPI_CONTEXT;

CS_ASSERT_SIZE(CSAPI_CONTEXT, 0x10b154);
CS_ASSERT_OFS(CSAPI_CONTEXT, pDecoder, 0xf0);
CS_ASSERT_OFS(CSAPI_CONTEXT, StackHigh, 0xf8);
CS_ASSERT_OFS(CSAPI_CONTEXT, pImageSet, 0x104);
CS_ASSERT_OFS(CSAPI_CONTEXT, Pool, 0x10c);
CS_ASSERT_OFS(CSAPI_CONTEXT, TmpFpo, 0x100110);
CS_ASSERT_OFS(CSAPI_CONTEXT, Tags, 0x10213c);
CS_ASSERT_OFS(CSAPI_CONTEXT, FpoCache, 0x10414c);
CS_ASSERT_OFS(CSAPI_CONTEXT, pCacheData, 0x10b14c);

/* Size of one entry of each cache (original: table at 0x450844) */
static const ULONG g_CacheEntrySize[2] = { sizeof(CSAPI_FPO), sizeof(CSAPI_REACH) };

/* ------------------------------------------------------------------------
 * Opcode tables
 *
 * The decoder tables of the original live in .text at 0x404318 - 0x407b38.
 * They are reproduced here verbatim as one blob; all pointer words (which
 * the original stored as absolute addresses with relocations) are written
 * relative to the blob via T().  X86VA() converts an original VA to a
 * pointer into the blob.
 * --------------------------------------------------------------------- */

#define X86TAB_BASE         0x404318UL
#define X86TAB_SIZE         0x3820UL

static const ULONG g_X86Tab[X86TAB_SIZE / 4];

#define X86VA(va)           ((const X86_OPENTRY *)((const BYTE *)g_X86Tab + ((va) - X86TAB_BASE)))

/* Entry points used by the decoder (original VAs) */
#define X86VA_ONEBYTE       0x406b38    /* 256 entries, index = opcode */
#define X86VA_TWOBYTE       0x407338    /* 256 entries, index = 2nd opcode byte (after 0F) */
#define X86VA_3DNOW_ENTRY   0x4073b0    /* two-byte entry 0F 0F: suffix byte selects table */
#define X86VA_3DNOW         0x4055d0    /* 0xc0 entries, index = suffix byte */
#define X86VA_GROUP8_ENTRY  0x407948    /* two-byte entry whose group is picked by byte < 8 */
#define X86VA_GROUP8        0x4063a0    /* 8 entries */
#define X86VA_GROUP8_ELSE   0x4063e0    /* entry used if the byte is >= 8 */
#define X86VA_AAMAAD        0x404bd0    /* indexed by opcode, D4/D5 with imm8 != 10 */

#define T(off)              ((ULONG)((const BYTE *)g_X86Tab + (off)))

static const ULONG g_X86Tab[X86TAB_SIZE / 4] = {
    /* 404318: operand-info records (20 bytes each, no pointers) */
    0x00000000, 0x00000000,
    0x00000000, 0x00000000,
    0x00000000, 0x00000000,
    0x00000000, 0x00030300,
    0x00000000, 0x00000000,
    0x00000000, 0x00000001,
    0x00000100, 0x00000000,
    0x00000000, 0x00000000,
    0x00000002, 0x00010700,
    0x00000000, 0x00000000,
    0x00000000, 0x00000002,
    0x00010800, 0x00000000,
    0x00000000, 0x00000000,
    0x00000002, 0x00010700,
    0x00001601, 0x00000000,
    0x00000000, 0x00000002,
    0x00010700, 0x00001701,
    0x00000000, 0x00000000,
    0x00000003, 0x00000000,
    0x00000000, 0x00000000,
    0x00000000, 0x00000005,
    0x00000B00, 0x00000000,
    0x00000000, 0x00000000,
    0x00000006, 0x00020C00,
    0x00000000, 0x00000000,
    0x00000000, 0x00000007,
    0x00020C00, 0x00010900,
    0x00000000, 0x00000000,
    0x00000008, 0x00010D00,
    0x00000000, 0x00000000,
    0x00000000, 0x00000009,
    0x00000E00, 0x00000000,
    0x00000000, 0x00000002,
    0x00000000, 0xFFFE1100,
    0x00000000, 0x00000000,
    0x00000003, 0x00000000,
    0x00000000, 0x00000000,
    0x00000000, 0x00000001,
    0x00000002, 0x00001E02,
    0x00021201, 0x00010700,
    0x00000001, 0x00000000,
    0x00011101, 0x00000000,
    0x00000000, 0x00000001,
    0x00000002, 0x00011101,
    0x00010700, 0x00000000,
    0x00000001, 0x00000000,
    0x00011101, 0x00011301,
    0x00000000, 0x00000001,
    0x00000000, 0x00001101,
    0x00000000, 0x00000000,
    0x00000001, 0x00000002,
    0x00001101, 0x00010700,
    0x00000000, 0x00000001,
    0x00000002, 0x00001101,
    0x00010800, 0x00000000,
    0x00000001, 0x00000005,
    0x00001101, 0x00000B00,
    0x00000000, 0x00000001,
    0x00000000, 0x00001101,
    0x00001301, 0x00000000,
    0x00000001, 0x00000000,
    0x00021101, 0x00000000,
    0x00000000, 0x00000001,
    0x00000000, 0x00011301,
    0x00011101, 0x00000000,
    0x00000001, 0x00000000,
    0x00001301, 0x00001101,
    0x00000000, 0x00000002,
    0x00000000, 0x00001301,
    0xFFFD1101, 0x00000000,
    0x00000000, 0x00000000,
    0x00000501, 0x00000000,
    0x00000000, 0x00000002,
    0x00000000, 0x02001101,
    0x00000000, 0x00000000,
    0x00000002, 0x00000000,
    0x00041101, 0x00000000,
    0x00000000, 0x00000002,
    0x00000000, 0xFFFB1101,
    0x00000000, 0x00000000,
    0x00000002, 0x00000000,
    0xFFFC1101, 0x00000000,
    0x00000000, 0x00000002,
    0x00000000, 0x00081101,
    0x00000000, 0x00000000,
    0x00000002, 0x00000000,
    0x00061101, 0x00000000,
    0x00000000, 0x00000002,
    0x00000000, 0xFFFA1101,
    0x00000000, 0x00000000,
    0x00000002, 0x00000000,
    0x000A1101, 0x00000000,
    0x00000000, 0x00000003,
    0x00000000, 0x00001001,
    0x00080F01, 0x00000000,
    0x00000002, 0x00000000,
    0x00021101, 0x00000000,
    0x00000000, 0x00000000,
    0x00000002, 0x00001601,
    0x00010700, 0x00000000,
    0x00000000, 0x00000005,
    0x00001701, 0x00000B00,
    0x00000000, 0x00000000,
    0x00000000, 0x00021801,
    0x00001601, 0x00000000,
    0x00000000, 0x00000000,
    0x00021801, 0x00001701,
    0x00000000, 0x00000000,
    0x00000000, 0x00021801,
    0x00011F01, 0x00000000,
    0x00000000, 0x00000000,
    0x00021801, 0x00001F01,
    0x00000000, 0x00000000,
    0x00000000, 0x00011B01,
    0x00000000, 0x00000000,
    0x00000000, 0x00000000,
    0x00031B01, 0x00000000,
    0x00000000, 0x00000000,
    0x00000000, 0x00001B01,
    0x00000000, 0x00000000,
    0x00000000, 0x00000000,
    0x00041B01, 0x00000000,
    0x00000000, 0x00000000,
    0x00000000, 0x00051B01,
    0x00000000, 0x00000000,
    0x00000000, 0x00000000,
    0x00021B01, 0x00000000,
    0x00000000, 0x00000000,
    0x00000000, 0x00011F01,
    0x00000000, 0x00000000,
    0x00000000, 0x00000000,
    0x00011F01, 0x00012201,
    0x00000000, 0x00000003,
    0x00000000, 0x00002101,
    0x00102001, 0x00000000,
    0x00000001, 0x00000000,
    0x00002101, 0x00042001,
    0x00000000, 0x00000001,
    0x00000000, 0x00002101,
    0x00082001, 0x00000000,
    0x00000000, 0x00000000,
    0x00001F01, 0x00000000,
    0x00000000, 0x00000000,
    0x00000000, 0x00001F01,
    0x00002201, 0x00000000,
    0x00000000, 0x00000000,
    0x00012201, 0x00000000,
    0x00000000, 0x00000000,
    0x00000000, 0x00002201,
    0x00000000, 0x00000000,
    0x00000000, 0x00000000,
    0x00012301, 0x00000000,
    0x00000000, 0x00000001,
    0x00000000, 0x00011102,
    0x00000000, 0x00000000,
    0x00000001, 0x00000000,
    0x00011102, 0x00010300,
    0x00000000, 0x00000001,
    0x00000002, 0x00011102,
    0x00010700, 0x00000000,
    0x00000001, 0x00000000,
    0x00011102, 0x00011301,
    0x00000000, 0x00000001,
    0x00000000, 0x00011102,
    0x00011601, 0x00000000,
    0x00000001, 0x00000000,
    0x00011102, 0x00011302,
    0x00000000, 0x00000001,
    0x00000000, 0x00001102,
    0x00000000, 0x00000000,
    0x00000001, 0x00000000,
    0x00001102, 0x00010300,
    0x00000000, 0x00000001,
    0x00000002, 0x00001102,
    0x00010700, 0x00000000,
    0x00000001, 0x00000002,
    0x00001102, 0x00010800,
    0x00000000, 0x00000001,
    0x00000005, 0x00001102,
    0x00000B00, 0x00000000,
    0x00000001, 0x00000000,
    0x00001102, 0x00001301,
    0x00000000, 0x00000001,
    0x00000002, 0x00001102,
    0x00001301, 0x00010700,
    0x00000001, 0x00000000,
    0x00001102, 0x00001301,
    0x00011601, 0x00000001,
    0x00000000, 0x00001102,
    0x00011601, 0x00000000,
    0x00000001, 0x00000000,
    0x00001102, 0x00001302,
    0x00000000, 0x00000001,
    0x00000000, 0x00021102,
    0x00021301, 0x00000000,
    0x00000001, 0x00000000,
    0x00011302, 0x00011101,
    0x00000000, 0x00000001,
    0x00000000, 0x00011302,
    0x00011102, 0x00000000,
    0x00000000, 0x00000000,
    0xFFFF0602, 0x00000000,
    0x00000000, 0x00000001,
    0x00000000, 0x00001302,
    0x00001101, 0x00000000,
    0x00000001, 0x00000000,
    0x00001302, 0x00001102,
    0x00000000, 0x00000000,
    0x00000000, 0x00000502,
    0x00000000, 0x00000000,
    0x00000002, 0x00000000,
    0x00081102, 0x00000000,
    0x00000000, 0x00000003,
    0x00000002, 0x00001D02,
    0x00010700, 0x00000000,
    0x00000003, 0x00000002,
    0x00102002, 0x00010700,
    0x00000000, 0x00000001,
    0x00000000, 0x00001002,
    0x00080F01, 0x00000000,
    0x00000001, 0x00000002,
    0x00001002, 0x00080F01,
    0x00010700, 0x00000001,
    0x00000000, 0x00001E02,
    0x00001D01, 0x00000000,
    0x00000001, 0x00000000,
    0x00001E02, 0x00041D01,
    0x00000000, 0x00000000,
    0x00000002, 0x00001602,
    0x00010700, 0x00000000,
    0x00000001, 0x00000000,
    0x00001602, 0x00011101,
    0x00000000, 0x00000000,
    0x00000005, 0x00001702,
    0x00000B00, 0x00000000,
    0x00000001, 0x00000000,
    0x00001702, 0x00001101,
    0x00000000, 0x00000000,
    0x00000000, 0x00001702,
    0x00000502, 0x00000000,
    0x00000001, 0x00000000,
    0x00002102, 0xFFFF1101,
    0x00000000, 0x00000001,
    0x00000000, 0x00002102,
    0x00042001, 0x00000000,
    0x00000001, 0x00000000,
    0x00002102, 0x00082001,
    0x00000000, 0x00000001,
    0x00000002, 0x00002102,
    0x00042001, 0x00010700,
    0x00000001, 0x00000002,
    0x00002102, 0x00082001,
    0x00010700, 0x00000001,
    0x00000000, 0x00002102,
    0x00102001, 0x00000000,
    0x00000001, 0x00000002,
    0x00002102, 0x00102001,
    0x00010700, 0x00000001,
    0x00000000, 0x00001900,
    0x00001A00, 0x00000000,
    0x00000001, 0x00000000,
    0x00001A00, 0x00000000,
    0x00000000, 0x00000001,
    0x00000000, 0x00001A00,
    0x00001900, 0x00000000,
    0x00000003, 0x00000000,
    0xFFFF0203, 0xFFFF1101,
    0x00000000, 0x00000003,
    0x00000000, 0xFFFF0403,
    0xFFFF1101, 0x00000000,
    0x00000001, 0x00000000,
    0x00011103, 0x00000000,
    0x00000000, 0x00000001,
    0x00000002, 0x00011103,
    0x00010700, 0x00000000,
    0x00000001, 0x00000000,
    0x00011103, 0x00011301,
    0x00000000, 0x00000001,
    0x00000000, 0xFFFF1103,
    /* 404BD0: alt entries for D4/D5 (AAM/AAD) with imm8 != 10, indexed by opcode */
    0x00001001, 0x00000000,
    0x00000001, 0x00000000,
    0xFFFF1103, 0x00002101,
    0x00000000, 0x00000001,
    0x00000000, 0x00001103,
    0x00000000, 0x00000000,
    0x00000001, 0x00000005,
    0x00001103, 0x00000B00,
    0x00000000, 0x00000001,
    0x00000000, 0x00001103,
    0x00001301, 0x00000000,
    0x00000001, 0x00000000,
    0x00021103, 0x00000000,
    0x00000000, 0x00000001,
    0x00000000, 0x00021103,
    0x00021401, 0x00000000,
    0x00000001, 0x00000000,
    0x00011303, 0x00011101,
    0x00000000, 0x00000000,
    0x00000002, 0x00010503,
    0x00010700, 0x00000000,
    0x00000001, 0x00000000,
    0xFFFF1303, 0x00021101,
    0x00000000, 0x00000001,
    0x00000000, 0xFFFF1303,
    0x00001D01, 0x00000000,
    0x00000001, 0x00000002,
    0xFFFF1303, 0x00001D01,
    0x00010700, 0x00000001,
    0x00000000, 0xFFFF1303,
    0x00042001, 0x00000000,
    0x00000001, 0x00000000,
    0xFFFF1303, 0x00082001,
    0x00000000, 0x00000003,
    0x00000000, 0x00041303,
    0x00102001, 0x00000000,
    0x00000002, 0x00000000,
    0x00001303, 0xFFFE1100,
    0x00000000, 0x00000001,
    0x00000000, 0x00001303,
    0x00011101, 0x00000000,
    0x00000001, 0x00000000,
    0x00001303, 0x00001101,
    0x00000000, 0x00000001,
    0x00000002, 0x00001303,
    0x00001101, 0x00010800,
    0x00000001, 0x00000005,
    0x00001303, 0x00001101,
    0x00000B00, 0x00000002,
    0x00000000, 0x00001303,
    0xFFFC1101, 0x00000000,
    0x00000000, 0x00000000,
    0x00000503, 0x00000000,
    0x00000000, 0x00000000,
    0x00000004, 0x00000503,
    0x00000A00, 0x00000000,
    0x00000002, 0x00000000,
    0x02001103, 0x00000000,
    0x00000000, 0x00000002,
    0x00000000, 0x00041103,
    0x00000000, 0x00000000,
    0x00000002, 0x00000000,
    0x00041103, 0xFFFF1301,
    0x00000000, 0x00000002,
    0x00000000, 0xFFFB1103,
    0x00000000, 0x00000000,
    0x00000002, 0x00000000,
    0x00080F03, 0x00001001,
    0x00000000, 0x00000002,
    0x00000000, 0x00102003,
    0x00002101, 0x00000000,
    0x00000001, 0x00000000,
    0x00080F03, 0x00001001,
    0x00000000, 0x00000001,
    0x00000000, 0x00102003,
    0x00002101, 0x00000000,
    0x00000001, 0x00000000,
    0x00042003, 0x00002101,
    0x00000000, 0x00000001,
    0x00000000, 0x00082003,
    0x00002101, 0x00000000,
    0x00000002, 0x00000000,
    0x00081103, 0x00000000,
    0x00000000, 0x00000002,
    0x00000000, 0x00081103,
    0x00002101, 0x00000000,
    0x00000002, 0x00000000,
    0x00061103, 0x00000000,
    0x00000000, 0x00000002,
    0x00000000, 0xFFFA1103,
    0x00000000, 0x00000000,
    0x00000002, 0x00000000,
    0x000A1103, 0x00000000,
    0x00000000, 0x00000001,
    0x00000000, 0x00001E03,
    0xFFFF1101, 0x00000000,
    0x00000001, 0x00000000,
    0x00001003, 0x00080F01,
    0x00000000, 0x00000001,
    0x00000000, 0x00001003,
    0x00102001, 0x00000000,
    0x00000001, 0x00000000,
    0x00001003, 0x00082001,
    0x00000000, 0x00000002,
    0x00000000, 0x00021103,
    0x00000000, 0x00000000,
    0x00000000, 0x0000000A,
    0x00011503, 0x00001601,
    0x00000000, 0x00000000,
    0x0000000A, 0x00001503,
    0x00001701, 0x00000000,
    0x00000000, 0x00000002,
    0x00001603, 0x00010700,
    0x00000000, 0x00000000,
    0x0000000A, 0x00001603,
    0x00011501, 0x00000000,
    0x00000000, 0x00000000,
    0x00001603, 0x00021801,
    0x00000000, 0x00000003,
    0x00000000, 0xFFFF1103,
    0xFFFF0201, 0x00000000,
    0x00000003, 0x00000000,
    0xFFFF1103, 0xFFFF0401,
    0x00000000, 0x00000003,
    0x00000000, 0xFFFF1103,
    0x00041C01, 0x00000000,
    0x00000001, 0x00000000,
    0x00001803, 0x00000000,
    0x00000000, 0x00000000,
    0x00000002, 0x00001703,
    0x00010700, 0x00000000,
    0x00000000, 0x0000000A,
    0x00001703, 0x00001501,
    0x00000000, 0x00000000,
    0x00000000, 0x00001703,
    0x00021801, 0x00000000,
    0x00000001, 0x00000000,
    0x00021403, 0x00021101,
    0x00000000, 0x00000000,
    0x00000000, 0x00031B03,
    0x00000000, 0x00000000,
    0x00000000, 0x00000000,
    0x00001B03, 0x00000000,
    0x00000000, 0x00000000,
    0x00000000, 0x00041B03,
    0x00000000, 0x00000000,
    0x00000000, 0x00000000,
    0x00051B03, 0x00000000,
    0x00000000, 0x00000000,
    0x00000000, 0x00021B03,
    0x00000000, 0x00000000,
    0x00000003, 0x00000000,
    0xFFFF1C03, 0xFFFF1101,
    0x00000000, 0x00000003,
    0x00000000, 0x00002103,
    0x00080F01, 0x00000000,
    0x00000001, 0x00000000,
    0x00002103, 0x00080F01,
    0x00000000, 0x00000001,
    0x00000000, 0x00002103,
    0x00102001, 0x00000000,
    0x00000001, 0x00000000,
    0x00002103, 0x00042001,
    0x00000000, 0x00000001,
    0x00000000, 0x00002103,
    0x00082001, 0x00000000,
    0x00000002, 0x00000000,
    0x00002103, 0x00081101,
    0x00000000, 0x00000000,
    0x00000000, 0x00012203,
    0x00000000, 0x00000000,
    0x00000000, 0x00000000,
    0x00012203, 0x00021801,
    0x00000000, 0x00000000,
    0x00000000, 0x00012203,
    0x00011F01, 0x00000000,
    0x00000000, 0x00000000,
    0x00002203, 0x00000000,
    0x00000000, 0x00000000,
    0x00000000, 0x00002203,
    0x00021801, 0x00000000,
    0x00000000, 0x00000000,
    0x00002203, 0x00001F01,
    0x00000000, 0x00000000,
    /* 405190: opcode sub-tables begin */
    0x00010007, T(0x4EC),
    0x0001014F, T(0x4EC),
    0x00010006, T(0x4EC),
    0x000101D2, T(0x4EC),
    0x0001000C, T(0x4EC),
    0x000101FA, T(0x4EC),
    0x00010215, T(0x4EC),
    0x00010035, T(0x154),
    0x00010007, T(0x58C),
    0x0001014F, T(0x58C),
    0x00010006, T(0x58C),
    0x000101D2, T(0x58C),
    0x0001000C, T(0x58C),
    0x000101FA, T(0x58C),
    0x00010215, T(0x58C),
    0x00010035, T(0x1B8),
    0x00010007, T(0x578),
    0x0001014F, T(0x578),
    0x00010006, T(0x578),
    0x000101D2, T(0x578),
    0x0001000C, T(0x578),
    0x000101FA, T(0x578),
    0x00010215, T(0x578),
    0x00010035, T(0x1A4),
    0x0001014D, T(0x0),
    0x00010161, T(0x0),
    0x00010213, T(0x76C),
    0x0000FFFF, T(0x0),
    0x00010004, T(0x3C),
    0x00010002, T(0x3C),
    0x000101CA, T(0x4EC),
    0x000101CB, T(0x4EC),
    0x000101C1, T(0x4EC),
    0x000101C4, T(0x4EC),
    0x000101E6, T(0x4EC),
    0x000101E8, T(0x4EC),
    0x000101D0, T(0x4EC),
    0x000101D1, T(0x4EC),
    0x000101CA, T(0x564),
    0x000101CB, T(0x564),
    0x000101C1, T(0x564),
    0x000101C4, T(0x564),
    0x000101E6, T(0x564),
    0x000101E8, T(0x564),
    0x000101D0, T(0x564),
    0x000101D1, T(0x564),
    0x000101CA, T(0x4D8),
    0x000101CB, T(0x4D8),
    0x000101C1, T(0x4D8),
    0x000101C4, T(0x4D8),
    0x000101E6, T(0x4D8),
    0x000101E8, T(0x4D8),
    0x000101D0, T(0x4D8),
    0x000101D1, T(0x4D8),
    0x000101CA, T(0x550),
    0x000101CB, T(0x550),
    0x000101C1, T(0x550),
    0x000101C4, T(0x550),
    0x000101E6, T(0x550),
    0x000101E8, T(0x550),
    0x000101D0, T(0x550),
    0x000101D1, T(0x550),
    0x000101CA, T(0x514),
    0x000101CB, T(0x514),
    0x000101C1, T(0x514),
    0x000101C4, T(0x514),
    0x000101E6, T(0x514),
    0x000101E8, T(0x514),
    0x000101D0, T(0x514),
    0x000101D1, T(0x514),
    0x000101CA, T(0x5DC),
    0x000101CB, T(0x5DC),
    0x000101C1, T(0x5DC),
    0x000101C4, T(0x5DC),
    0x000101E6, T(0x5DC),
    0x000101E8, T(0x5DC),
    0x000101D0, T(0x5DC),
    0x000101D1, T(0x5DC),
    0x00010205, T(0x154),
    0x00010205, T(0x154),
    0x0001014E, T(0x4C4),
    0x0001014C, T(0x4C4),
    0x00010147, T(0x730),
    0x000100EA, T(0x140),
    0x0003007C, T(0x730),
    0x000300E9, T(0x140),
    0x00010205, T(0x1B8),
    0x00010205, T(0x1B8),
    0x0001014E, T(0x53C),
    0x0001014C, T(0x53C),
    0x00010147, T(0x758),
    0x000100EA, T(0x17C),
    0x0003007C, T(0x758),
    0x000300E9, T(0x758),
    0x000100EC, T(0x4C4),
    0x0001007B, T(0x4C4),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x000100EC, T(0x53C),
    0x0001007B, T(0x53C),
    0x0011001A, T(0x17C),
    0x0011001A, T(0x280),
    0x00070100, T(0x17C),
    0x00070100, T(0x280),
    0x000101BA, T(0x17C),
    0x0000FFFF, T(0x0),
    0x000101ED, T(0x910),
    0x000101F8, T(0x910),
    0x00010115, T(0x1E0),
    0x0001011D, T(0x1E0),
    0x0001020C, T(0x1E0),
    0x0001020D, T(0x1E0),
    0x00070101, T(0x17C),
    0x0000FFFF, T(0x0),
    0x000100F1, T(0x104),
    0x000101FF, T(0x118),
    0x000101E5, T(0xB68),
    0x000101EC, T(0xB68),
    0x00010112, T(0x2A8),
    0x00010114, T(0x2A8),
    0x000101EE, T(0x910),
    0x0000FFFF, T(0x0),
    0x00010116, T(0x1E0),
    0x0000FFFC, T(0x1228),
    0x00010194, T(0x104),
    0x00010199, T(0x104),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    /* 4055D0: 3DNow suffix table (0f 0f xx), 0xc0 entries */
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0001017E, T(0xBB8),
    0x0001017D, T(0xBB8),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x00010180, T(0xBB8),
    0x0001017F, T(0xBB8),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x00010174, T(0x6CC),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x00010175, T(0x6CC),
    0x0000FFFF, T(0x0),
    0x0001016F, T(0x6CC),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x00010172, T(0x6CC),
    0x0000FFFF, T(0x0),
    0x00010176, T(0xBB8),
    0x0001017A, T(0xBB8),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0001017B, T(0x6CC),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0001016D, T(0x6CC),
    0x0000FFFF, T(0x0),
    0x00010170, T(0x6CC),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x00010171, T(0x6CC),
    0x0000FFFF, T(0x0),
    0x00010177, T(0x6CC),
    0x00010179, T(0x6CC),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0001017C, T(0x6CC),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0001016C, T(0x6CC),
    0x0000FFFF, T(0x0),
    0x0001016E, T(0x6CC),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x00010173, T(0x6CC),
    0x0000FFFF, T(0x0),
    0x00010178, T(0x6CC),
    0x00010188, T(0x6CC),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x000101B1, T(0xBB8),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x00010163, T(0x6CC),
    0x00010145, T(0xDAC),
    0x00010141, T(0xDC0),
    0x00010144, T(0xDAC),
    0x00010140, T(0xDD4),
    0x00010145, T(0xB04),
    0x00010141, T(0xB18),
    0x00010144, T(0xB04),
    0x00010140, T(0xB2C),
    0x00010135, T(0xDE8),
    0x00010130, T(0xDAC),
    0x0000FFFC, T(0x18F8),
    0x0000FFFF, T(0x0),
    0x00010134, T(0xDE8),
    0x0000FFFF, T(0x0),
    0x00010135, T(0xB54),
    0x0000FFFF, T(0x0),
    0x00010134, T(0xB54),
    0x0000FFFF, T(0x0),
    0x0001020B, T(0x7E4),
    0x0000FFFF, T(0x0),
    0x0001020A, T(0x7E4),
    0x0000FFFF, T(0x0),
    0x00010209, T(0x7E4),
    0x0000FFFF, T(0x0),
    0x00010208, T(0x7E4),
    0x0000FFFF, T(0x0),
    0x00010132, T(0xDE8),
    0x00010133, T(0xDAC),
    0x0000FFFC, T(0x1988),
    0x0000FFFF, T(0x0),
    0x00010131, T(0xDE8),
    0x0000FFFF, T(0x0),
    0x00010132, T(0xB54),
    0x0000FFFF, T(0x0),
    0x00010131, T(0xB54),
    0x0000FFFF, T(0x0),
    0x00010195, T(0x104),
    0x00010196, T(0x104),
    0x00010197, T(0x104),
    0x00010198, T(0x104),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0001012B, T(0xDAC),
    0x0000FFFF, T(0x0),
    0x0001012A, T(0xDAC),
    0x0000FFFF, T(0x0),
    0x0001012B, T(0xB04),
    0x0000FFFF, T(0x0),
    0x0001012A, T(0xB04),
    0x0000FFFF, T(0x0),
    0x00010067, T(0xD98),
    0x0001006E, T(0x780),
    0x00010066, T(0xD98),
    0x0001006D, T(0x780),
    0x0001013B, T(0xADC),
    0x0000FFFF, T(0x0),
    0x0001013A, T(0xADC),
    0x0000FFFF, T(0x0),
    0x00010074, T(0xBE0),
    0x00010076, T(0x99C),
    0x00010072, T(0xBCC),
    0x00010075, T(0x9B0),
    0x0001006A, T(0xBE0),
    0x00010070, T(0x99C),
    0x00010064, T(0xBCC),
    0x0001006B, T(0x9B0),
    0x00010207, T(0x438),
    0x0000FFFF, T(0x0),
    0x00010206, T(0x44C),
    0x0000FFFF, T(0x0),
    0x0001005E, T(0x438),
    0x0000FFFF, T(0x0),
    0x0001005D, T(0x44C),
    0x0000FFFF, T(0x0),
    0x00010137, T(0x9C4),
    0x0000FFFF, T(0x0),
    0x00010136, T(0x9C4),
    0x0000FFFF, T(0x0),
    0x000101F0, T(0xDAC),
    0x000101F2, T(0x794),
    0x000101EF, T(0xDAC),
    0x000101F1, T(0x7A8),
    0x000101CD, T(0xDAC),
    0x000101CE, T(0x794),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x000101C2, T(0xDAC),
    0x000101C3, T(0x794),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x00010010, T(0x7E4),
    0x0000FFFF, T(0x0),
    0x0001000F, T(0x7E4),
    0x0000FFFF, T(0x0),
    0x0001000E, T(0x7E4),
    0x0000FFFF, T(0x0),
    0x0001000D, T(0x7E4),
    0x0000FFFF, T(0x0),
    0x00010151, T(0x7E4),
    0x0000FFFF, T(0x0),
    0x00010150, T(0x7E4),
    0x0000FFFF, T(0x0),
    0x00010217, T(0x7E4),
    0x0000FFFF, T(0x0),
    0x00010216, T(0x7E4),
    0x0000FFFF, T(0x0),
    0x00010009, T(0x7E4),
    0x0001000B, T(0x794),
    0x00010008, T(0x7E4),
    0x0001000A, T(0x7A8),
    0x00010149, T(0x7E4),
    0x0001014B, T(0x794),
    0x00010148, T(0x7E4),
    0x0001014A, T(0x7A8),
    0x00010069, T(0xDD4),
    0x0001006F, T(0x794),
    0x00010065, T(0xDAC),
    0x0001006C, T(0x7A8),
    0x00010062, T(0xDAC),
    0x00010073, T(0xDAC),
    0x00010068, T(0xDAC),
    0x0000FFFF, T(0x0),
    0x000101FC, T(0x7E4),
    0x000101FE, T(0x794),
    0x000101FB, T(0x7E4),
    0x000101FD, T(0x7A8),
    0x00010126, T(0x7E4),
    0x00010128, T(0x794),
    0x00010125, T(0x7E4),
    0x00010127, T(0x7A8),
    0x0001007E, T(0x7E4),
    0x00010080, T(0x794),
    0x0001007D, T(0x7E4),
    0x0001007F, T(0x7A8),
    0x00010121, T(0x7E4),
    0x00010123, T(0x794),
    0x00010120, T(0x7E4),
    0x00010122, T(0x7A8),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x000101B8, T(0x6F4),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x000101B4, T(0x6F4),
    0x0000FFFF, T(0x0),
    0x0001013D, T(0xBB8),
    0x0001012F, T(0xDAC),
    0x0001012E, T(0xDAC),
    0x0000FFFF, T(0x0),
    0x0001019E, T(0x6E0),
    0x0001019C, T(0x7F8),
    0x0001019B, T(0x7F8),
    0x0001019D, T(0x7F8),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x000101A8, T(0x6A4),
    0x0000FFFF, T(0x0),
    0x000101A4, T(0x6A4),
    0x0000FFFF, T(0x0),
    0x000101A2, T(0x6A4),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x000101A5, T(0x6A4),
    0x0000FFFF, T(0x0),
    0x000101A3, T(0x6A4),
    0x0000FFFF, T(0x0),
    0x0001019F, T(0x6A4),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x000101A6, T(0x6B8),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x000101A0, T(0x6B8),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x000101A7, T(0x6A4),
    0x0000FFFD, T(0x1E18),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x000101A1, T(0x6A4),
    0x0000FFFD, T(0x1E38),
    0x0001012C, T(0x8AC),
    0x0001013D, T(0xDD4),
    0x0001012C, T(0x8C0),
    0x0000FFFF, T(0x0),
    0x0001013D, T(0xAF0),
    0x0001012F, T(0xB04),
    0x0001012E, T(0xB04),
    0x0000FFFF, T(0x0),
    0x00010020, T(0x104),
    0x000101E4, T(0x118),
    0x000100E3, T(0xA78),
    0x000100E2, T(0x244),
    0x0001010B, T(0xA8C),
    0x000101F6, T(0x258),
    0x0000FFFF, T(0x0),
    0x00010110, T(0x118),
    0x00010124, T(0x118),
    0x0000FFFC, T(0x1ED8),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x00010016, T(0x190),
    0x00010019, T(0x564),
    0x00010018, T(0x564),
    0x00010017, T(0x564),
    0x00010037, T(0x7E4),
    0x00010039, T(0x794),
    /* 406290: x87 reg-form table, escape 3 (>=e0) */
    0x00010036, T(0x7E4),
    0x00010038, T(0x7A8),
    0x0001003F, T(0x7E4),
    0x00010041, T(0x794),
    0x0001003E, T(0x7E4),
    0x00010040, T(0x7A8),
    0x0001003B, T(0x7E4),
    0x0001003D, T(0x794),
    0x0001003A, T(0x7E4),
    0x0001003C, T(0x7A8),
    0x00010058, T(0x7E4),
    0x0001005A, T(0x794),
    0x00010057, T(0x7E4),
    0x00010059, T(0x7A8),
    0x00010043, T(0x7E4),
    0x00010045, T(0x794),
    0x00010042, T(0x7E4),
    0x00010044, T(0x7A8),
    0x0001004B, T(0x7E4),
    0x0001004D, T(0x794),
    0x0001004A, T(0x7E4),
    0x0001004C, T(0x7A8),
    0x00010047, T(0x7E4),
    0x00010049, T(0x794),
    0x00010046, T(0x7E4),
    0x00010048, T(0x7A8),
    0x0001004F, T(0x7E4),
    0x00010051, T(0x794),
    0x0001004E, T(0x7E4),
    0x00010050, T(0x7A8),
    0x00010053, T(0x7F8),
    0x00010056, T(0x7BC),
    0x00010052, T(0x7F8),
    0x00010055, T(0x7D0),
    /* 4063A0: special group indexed by modrm byte (<8), 8 entries */
    0x0000FFFD, T(0x1F68),
    0x0000FFFD, T(0x1F88),
    0x0000FFFD, T(0x1FA8),
    0x0000FFFD, T(0x1FC8),
    0x0000FFFD, T(0x1FE8),
    0x0000FFFD, T(0x2008),
    0x0000FFFD, T(0x2028),
    /* 4063D8: x87 reg-form table, escape 7 (>=e0) */
    0x0000FFFD, T(0x2048),
    /* 4063E0: fallback entry for 0x407948 group */
    0x0000FFFD, T(0x2068),
    0x000101EB, T(0x7F8),
    0x0000FFFF, T(0x0),
    0x000101EA, T(0x7F8),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0001005C, T(0x690),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0001013E, T(0xD84),
    0x0001013D, T(0xB2C),
    0x0001012D, T(0xBCC),
    0x0000FFFF, T(0x0),
    0x00010061, T(0xDD4),
    0x00010071, T(0xDAC),
    0x00010063, T(0xDAC),
    0x0001013C, T(0xAC8),
    0x0000FFFF, T(0x0),
    0x00010138, T(0xADC),
    0x0000FFFF, T(0x0),
    0x0001011F, T(0x2E4),
    0x0000FFFF, T(0x0),
    0x0001011E, T(0x424),
    0x0000FFFF, T(0x0),
    0x00010085, T(0x258),
    0x000100BB, T(0x258),
    0x00010092, T(0x258),
    0x00010096, T(0x258),
    0x000100D4, T(0x258),
    0x000100D6, T(0x258),
    0x0001009D, T(0x258),
    0x0001009F, T(0x258),
    0x000100B1, T(0x258),
    0x0000FFFF, T(0x0),
    0x000100CF, T(0xA8C),
    0x000100D0, T(0xA8C),
    0x000100B4, T(0x26C),
    0x000100B3, T(0x2F8),
    0x000100C2, T(0xAB4),
    0x000100C1, T(0xBF4),
    0x000100A5, T(0x258),
    0x000100AB, T(0x258),
    0x000100A6, T(0x258),
    0x000100A7, T(0x258),
    0x000100AF, T(0x258),
    0x000100B0, T(0x258),
    0x000100A8, T(0x258),
    0x000100A9, T(0x258),
    0x000100AA, T(0x258),
    0x0000FFFF, T(0x0),
    0x000100AD, T(0xA8C),
    0x000100AE, T(0xA8C),
    0x0000FFFF, T(0x0),
    0x000100B1, T(0x2D0),
    0x0000FFFF, T(0x0),
    0x000100D0, T(0xB90),
    0x00010085, T(0x294),
    0x000100BB, T(0x294),
    0x00010092, T(0x294),
    0x00010096, T(0x294),
    0x000100D4, T(0x294),
    0x000100D6, T(0x294),
    0x0001009D, T(0x294),
    0x0001009F, T(0x294),
    0x000100B1, T(0x294),
    0x0000FFFF, T(0x0),
    0x000100CF, T(0xB40),
    0x000100D0, T(0xB40),
    0x000100C9, T(0x2BC),
    0x0000FFFF, T(0x0),
    0x000100C0, T(0xB7C),
    0x000100C3, T(0xBF4),
    0x000100A5, T(0x2F8),
    0x000100AB, T(0x2F8),
    0x000100A6, T(0x2F8),
    0x000100A7, T(0x2F8),
    0x000100AF, T(0x2F8),
    0x000100B0, T(0x2F8),
    0x000100A8, T(0x2F8),
    0x000100A9, T(0x2F8),
    0x000100AA, T(0x2F8),
    0x0000FFFF, T(0x0),
    0x000100AD, T(0xBF4),
    0x000100AE, T(0xBF4),
    0x00010087, T(0x2D0),
    0x000100AA, T(0x294),
    0x00010088, T(0xB90),
    0x000100AE, T(0xB40),
    /* 4066C8: x87 escape 0 reg-form */
    0x00010085, T(0x80C),
    0x000100BB, T(0x80C),
    0x00010092, T(0x820),
    0x00010096, T(0x820),
    0x000100D4, T(0x80C),
    0x000100D6, T(0x80C),
    0x0001009D, T(0x80C),
    0x0001009F, T(0x80C),
    /* 406708: x87 escape 1 reg-form (64 entries) */
    0x000100B1, T(0x820),
    0x000100B1, T(0x820),
    0x000100B1, T(0x820),
    0x000100B1, T(0x820),
    0x000100B1, T(0x820),
    0x000100B1, T(0x820),
    0x000100B1, T(0x820),
    0x000100B1, T(0x820),
    0x000100DF, T(0x820),
    0x000100DF, T(0x820),
    0x000100DF, T(0x820),
    0x000100DF, T(0x820),
    0x000100DF, T(0x820),
    0x000100DF, T(0x820),
    0x000100DF, T(0x820),
    0x000100DF, T(0x820),
    0x000100BF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x000100D1, T(0x820),
    0x000100D1, T(0x820),
    0x000100D1, T(0x820),
    0x000100D1, T(0x820),
    0x000100D1, T(0x820),
    0x000100D1, T(0x820),
    0x000100D1, T(0x820),
    0x000100D1, T(0x820),
    0x00010089, T(0x0),
    0x00010084, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x000100D8, T(0x0),
    0x000100DE, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x000100B2, T(0x0),
    0x000100B6, T(0x0),
    0x000100B5, T(0x0),
    0x000100B9, T(0x0),
    0x000100B7, T(0x0),
    0x000100B8, T(0x0),
    0x000100BA, T(0x0),
    0x0000FFFF, T(0x0),
    0x00010083, T(0x0),
    0x000100E5, T(0x0),
    0x000100C7, T(0x0),
    0x000100C4, T(0x0),
    0x000100E4, T(0x0),
    0x000100C6, T(0x0),
    0x0001009B, T(0x0),
    0x000100AC, T(0x0),
    0x000100C5, T(0x0),
    0x000100E6, T(0x0),
    0x000100CE, T(0x0),
    0x000100CD, T(0x0),
    0x000100C8, T(0x0),
    0x000100CA, T(0x0),
    0x000100CC, T(0x0),
    0x0001009A, T(0x0),
    /* 406908: x87 d9/e9 */
    0x000100DD, T(0x0),
    /* 406910: x87 escape 2 reg-form */
    0x0001008A, T(0x80C),
    0x0001008C, T(0x80C),
    0x0001008B, T(0x80C),
    0x00010091, T(0x80C),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    /* 406950: x87 escape 3 reg-form */
    0x0001008D, T(0x80C),
    0x0001008F, T(0x80C),
    0x0001008E, T(0x80C),
    0x00010090, T(0x80C),
    0x0000FFFF, T(0x0),
    0x000100DA, T(0x80C),
    0x00010094, T(0x80C),
    0x0000FFFF, T(0x0),
    0x000100A2, T(0x0),
    0x0001009C, T(0x0),
    0x000100BD, T(0x0),
    0x000100BE, T(0x0),
    0x000100CB, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    /* 4069D0: x87 escape 4 reg-form */
    0x00010085, T(0x834),
    0x000100BB, T(0x834),
    0x00010093, T(0x820),
    0x00010097, T(0x820),
    0x000100D6, T(0x834),
    0x000100D4, T(0x834),
    0x0001009F, T(0x834),
    0x0001009D, T(0x834),
    /* 406A10: x87 escape 5 reg-form */
    0x000100A3, T(0x820),
    0x000100E0, T(0x820),
    0x000100CF, T(0x820),
    0x000100D0, T(0x820),
    0x000100D9, T(0x820),
    0x000100DC, T(0x820),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    /* 406A50: x87 escape 6 reg-form */
    0x00010086, T(0x834),
    0x000100BC, T(0x834),
    0x00010098, T(0x820),
    0x0000FFFF, T(0x0),
    0x000100D7, T(0x834),
    0x000100D5, T(0x834),
    0x000100A0, T(0x834),
    0x0001009E, T(0x834),
    /* 406A90: x87 d9 de */
    0x00010099, T(0x0),
    /* 406A98: x87 escape 7 reg-form */
    0x000100A4, T(0x820),
    0x000100E1, T(0x820),
    0x000100D2, T(0x820),
    0x000100D3, T(0x820),
    0x0000FFFF, T(0x0),
    0x000100DB, T(0x80C),
    0x00010095, T(0x80C),
    0x0000FFFF, T(0x0),
    0x000100C3, T(0xCA8),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x00010021, T(0x0),
    0x00010023, T(0x0),
    0x000101F5, T(0x0),
    0x000101F9, T(0x0),
    /* 406B38: ONE-BYTE OPCODE TABLE (256 entries) */
    0x00010007, T(0x500),
    0x00010007, T(0x5A0),
    0x00010007, T(0x618),
    0x00010007, T(0x654),
    0x00010007, T(0x71C),
    0x00010007, T(0x744),
    0x000101BA, T(0x3AC),
    0x0001018D, T(0xD20),
    0x0001014F, T(0x500),
    0x0001014F, T(0x5A0),
    0x0001014F, T(0x618),
    0x0001014F, T(0x654),
    0x0001014F, T(0x71C),
    0x0001014F, T(0x744),
    0x000101BA, T(0x384),
    0x0001FFFF, T(0x0),
    0x00010006, T(0x500),
    0x00010006, T(0x5A0),
    0x00010006, T(0x618),
    0x00010006, T(0x654),
    0x00010006, T(0x71C),
    0x00010006, T(0x744),
    0x000101BA, T(0x3E8),
    0x0001018D, T(0xD5C),
    0x000101D2, T(0x500),
    0x000101D2, T(0x5A0),
    0x000101D2, T(0x618),
    0x000101D2, T(0x654),
    0x000101D2, T(0x71C),
    0x000101D2, T(0x744),
    0x000101BA, T(0x398),
    0x0001018D, T(0xD0C),
    0x0001000C, T(0x500),
    0x0001000C, T(0x5A0),
    0x0001000C, T(0x618),
    0x0001000C, T(0x654),
    0x0001000C, T(0x71C),
    0x0001000C, T(0x744),
    0x0001FFFF, T(0x0),
    0x00010079, T(0x0),
    0x000101FA, T(0x500),
    0x000101FA, T(0x5A0),
    0x000101FA, T(0x618),
    0x000101FA, T(0x654),
    0x000101FA, T(0x71C),
    0x000101FA, T(0x744),
    0x0001FFFF, T(0x0),
    0x0001007A, T(0x0),
    0x00010215, T(0x500),
    0x00010215, T(0x5A0),
    0x00010215, T(0x618),
    0x00010215, T(0x654),
    0x00010215, T(0x71C),
    0x00010215, T(0x744),
    0x0001FFFF, T(0x0),
    0x00010000, T(0x0),
    0x00010035, T(0x168),
    0x00010035, T(0x1CC),
    0x00010035, T(0x1F4),
    0x00010035, T(0x208),
    0x00010035, T(0x30C),
    0x00010035, T(0x320),
    0x0001FFFF, T(0x0),
    0x00010005, T(0x0),
    0x000100EC, T(0x67C),
    0x000100EC, T(0x67C),
    0x000100EC, T(0x67C),
    0x000100EC, T(0x67C),
    0x000100EC, T(0x67C),
    0x000100EC, T(0x67C),
    0x000100EC, T(0x67C),
    0x000100EC, T(0x67C),
    0x0001007B, T(0x67C),
    0x0001007B, T(0x67C),
    0x0001007B, T(0x67C),
    0x0001007B, T(0x67C),
    0x0001007B, T(0x67C),
    0x0001007B, T(0x67C),
    0x0001007B, T(0x67C),
    0x0001007B, T(0x67C),
    0x000101BA, T(0x230),
    0x000101BA, T(0x230),
    0x000101BA, T(0x230),
    0x000101BA, T(0x230),
    0x000101BA, T(0x230),
    0x000101BA, T(0x230),
    0x000101BA, T(0x230),
    0x000101BA, T(0x230),
    0x0001018D, T(0xA50),
    0x0001018D, T(0xA50),
    0x0001018D, T(0xA50),
    0x0001018D, T(0xA50),
    0x0001018D, T(0xA50),
    0x0001018D, T(0xA50),
    0x0001018D, T(0xA50),
    0x0001018D, T(0xA50),
    0x000101BC, T(0x0),
    0x0001018F, T(0x0),
    0x00030012, T(0x21C),
    0x00010011, T(0x604),
    0x0001FFFF, T(0x0),
    0x0001FFFF, T(0x0),
    0x0001FFFF, T(0x0),
    0x0001FFFF, T(0x0),
    0x000101BA, T(0xA0),
    0x000100EA, T(0xA28),
    0x000101BA, T(0x50),
    0x000100EA, T(0xA14),
    0x000100ED, T(0xE10),
    0x000100ED, T(0xE4C),
    0x00010153, T(0x35C),
    0x00010153, T(0x370),
    0x000A0106, T(0xDC),
    0x000A0103, T(0xDC),
    0x000A00F7, T(0xDC),
    0x000A00F6, T(0xDC),
    0x000A00FA, T(0xDC),
    0x000A0102, T(0xDC),
    0x000A00F8, T(0xDC),
    0x000A00F5, T(0xDC),
    0x000A0108, T(0xDC),
    0x000A0105, T(0xDC),
    0x000A0107, T(0xDC),
    0x000A0104, T(0xDC),
    0x000A00FE, T(0xDC),
    0x000A00FD, T(0xDC),
    0x000A00FF, T(0xDC),
    0x000A00FC, T(0xDC),
    0x0000FFFE, T(0xE78),
    0x0000FFFE, T(0xEB8),
    0x0000FFFF, T(0x0),
    0x0000FFFE, T(0xEF8),
    0x00010205, T(0x168),
    0x00010205, T(0x1CC),
    0x00010213, T(0x62C),
    0x00010213, T(0x668),
    0x00010129, T(0x898),
    0x00010129, T(0x8FC),
    0x00010129, T(0x938),
    0x00010129, T(0xA00),
    0x00010129, T(0x924),
    0x0001010D, T(0x9D8),
    0x00010129, T(0xCF8),
    0x0001018D, T(0x8D4),
    0x0000FFFD, T(0xF38),
    0x00010213, T(0x76C),
    0x00010213, T(0x76C),
    0x00010213, T(0x76C),
    0x00010213, T(0x76C),
    0x00010213, T(0x76C),
    0x00010213, T(0x76C),
    0x00010213, T(0x76C),
    0x00010078, T(0x0),
    0x0001001C, T(0x0),
    0x0010001A, T(0x28),
    0x0001020E, T(0x0),
    0x000101BE, T(0x0),
    0x00010191, T(0x0),
    0x000101CF, T(0x0),
    0x00010109, T(0x0),
    0x00010129, T(0xC44),
    0x00010129, T(0xCD0),
    0x00010129, T(0xC08),
    0x00010129, T(0xC1C),
    0x0001013F, T(0xE24),
    0x0001013F, T(0xE60),
    0x00010054, T(0x410),
    0x00010054, T(0x474),
    0x00010205, T(0x30C),
    0x00010205, T(0x320),
    0x000101F7, T(0xDFC),
    0x000101F7, T(0xE38),
    0x00010117, T(0x3FC),
    0x00010117, T(0x460),
    0x000101D3, T(0x488),
    0x000101D3, T(0x49C),
    0x00010129, T(0x94C),
    0x00010129, T(0x94C),
    0x00010129, T(0x94C),
    0x00010129, T(0x94C),
    0x00010129, T(0x94C),
    0x00010129, T(0x94C),
    0x00010129, T(0x94C),
    0x00010129, T(0x94C),
    0x00010129, T(0xA64),
    0x00010129, T(0xA64),
    0x00010129, T(0xA64),
    0x00010129, T(0xA64),
    0x00010129, T(0xA64),
    0x00010129, T(0xA64),
    0x00010129, T(0xA64),
    0x00010129, T(0xA64),
    0x0000FFFE, T(0xF68),
    0x0000FFFE, T(0xFA8),
    0x000801C8, T(0xB4),
    0x000801C8, T(0x0),
    0x0001010F, T(0xA3C),
    0x0001010C, T(0xA3C),
    0x00010129, T(0x884),
    0x00010129, T(0x8E8),
    0x00010082, T(0xC8),
    0x0001010E, T(0x0),
    0x000801C9, T(0xB4),
    0x000801C9, T(0x0),
    0x000200EE, T(0x14),
    0x000200EE, T(0x3C),
    0x000300EF, T(0x0),
    0x000900F3, T(0x0),
    0x0000FFFE, T(0xFE8),
    0x0000FFFE, T(0x1028),
    0x0000FFFE, T(0x1068),
    0x0000FFFE, T(0x10A8),
    0x00010003, T(0x8C),
    0x00010001, T(0x8C),
    0x0000FFFF, T(0x0),
    0x00010214, T(0x4B0),
    0x0000FFFE, T(0x21B0),
    0x0000FFFE, T(0x21F0),
    0x0000FFFE, T(0x2230),
    0x0000FFFE, T(0x2270),
    0x0000FFFE, T(0x22B0),
    0x0000FFFE, T(0x22F0),
    0x0000FFFE, T(0x2330),
    0x0000FFFE, T(0x2370),
    0x000C011A, T(0xDC),
    0x000C0119, T(0xDC),
    0x000C0118, T(0xDC),
    0x000D00FB, T(0xDC),
    0x000100EB, T(0xC30),
    0x000100EB, T(0xCBC),
    0x00010152, T(0x64),
    0x00010152, T(0x78),
    0x000F001A, T(0xF0),
    0x00050100, T(0xF0),
    0x00060100, T(0x28),
    0x00040100, T(0xDC),
    0x000100EB, T(0xC58),
    0x000100EB, T(0xCE4),
    0x00010152, T(0x334),
    0x00010152, T(0x348),
    0x0001FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0001FFFF, T(0x0),
    0x0001FFFF, T(0x0),
    0x001100E7, T(0x0),
    0x00010024, T(0x0),
    0x0000FFFE, T(0x10E8),
    0x0000FFFE, T(0x1128),
    0x0001001E, T(0x0),
    0x000101F3, T(0x0),
    0x0000FFFB, T(0x2800),
    0x0000FFFB, T(0x2810),
    0x0001001F, T(0x0),
    0x000101F4, T(0x0),
    0x0000FFFE, T(0x1168),
    0x0000FFFE, T(0x11A8),
    /* 407338: TWO-BYTE (0F xx) OPCODE TABLE (256 entries) */
    0x0000FFFE, T(0x11E8),
    0x0000FFFE, T(0x1238),
    0x0001010A, T(0xA00),
    0x0001011B, T(0xA00),
    0x0000FFFF, T(0x0),
    0x00020200, T(0x0),
    0x00010022, T(0x0),
    0x00070203, T(0x0),
    0x000100F0, T(0x0),
    0x0001020F, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFE, T(0x1278),
    0x000100A1, T(0x0),
    0x0000FFFE, T(0x12B8),
    0x0000FFFD, T(0x18B8),
    0x0000FFFD, T(0x18D8),
    0x0000FFFD, T(0x1908),
    0x0000FFFD, T(0x1928),
    0x0000FFFD, T(0x1948),
    0x0000FFFD, T(0x1968),
    0x0000FFFD, T(0x1998),
    0x0000FFFD, T(0x19B8),
    0x0000FFFE, T(0x19D8),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x00010129, T(0xC6C),
    0x00010129, T(0xC80),
    0x00010129, T(0x848),
    0x00010129, T(0x85C),
    0x00010129, T(0xC94),
    0x0000FFFF, T(0x0),
    0x00010129, T(0xD70),
    0x0000FFFF, T(0x0),
    0x0000FFFD, T(0x1A18),
    0x0000FFFD, T(0x1A38),
    0x0000FFFD, T(0x1A58),
    0x0000FFFD, T(0x1A78),
    0x0000FFFD, T(0x1A98),
    0x0000FFFD, T(0x1AB8),
    0x0000FFFD, T(0x1AD8),
    0x0000FFFD, T(0x1AF8),
    0x00010210, T(0x0),
    0x000101C7, T(0x0),
    0x000101C5, T(0x0),
    0x000101C6, T(0x0),
    0x00020201, T(0x0),
    0x00020202, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x00010032, T(0xA00),
    0x0001002F, T(0xA00),
    0x00010027, T(0xA00),
    0x00010026, T(0xA00),
    0x00010029, T(0xA00),
    0x0001002E, T(0xA00),
    0x00010028, T(0xA00),
    0x00010025, T(0xA00),
    0x00010034, T(0xA00),
    0x00010031, T(0xA00),
    0x00010033, T(0xA00),
    0x00010030, T(0xA00),
    0x0001002C, T(0xA00),
    0x0001002B, T(0xA00),
    0x0001002D, T(0xA00),
    0x0001002A, T(0xA00),
    0x0000FFFD, T(0x1B18),
    0x0000FFFD, T(0x1B38),
    0x0000FFFD, T(0x1B58),
    0x0000FFFD, T(0x1B78),
    0x0000FFFD, T(0x1B98),
    0x0000FFFD, T(0x1BB8),
    0x0000FFFD, T(0x1BD8),
    0x0000FFFD, T(0x1BF8),
    0x0000FFFD, T(0x1C18),
    0x0000FFFD, T(0x1C38),
    0x0000FFFD, T(0x1C58),
    0x0000FFFD, T(0x1C78),
    0x0000FFFD, T(0x1C98),
    0x0000FFFD, T(0x1CB8),
    0x0000FFFD, T(0x1CD8),
    0x0000FFFD, T(0x1CF8),
    0x000101B6, T(0x708),
    0x000101B9, T(0x708),
    0x000101B7, T(0x708),
    0x00010155, T(0x6F4),
    0x00010168, T(0x6F4),
    0x0001016A, T(0x6F4),
    0x00010169, T(0x6F4),
    0x00010156, T(0x6F4),
    0x000101B2, T(0x6F4),
    0x000101B5, T(0x6F4),
    0x000101B3, T(0x6F4),
    0x00010154, T(0x6F4),
    0x0000FFFD, T(0x1D18),
    0x0000FFFD, T(0x1D38),
    0x0001012C, T(0xBA4),
    0x0000FFFD, T(0x1D58),
    0x0000FFFD, T(0x1D78),
    0x0000FFFE, T(0x1D98),
    0x0000FFFE, T(0x1DD8),
    0x0000FFFE, T(0x1E58),
    0x00010165, T(0x6F4),
    0x00010167, T(0x6F4),
    0x00010166, T(0x6F4),
    0x00010081, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFF, T(0x0),
    0x0000FFFD, T(0x1E98),
    0x0000FFFD, T(0x1EB8),
    0x000B0106, T(0xF0),
    0x000B0103, T(0xF0),
    0x000B00F7, T(0xF0),
    0x000B00F6, T(0xF0),
    0x000B00FA, T(0xF0),
    0x000B0102, T(0xF0),
    0x000B00F8, T(0xF0),
    0x000B00F5, T(0xF0),
    0x000B0108, T(0xF0),
    0x000B0105, T(0xF0),
    0x000B0107, T(0xF0),
    0x000B0104, T(0xF0),
    0x000B00FE, T(0xF0),
    0x000B00FD, T(0xF0),
    0x000B00FF, T(0xF0),
    0x000B00FC, T(0xF0),
    0x000101E1, T(0x870),
    0x000101DE, T(0x870),
    0x000101D6, T(0x870),
    0x000101D5, T(0x870),
    0x000101D8, T(0x870),
    0x000101DD, T(0x870),
    0x000101D7, T(0x870),
    0x000101D4, T(0x870),
    0x000101E3, T(0x870),
    0x000101E0, T(0x870),
    0x000101E2, T(0x870),
    0x000101DF, T(0x870),
    0x000101DB, T(0x870),
    0x000101DA, T(0x870),
    0x000101DC, T(0x870),
    0x000101D9, T(0x870),
    0x000101BA, T(0x3C0),
    0x0001018D, T(0xD34),
    0x0001005F, T(0x0),
    0x00010016, T(0x1CC),
    0x000101E7, T(0x5B4),
    0x000101E7, T(0x5C8),
    0x00010212, T(0xA00),
    0x000100E8, T(0x5A0),
    0x000101BA, T(0x3D4),
    0x0001018D, T(0xD48),
    0x000701CC, T(0x0),
    0x00010019, T(0x5A0),
    0x000101E9, T(0x5B4),
    0x000101E9, T(0x5C8),
    0x0000FFFE, T(0x1EE8),
    0x000100EA, T(0x654),
    0x0001005B, T(0x528),
    0x0001005B, T(0x5F0),
    0x0001011C, T(0xA3C),
    0x00010018, T(0x5A0),
    0x00010111, T(0xA3C),
    0x00010113, T(0xA3C),
    0x00010146, T(0x9EC),
    0x00010146, T(0x960),
    0x00050101, T(0xF0),
    0x0000FFFF, T(0x0),
    0x0000FFFE, T(0x1F28),
    0x00010017, T(0x5A0),
    0x00010013, T(0xA00),
    0x00010014, T(0xA00),
    0x00010142, T(0x9EC),
    0x00010142, T(0x960),
    0x00010211, T(0x528),
    0x00010211, T(0x5F0),
    /* 407948: two-byte entry that selects the 0x4063a0 group */
    0x0000FFFE, T(0x2088),
    0x00010139, T(0xAA0),
    0x00010181, T(0x12C),
    0x0001016B, T(0x988),
    0x0000FFFD, T(0x20D0),
    0x0000FFFE, T(0x20F0),
    0x00010015, T(0x640),
    0x00010015, T(0x640),
    0x00010015, T(0x640),
    0x00010015, T(0x640),
    0x00010015, T(0x640),
    0x00010015, T(0x640),
    0x00010015, T(0x640),
    0x00010015, T(0x640),
    0x0000FFFF, T(0x0),
    0x000101A8, T(0x6F4),
    0x000101A5, T(0x6F4),
    0x000101A7, T(0x6F4),
    0x00010159, T(0x6F4),
    0x0001018B, T(0x6F4),
    0x0000FFFD, T(0x2130),
    0x00010187, T(0x974),
    0x000101AE, T(0x6F4),
    0x000101AF, T(0x6F4),
    0x00010186, T(0x6F4),
    0x0001015F, T(0x6F4),
    0x0001015C, T(0x6F4),
    0x0001015D, T(0x6F4),
    0x00010184, T(0x6F4),
    0x00010160, T(0x6F4),
    0x00010162, T(0x6F4),
    0x000101A4, T(0x6F4),
    0x000101A3, T(0x6F4),
    0x00010164, T(0x6F4),
    0x00010189, T(0x6F4),
    0x0001018A, T(0x6F4),
    0x0000FFFD, T(0x2150),
    0x0000FFFD, T(0x2170),
    0x000101AC, T(0x6F4),
    0x000101AD, T(0x6F4),
    0x00010185, T(0x6F4),
    0x00010193, T(0x6F4),
    0x0001015A, T(0x6F4),
    0x0001015B, T(0x6F4),
    0x00010183, T(0x6F4),
    0x000101C0, T(0x6F4),
    0x0000FFFF, T(0x0),
    0x000101A2, T(0x6F4),
    0x0001019F, T(0x6F4),
    0x000101A1, T(0x6F4),
    0x0001018C, T(0x6F4),
    0x00010182, T(0x6F4),
    0x0001019A, T(0x6F4),
    0x0000FFFD, T(0x2190),
    0x000101A9, T(0x6F4),
    0x000101B0, T(0x6F4),
    0x000101AA, T(0x6F4),
    0x000101AB, T(0x6F4),
    0x00010157, T(0x6F4),
    0x0001015E, T(0x6F4),
    0x00010158, T(0x6F4),
    0x0000FFFF, T(0x0),
};

/* ------------------------------------------------------------------------
 * Small helpers (no CRT use: this runs in a restricted context)
 * --------------------------------------------------------------------- */

static void CsZero(void *pv, ULONG cb)
{
    BYTE *pb = (BYTE *)pv;
    while (cb--) {
        *pb++ = 0;
    }
}

static void CsCopy(void *pvDst, const void *pvSrc, ULONG cb)
{
    BYTE *pbDst = (BYTE *)pvDst;
    const BYTE *pbSrc = (const BYTE *)pvSrc;
    while (cb--) {
        *pbDst++ = *pbSrc++;
    }
}

#define CsBreak()   _asm int 3

/* ------------------------------------------------------------------------
 * Byte pattern matchers (41e9bc - 41ecf4).  They look at raw instruction
 * bytes; "len" is the number of valid bytes where the original checks it.
 * --------------------------------------------------------------------- */

/* 41e9bc: RET (C3) -> 0, RET imm16 (C2) -> imm16, otherwise -1 */
static LONG MatchRet(const BYTE *pb)
{
    LONG l = -1;
    if (pb[0] == 0xc3) {
        l = 0;
    } else if (pb[0] == 0xc2) {
        l = *(const SHORT *)(pb + 1);
    }
    return l;
}

/* 41e9dd: pop ebp */
static BOOL MatchPopEbp(const BYTE *pb)
{
    return pb[0] == 0x5d;
}

/* 41e9fa: push ebp */
static BOOL MatchPushEbp(const BYTE *pb)
{
    return pb[0] == 0x55;
}

/* 41ea17: mov [esp+disp8],ebp   (89 6C 24) */
static BOOL MatchMovEspEbpStore(const BYTE *pb, ULONG len)
{
    return len >= 3 && pb[0] == 0x89 && pb[1] == 0x6c && pb[2] == 0x24;
}

/* 41ea48: lea ebp,[esp+disp8]   (8D 6C 24) */
static BOOL MatchLeaEbpEsp(const BYTE *pb, ULONG len)
{
    return len >= 3 && pb[0] == 0x8d && pb[1] == 0x6c && pb[2] == 0x24;
}

/* 41ea79: mov esp,ebp   (8B E5) */
static BOOL MatchMovEspEbp(const BYTE *pb, ULONG len)
{
    return len >= 2 && pb[0] == 0x8b && pb[1] == 0xe5;
}

/* 41eaa5: mov ebp,esp   (8B EC) */
static BOOL MatchMovEbpEsp(const BYTE *pb, ULONG len)
{
    return len >= 2 && pb[0] == 0x8b && pb[1] == 0xec;
}

/* 41ead1: sub esp,imm8   (83 EC ib) */
static BOOL MatchSubEspImm8(const BYTE *pb, ULONG *pImm, ULONG len)
{
    if (len >= 2 && pb[0] == 0x83 && pb[1] == 0xec) {
        *pImm = pb[2];
        return TRUE;
    }
    return FALSE;
}

/* 41eb13: add ebp,imm8   (83 C5 ib) */
static BOOL MatchAddEbpImm8(const BYTE *pb, ULONG *pImm, ULONG len)
{
    if (len >= 2 && pb[0] == 0x83 && pb[1] == 0xc5) {
        *pImm = pb[2];
        return TRUE;
    }
    return FALSE;
}

/* 41eb55: sub esp,imm32   (81 EC id) */
static BOOL MatchSubEspImm32(const BYTE *pb, ULONG *pImm, ULONG len)
{
    if (len >= 2 && pb[0] == 0x81 && pb[1] == 0xec) {
        *pImm = *(const ULONG *)(pb + 2);
        return TRUE;
    }
    return FALSE;
}

/* 41eb96: add esp,imm8   (83 C4 ib) */
static BOOL MatchAddEspImm8(const BYTE *pb, ULONG *pImm, ULONG len)
{
    if (len >= 2 && pb[0] == 0x83 && pb[1] == 0xc4) {
        *pImm = pb[2];
        return TRUE;
    }
    return FALSE;
}

/* 41ebd8: lea ebp,[esp+disp8] with negative disp: yields 0x100 - disp8 */
static BOOL MatchLeaEbpEspNeg(const BYTE *pb, LONG *pImm, ULONG len)
{
    if (len >= 3 && pb[0] == 0x8d && pb[1] == 0x6c && pb[2] == 0x24) {
        *pImm = 0x100 - pb[3];
        return TRUE;
    }
    return FALSE;
}

/* 41ec25: add esp,imm32   (81 C4 id) */
static BOOL MatchAddEspImm32(const BYTE *pb, ULONG *pImm, ULONG len)
{
    if (len >= 2 && pb[0] == 0x81 && pb[1] == 0xc4) {
        *pImm = *(const ULONG *)(pb + 2);
        return TRUE;
    }
    return FALSE;
}

/* 41ec66: add [eax],al   (00 00) -- i.e. executing zero filled memory */
static BOOL MatchZeroWord(const BYTE *pb, ULONG len)
{
    return len >= 2 && pb[0] == 0 && pb[1] == 0;
}

/* 41ec8b: jmp dword ptr [abs32]   (FF 25 id) */
static BOOL MatchJmpIndirectAbs(const BYTE *pb, ULONG *pTarget)
{
    if (pb[0] == 0xff && pb[1] == 0x25) {
        *pTarget = *(const ULONG *)(pb + 2);
        return TRUE;
    }
    return FALSE;
}

/* 41ecc7: call dword ptr [abs32]   (FF 15) */
static BOOL MatchCallIndirectAbs(const BYTE *pb)
{
    return pb[0] == 0xff && pb[1] == 0x15;
}

/* 41ecf4: call rel32   (E8 id).  *pTarget = absolute target */
static BOOL MatchCallRel32(const BYTE *pb, ULONG *pTarget)
{
    if (pb[0] == 0xe8) {
        *pTarget = (ULONG)pb + *(const ULONG *)(pb + 1) + 5;
        return TRUE;
    }
    return FALSE;
}

/* ------------------------------------------------------------------------
 * x86 decoder
 * --------------------------------------------------------------------- */

/* 41ed6c / 41ed94: initialise a decoder for the given CPU mode */
static void X86DecInit(X86DEC *d, ULONG mode)
{
    ULONG defAddr, defOp, altAddr, altOp;

    CsZero(d, sizeof(*d));
    d->Mode = mode;

    if (mode == X86_MODE_32) {
        defAddr = 4; defOp = 4; altOp = 2; altAddr = 2;
    } else if (mode == X86_MODE_16) {
        defAddr = 2; defOp = 2; altOp = 4; altAddr = 4;
    } else if (mode == X86_MODE_64) {
        d->Is64 = 1;
        defAddr = 8; defOp = 4; altOp = 2; altAddr = 4;
    } else {
        d->Flag0E8 = 0;
        return;
    }
    d->DefAddrSize = defAddr;
    d->DefOpSize = defOp;
    d->AltOpSize = altOp;
    d->AltAddrSize = altAddr;
    d->Flag0E8 = 0;
}

/* 41ee... accessors */
#define X86Length(d)    ((d)->Len)                  /* 41eed1 */
#define X86OpClass(d)   ((d)->OpClass)              /* 41eed5 */

/* 41f063: consume SIB/displacement for a 32-bit modrm.  FALSE on overrun. */
static BOOL X86ModRm32(X86DEC *d, BYTE modrm)
{
    ULONG len;

    if ((modrm & 7) == 4) {
        BYTE sib;

        if ((modrm & 0xc0) != 0xc0) {
            len = d->Len;
            if (len >= d->MaxLen) {
                return FALSE;
            }
            sib = *d->pCursor;
            d->pCursor++;
            d->Len = len + 1;
            if ((sib & 7) == 5 && (modrm & 0xc0) == 0) {
                d->pCursor += 4;        /* disp32 follows the SIB */
                d->Len = len + 5;
                if (d->Len > d->MaxLen) {
                    return FALSE;
                }
            }
        }
    }

    if ((modrm & 0xc0) == 0) {
        if ((modrm & 7) == 5) {         /* [disp32] */
            d->pCursor += 4;
            d->Len += 4;
            goto Check;
        }
    } else if ((modrm & 0xc0) == 0x40) {    /* disp8 */
        d->pCursor += 1;
        d->Len += 1;
        goto Check;
    } else if ((modrm & 0xc0) == 0x80) {    /* disp32 */
        d->pCursor += 4;
        d->Len += 4;
        goto Check;
    }
    return TRUE;

Check:
    return d->Len <= d->MaxLen;
}

/* 41f0fa: consume displacement for a 16-bit modrm */
static BOOL X86ModRm16(X86DEC *d, BYTE modrm)
{
    ULONG mod = modrm & 0xc0;

    if (mod == 0) {
        if ((modrm & 7) != 6) {
            return TRUE;
        }
        d->pCursor += 2;
        d->Len += 2;
    } else if (mod == 0x40) {
        d->pCursor += 1;
        d->Len += 1;
    } else if (mod == 0x80) {
        d->pCursor += 2;
        d->Len += 2;
    } else {
        return TRUE;
    }
    return d->Len <= d->MaxLen;
}

/* 41f17f: table escape -3, choose variant by mandatory prefix */
static BOOL X86SelectPrefixVariant3(X86DEC *d)
{
    const X86_OPENTRY *e = (const X86_OPENTRY *)d->pEntry->Link;

    d->pEntry = e;
    if (!d->OpOverride) {
        BYTE rep = d->RepPrefix;

        if (rep == 0xf0) {
            return FALSE;
        }
        if (rep == 0xf2) {
            d->pEntry = e + 3;
        } else if (rep == 0xf3) {
            d->pEntry = e + 1;
        } else {
            goto Done;
        }
        d->RepPrefix = 0;
    } else {
        if (d->RepPrefix != 0) {
            return FALSE;
        }
        d->pEntry = e + 2;
    }
Done:
    return d->pEntry->Id != -1;
}

/* 41f142: table escape -5, choose normal or LOCK variant */
static BOOL X86SelectPrefixVariant5(X86DEC *d)
{
    const X86_OPENTRY *e = (const X86_OPENTRY *)d->pEntry->Link;
    BYTE rep;

    d->pEntry = e;
    if (d->OpOverride) {
        return FALSE;
    }
    rep = d->RepPrefix;
    if (rep == 0xf0) {
        d->pEntry = e + 1;
        d->RepPrefix = 0;
    } else if (rep > 0xf1 && rep < 0xf4) {
        return FALSE;
    }
    return d->pEntry->Id != -1;
}

/* 41f2a7: x87 register-form entries (opcode D8-DF, modrm >= C0) */
static const X86_OPENTRY *X86X87Entry(ULONG opcode, BYTE modrm)
{
    switch (opcode & 7) {
    case 0:
        return X86VA(0x4066c8) + ((modrm >> 3) & 7);
    case 1:
        return X86VA(0x406708) + (modrm & 0x3f);
    case 2:
        if (modrm == 0xe9) {
            return X86VA(0x406908);
        }
        return X86VA(0x406910) + ((modrm >> 3) & 7);
    case 3:
        if (modrm < 0xe0 || modrm > 0xe7) {
            return X86VA(0x406950) + (((int)modrm - 0xc0) >> 3);
        }
        return X86VA(0x406290) + modrm;
    case 4:
        return X86VA(0x4069d0) + ((modrm >> 3) & 7);
    case 5:
        return X86VA(0x406a10) + ((modrm >> 3) & 7);
    case 6:
        if ((modrm & 0x38) != 0x18) {
            return X86VA(0x406a50) + ((modrm >> 3) & 7);
        }
        if (modrm == 0xd9) {
            return X86VA(0x406a90);
        }
        return NULL;
    case 7:
        if (modrm < 0xe0 || modrm > 0xe7) {
            return X86VA(0x406a98) + (((int)modrm - 0xc0) >> 3);
        }
        return X86VA(0x4063d8) + modrm;
    }
    return NULL;
}

/*
 * 41ef72: 64-bit mode only.  Instructions that default to a 64-bit operand
 * size (push/pop/call/jmp/ret/jcc...) get OpSize = 8.  FALSE if a 66 prefix
 * makes a branch invalid.
 */
static BOOL X86Apply64BitDefaults(X86DEC *d, const BYTE *code)
{
    const BYTE *pb = code + d->PrefixLen;
    ULONG op = *pb;
    ULONG b;

    if (op < 0x9e) {
        if (op < 0x9c) {
            if (op < 0x6b) {
                if (op != 0x6a) {
                    if (op == 0x0f) {
                        b = pb[1];
                        if (b < 0x80 || b > 0x8f) {
                            return TRUE;
                        }
                        goto Branch;
                    }
                    if (op < 0x50) {
                        return TRUE;
                    }
                    if (op > 0x5f && op != 0x68) {
                        return TRUE;
                    }
                }
            } else {
                if (op < 0x70) {
                    return TRUE;
                }
                if (op < 0x80) {
                    goto Branch;
                }
                if (op != 0x8f) {
                    return TRUE;
                }
            }
        }
        goto StackOp;
    }

    if (op < 0xea) {
        if (op < 0xe8) {
            if (op < 0xc2) {
                return TRUE;
            }
            if (op > 0xc3) {
                if (op < 200) {
                    return TRUE;
                }
                if (op < 0xca) {
                    goto StackOp;
                }
                if (op < 0xe0 || op > 0xe3) {
                    return TRUE;
                }
            }
        }
    } else if (op != 0xeb) {
        ULONG reg;

        if (op != 0xff) {
            return TRUE;
        }
        reg = (code[d->ModrmOff] >> 3) & 7;
        if (reg != 2 && reg != 4) {
            if (reg != 6) {
                return TRUE;
            }
            goto StackOp;
        }
    }

Branch:
    if (d->OpOverride) {
        return FALSE;
    }
    d->OpSize = 8;
    return TRUE;

StackOp:
    if (d->OpOverride) {
        return TRUE;
    }
    d->OpSize = 8;
    return TRUE;
}

/*
 * 41f3f8: decode one instruction.
 *   pc/pcHi   address of the instruction
 *   code      pointer to its bytes, len = number of bytes readable
 * Returns the instruction length, or 0 on failure (d is then partially
 * filled in, which the callers do not check).
 */
static ULONG X86Decode(X86DEC *d, ULONG pc, ULONG pcHi, const BYTE *code, ULONG len)
{
    ULONG opcode;               /* current opcode byte (param_2 low byte) */
    BYTE op;                    /* bVar10 */
    BYTE modrm;                 /* param_4 low byte once read */
    LONG hasModrm;              /* iVar8 */
    ULONG immLen;
    ULONG ok;
    const BYTE *p;
    ULONG i;

    d->Pc = pc;
    d->PcHi = pcHi;
    d->Flag0E8 = 0;
    if (pcHi != 0) {
        return 0;
    }
    d->Len = 0;
    d->PrefixLen = 0;
    d->pCursor = code;
    d->AddrSize = d->DefAddrSize;
    d->MaxLen = len;
    d->OpSize = d->DefOpSize;
    d->SegPrefix = 0;
    d->RepPrefix = 0;
    d->OpOverride = 0;
    d->AddrOverride = 0;
    d->RexPresent = 0;
    d->RexW = 0;
    d->RexR = 0;
    d->RexX = 0;
    d->RexB = 0;
    if (len == 0) {
        return 0;
    }
    modrm = 0;

    for (;;) {
        p = d->pCursor;
        op = *p;
        d->Len++;
        d->pCursor = p + 1;
        d->pEntry = X86VA(X86VA_ONEBYTE) + op;
        opcode = op;

        if (d->pEntry->Id == -1) {
            /* prefix, 0F escape or invalid */
            if (op == 0x0f) {
                if (d->MaxLen <= d->Len) {
                    return 0;
                }
                op = p[1];
                d->pCursor = p + 2;
                d->Len++;
                d->pEntry = X86VA(X86VA_TWOBYTE) + op;
                opcode = op;
                if (d->pEntry->Id == -1) {
                    return 0;
                }
                goto HaveEntry;
            }

            if (d->RexPresent) {
                return 0;
            }
            if (op < 0x66) {
                if (op < 100 && op != 0x26 && op != 0x2e && op != 0x36 && op != 0x3e) {
                    return 0;
                }
                if (d->SegPrefix) {
                    return 0;
                }
                d->SegPrefix = op;
            } else if (op == 0x66) {
                if (d->OpOverride) {
                    return 0;
                }
                d->OpOverride = 1;
                d->OpSize = d->AltOpSize;
            } else if (op == 0x67) {
                if (d->AddrOverride) {
                    return 0;
                }
                d->AddrOverride = 1;
                d->AddrSize = d->AltAddrSize;
            } else {
                if (op != 0xf0) {
                    if (op < 0xf2 || op > 0xf3) {
                        return 0;
                    }
                }
                if (d->RepPrefix) {
                    return 0;
                }
                d->RepPrefix = op;
            }
        } else {
            /* 64-bit mode: 40-4F are REX prefixes */
            if (d->Mode == X86_MODE_64 && (op & 0xf0) == 0x40) {
                if (d->RexPresent) {
                    return 0;
                }
                d->RexR = (op >> 2) & 1;
                d->RexPresent = 1;
                d->RexW = (op >> 3) & 1;
                d->RexX = (op >> 1) & 1;
                d->RexB = op & 1;
                if (d->RexW) {
                    d->OpSize = 8;
                }
            } else {
                goto HaveEntry;
            }
        }

        d->PrefixLen = d->Len;
        if (d->MaxLen <= d->Len) {
            return 0;
        }
        continue;

HaveEntry:
        break;
    }

    /* variant escapes resolved by prefixes */
    if (d->pEntry->Id == -3) {
        if (!X86SelectPrefixVariant3(d)) {
            return 0;
        }
        op = (BYTE)opcode;
    } else if (d->pEntry->Id == -5) {
        if (!X86SelectPrefixVariant5(d)) {
            return 0;
        }
        op = (BYTE)opcode;
    }

    if (d->pEntry->Id == -2 || d->pEntry->Id == -4) {
        hasModrm = 1;
    } else {
        hasModrm = ((const X86_OPINFO *)d->pEntry->Link)->ModRm;
    }

    if (hasModrm != 0) {
        ULONG off = d->Len;

        d->ModrmOff = off;
        if (d->MaxLen <= off) {
            return 0;
        }
        modrm = *d->pCursor;
        d->pCursor++;
        d->Len = off + 1;
        if (d->AddrSize == 2) {
            ok = X86ModRm16(d, modrm);
        } else {
            ok = X86ModRm32(d, modrm);
        }
        if (!ok) {
            return 0;
        }
        d->ModrmLen = d->Len - d->ModrmOff;
        op = (BYTE)opcode;
    }

    if (d->pEntry->Id == -2) {
        const X86_OPENTRY *e = d->pEntry;

        if (e == X86VA(X86VA_3DNOW_ENTRY)) {
            /* 0F 0F modrm [disp] suffix: the suffix byte selects the entry */
            if (d->MaxLen <= d->Len) {
                return 0;
            }
            op = *d->pCursor;
            opcode = op;
            d->pCursor++;
            d->Len++;
            if (op > 0xbf) {
                return 0;
            }
            d->pEntry = X86VA(X86VA_3DNOW) + op;
        } else if (e == X86VA(X86VA_GROUP8_ENTRY)) {
            if (d->MaxLen <= d->Len) {
                return 0;
            }
            op = *d->pCursor;
            if (op < 8) {
                d->pCursor++;
                opcode = op;
                d->Len++;
                d->pEntry = X86VA(X86VA_GROUP8) + op;
            } else {
                d->pEntry = X86VA(X86VA_GROUP8_ELSE);
            }
        } else {
            if ((op & 0xf8) != 0xd8 || (modrm & 0xc0) != 0xc0) {
                /* group: select by modrm.reg */
                d->pEntry = (const X86_OPENTRY *)e->Link + ((modrm >> 3) & 7);
            } else {
                /* x87 register form */
                d->pEntry = X86X87Entry(opcode, modrm);
                if (d->pEntry == NULL) {
                    return 0;
                }
            }
        }

        if (d->pEntry->Id == -3) {
            if (!X86SelectPrefixVariant3(d)) {
                return 0;
            }
        } else if (d->pEntry->Id == -5) {
            if (!X86SelectPrefixVariant5(d)) {
                return 0;
            }
        }

        if (d->pEntry->Id == -4) {
            goto ModEscape;
        }
        goto Resolved;
    } else if (d->pEntry->Id == -4) {
        const X86_OPENTRY *t;

ModEscape:
        t = (const X86_OPENTRY *)d->pEntry->Link;
        d->pEntry = t;
        if ((modrm & 0xc0) == 0xc0) {
            d->pEntry = t + 1;
        }

Resolved:
        if (d->pEntry->Id == -1) {
            return 0;
        }
        hasModrm = ((const X86_OPINFO *)d->pEntry->Link)->ModRm;
    }

    if (d->Mode == X86_MODE_64 && !X86Apply64BitDefaults(d, code)) {
        return 0;
    }

    d->OpClass = (ULONG)(LONG)d->pEntry->Class;

    if (hasModrm == 2) {
        if ((modrm & 0xc0) == 0xc0) {       /* memory operand required */
            return 0;
        }
    } else if (hasModrm == 3 && (modrm & 0xc0) != 0xc0) {   /* register required */
        return 0;
    }

    /* immediate */
    d->ImmOff = d->Len;
    immLen = 0;
    switch (((const X86_OPINFO *)d->pEntry->Link)->ImmKind) {
    case 0:
        immLen = 0;
        break;
    case 1:     /* far pointer */
        if (d->Mode == X86_MODE_64 || d->OpSize == 4) {
            immLen = 6;
        } else {
            immLen = 4;
        }
        break;
    case 2:
    case 8:     /* imm8 */
        immLen = 1;
        break;
    case 3:     /* imm8, but AAM/AAD with imm != 10 decode differently */
        immLen = 1;
        if (d->MaxLen <= d->ImmOff) {
            return 0;
        }
        if (code[d->ImmOff] != 0x0a) {
            d->pEntry = X86VA(X86VA_AAMAAD) + (opcode & 0xff);
        }
        break;
    case 4:     /* operand size */
        immLen = d->OpSize;
        break;
    case 5:     /* 2 or 4 */
        immLen = (d->OpSize != 2) ? 4 : 2;
        break;
    case 7:
        immLen = 3;
        break;
    case 9:
        if (d->Mode == X86_MODE_64 || d->OpSize == 4) {
            immLen = 4;
        } else {
            immLen = 2;
        }
        break;
    case 6:
        immLen = 2;
        break;
    case 10:    /* address size */
        immLen = d->AddrSize;
        break;
    }

    d->Len += immLen;
    if (d->MaxLen < d->Len || d->Len > 0xf) {
        return 0;
    }

    for (i = 0; i < d->Len; i++) {
        d->Bytes[i] = code[i];
    }
    return d->Len;
}

/* 41f1cd: map the table's mnemonic id onto the real one for operand-size
 * dependent instructions (pusha/popa/cbw/cwd/pushf/popf/iret/jcxz) */
static LONG X86MnemonicFixup(X86DEC *d, LONG id)
{
    BYTE c = d->Bytes[d->PrefixLen];

    if (d->OpSize == 8) {
        if (c == 0x0f) {
            goto Done;
        }
        if (c == 0x63) {
            id = 0x143;
        } else if (c == 0x98) {
            id = 0x1d;
        } else if (c == 0x99) {
            id = 0x60;
        } else if (c == 0x9c) {
            id = 0x1bf;
        } else if (c == 0x9d) {
            id = 0x192;
        } else if (c == 0xcf) {
            id = 0xf4;
        }
    } else if (d->OpSize == 2) {
        if (c == 0x60) {
            id = 0x1bb;
        } else if (c == 0x61) {
            id = 0x18e;
        } else if (c == 0x98) {
            id = 0x1b;
        } else if (c == 0x99) {
            id = 0x77;
        } else if (c == 0x9c) {
            id = 0x1bd;
        } else if (c == 0x9d) {
            id = 0x190;
        } else if (c == 0xcf) {
            id = 0xf2;
        }
    }
Done:
    if (d->AddrSize == 2 && c == 0xe3) {
        id = 0xf9;
    }
    return id;
}

/* 41f8b7: mnemonic id of the last decoded instruction, -1 if none */
static LONG X86Mnemonic(X86DEC *d)
{
    if (d->pEntry == NULL) {
        return -1;
    }
    return X86MnemonicFixup(d, (LONG)d->pEntry->Id);
}

/*
 * 41edf5: target of a relative branch of the decoded instruction (64 bit
 * result as in the original; the walker uses the low 32 bits).  0 if the
 * class has no static target.
 */
static ULONGLONG X86BranchTarget(const X86DEC *d, int fWant)
{
    ULONG lo, hi, pcLo, sum;
    LONG disp;

    if (fWant != 1) {
        return 0;
    }

    switch (d->OpClass) {
    case 4:
    case 10:
    case 12:
    case 13:
        disp = (LONG)(signed char)d->Bytes[d->ImmOff];
        break;

    case 5:
    case 11:
    case 15:
        if (d->OpSize == 2) {
            disp = (LONG)*(const SHORT *)&d->Bytes[d->ImmOff];
        } else {
            disp = *(const LONG *)&d->Bytes[d->ImmOff];
        }
        break;

    case 6:
    case 16:
        lo = *(const ULONG *)&d->Bytes[d->ImmOff];
        return (ULONGLONG)lo;

    default:
        return 0;
    }

    pcLo = d->Pc;
    sum = d->Len + (ULONG)disp;
    lo = sum + pcLo;
    hi = (ULONG)(disp >> 31) + (ULONG)(sum < d->Len) + d->PcHi + (ULONG)(lo < sum);
    if (d->OpSize == 2) {
        lo &= 0xffff;
        hi = 0;
    } else if (d->OpSize == 4) {
        hi = 0;
    }
    if (d->Mode == X86_MODE_16) {
        lo = (pcLo & 0xffff0000) | (lo & 0xffff);
        hi = 0;
    }
    return ((ULONGLONG)hi << 32) | lo;
}

/* 41eedc: 16-bit "jmp cs:[disp16+reg]" table address, 0 if not that form */
static ULONG X86JmpTable16(const X86DEC *d)
{
    if (d->SegPrefix == 0x2e) {
        const BYTE *m = &d->Bytes[d->ModrmOff];

        if ((m[0] & 0xc0) == 0x80) {
            return (ULONG)*(const USHORT *)(m + 1) | (d->Pc & 0xffff0000);
        }
    }
    return 0;
}

/* 41ef0e: 32-bit "jmp [disp32+reg*scale]" table address, 0 if not that form */
static ULONGLONG X86JmpTable32(const X86DEC *d)
{
    const BYTE *m = &d->Bytes[d->ModrmOff];
    BYTE modrm = m[0];
    const ULONG *pDisp = (const ULONG *)(m + 1);
    ULONG lo, hi, t;

    if ((modrm & 7) == 4) {
        pDisp = (const ULONG *)(m + 2);
        if ((modrm & 0xc0) == 0) {
            if ((m[1] & 7) == 5) {      /* SIB with no base: [index*s + disp32] */
                return (ULONGLONG)*pDisp;
            }
            return 0;
        }
    }
    if ((modrm & 0xc0) == 0x80) {
        lo = *pDisp;
        hi = 0;
        if (d->Mode == X86_MODE_64) {
            t = d->Len + d->Pc;
            hi = (ULONG)((LONG)lo >> 31);
            hi = d->PcHi + (ULONG)(t < d->Len) + hi + (ULONG)(t + lo < t);
            lo = t + lo;
            if (d->OpSize == 4) {
                hi = 0;
            }
        }
        return ((ULONGLONG)hi << 32) | lo;
    }
    return 0;
}

/* 41f3da: static target of an indirect jmp through a jump table */
static ULONGLONG X86IndirectJmpTarget(const X86DEC *d)
{
    if (d->OpClass != X86CLASS_JMP_IND) {
        return 0;
    }
    if (d->AddrSize == 2) {
        return (ULONGLONG)X86JmpTable16(d);
    }
    return X86JmpTable32(d);
}

/* ------------------------------------------------------------------------
 * Containers and pool allocators (41e766 - 41e920)
 * --------------------------------------------------------------------- */

/* The free lists are global in the original (shared by all contexts) */
static ULONG g_cPoolAllocs;             /* 4565ec */
static CSAPI_NODE *g_pFreeNodes;        /* 4565f0 */
static CSAPI_STACK *g_pFreeStacks;      /* 4565f4 */
static CSAPI_TAGSET *g_pFreeSets;       /* 4565f8 */

/* 41e766: append; FALSE if full */
static BOOL StkPush(CSAPI_STACK *s, ULONG v)
{
    if (s->pWrite == &s->Data[CS_STACK_ENTRIES]) {
        return FALSE;
    }
    *s->pWrite = v;
    s->pWrite++;
    return TRUE;
}

/* 41e789: read the head without removing it */
static BOOL StkPeek(CSAPI_STACK *s, ULONG *pv)
{
    if (s->pRead < s->pWrite) {
        *pv = *s->pRead;
        return TRUE;
    }
    return FALSE;
}

/* 41e7a5: drop the head */
static BOOL StkPop(CSAPI_STACK *s)
{
    if (s->pRead < s->pWrite) {
        s->pRead++;
        return TRUE;
    }
    return FALSE;
}

/* 41e7b9: zero when empty (the value is (read - write) / 4, i.e. negative
 * when elements remain; callers only test it against zero) */
static LONG StkCount(CSAPI_STACK *s)
{
    return ((LONG)s->pRead - (LONG)s->pWrite) >> 2;
}

/* 41e7c3: clear a tag table if it was used */
static void TagClear(CSAPI_TAGSET *t)
{
    ULONG i;

    if (t->Count != 0) {
        for (i = 0; i < CS_TAG_ENTRIES; i++) {
            t->Tag[i] = 0;
        }
        t->Count = 0;
    }
}

/* 41e7df */
static ULONG TagGet(CSAPI_TAGSET *t, ULONG key)
{
    return t->Tag[key & CS_TAG_MASK];
}

/* 41e7f2 */
static void TagSet(CSAPI_TAGSET *t, ULONG key, ULONG value)
{
    t->Tag[key & CS_TAG_MASK] = value;
    t->Count++;
}

/* 41e80e: reset the arena and the global free lists */
static void PoolInit(CSAPI_POOL *pool)
{
    pool->pNext = pool->Arena;
    g_pFreeStacks = NULL;
    g_pFreeSets = NULL;
    g_pFreeNodes = NULL;
    g_cPoolAllocs = 0;
}

/* 41e82a: bump allocate.  On exhaustion the original executes int3 and
 * returns NULL. */
static PVOID PoolAlloc(CSAPI_POOL *pool, ULONG cb)
{
    BYTE *pNext = pool->pNext + cb;

    if (pNext > pool->Arena + CS_POOL_SIZE) {
        CsBreak();
        return NULL;
    }
    pool->pNext = pNext;
    g_cPoolAllocs++;
    return pNext - cb;
}

/* 41e855 */
static CSAPI_STACK *StkAlloc(CSAPI_POOL *pool)
{
    CSAPI_STACK *s;

    if (g_pFreeStacks == NULL) {
        s = (CSAPI_STACK *)PoolAlloc(pool, sizeof(CSAPI_STACK));
    } else {
        s = g_pFreeStacks;
        g_pFreeStacks = s->Link;
    }
    s->pRead = s->Data;
    s->pWrite = s->Data;
    return s;
}

/* 41e87c */
static CSAPI_TAGSET *SetAlloc(CSAPI_POOL *pool)
{
    CSAPI_TAGSET *t;

    if (g_pFreeSets == NULL) {
        t = (CSAPI_TAGSET *)PoolAlloc(pool, sizeof(CSAPI_TAGSET));
    } else {
        t = g_pFreeSets;
        g_pFreeSets = *(CSAPI_TAGSET **)t;
    }
    TagClear(t);
    return t;
}

/* 41e8a8 */
static CSAPI_NODE *NodeAlloc(CSAPI_POOL *pool)
{
    CSAPI_NODE *n;
    ULONG i;

    if (g_pFreeNodes == NULL) {
        n = (CSAPI_NODE *)PoolAlloc(pool, sizeof(CSAPI_NODE));
    } else {
        n = g_pFreeNodes;
        g_pFreeNodes = n->Link;
    }
    for (i = 0; i < sizeof(CSAPI_NODE) / 4; i++) {
        ((ULONG *)n)[i] = 0;
    }
    return n;
}

/* 41e8d3 */
static void StkFree(CSAPI_STACK *s)
{
    s->Link = g_pFreeStacks;
    g_pFreeStacks = s;
}

/* 41e8ea */
static void SetFree(CSAPI_TAGSET *t)
{
    *(CSAPI_TAGSET **)t = g_pFreeSets;
    g_pFreeSets = t;
}

/* 41e901 */
static void NodeFree(CSAPI_NODE *n)
{
    n->Link = g_pFreeNodes;
    g_pFreeNodes = n;
}

/* ------------------------------------------------------------------------
 * Image set (41e918 - 41e959)
 * --------------------------------------------------------------------- */

/* 41e959: base of the image containing pc, or 0 */
static ULONG ImageSetFind(const CSAPI_IMAGESET *set, ULONG pc)
{
    ULONG i = set->Count;
    const CSAPI_IMAGERANGE *r = set->Range;

    for (;;) {
        if (i == 0) {
            return 0;
        }
        i--;
        if (r->Base <= pc && pc < r->End) {
            break;
        }
        r++;
    }
    return r->Base;
}

/* 41e920: add a range; FALSE (after int3) if the table is full */
static BOOL ImageSetAdd(CSAPI_IMAGESET *set, ULONG base, ULONG size, char fAdd)
{
    if (fAdd) {
        ULONG n = set->Count;

        if (n == CS_MAX_IMAGES) {
            CsBreak();
            return FALSE;
        }
        set->Count = n + 1;
        set->Range[n].Base = base;
        set->Range[n].End = base + size;
    }
    return TRUE;
}

/* ------------------------------------------------------------------------
 * Caches (41d90e, 41d969)
 * --------------------------------------------------------------------- */

/* 41d90e: store 'size' bytes under 'key' in cache idx */
static PVOID CacheStore(CSAPI_CONTEXT *c, ULONG key, const void *src, ULONG size, ULONG idx)
{
    BYTE *dst = c->pCacheData[idx] + (key & CS_TAG_MASK) * size;

    CsCopy(dst, src, size);
    TagSet(&c->Tags[idx], key, key);
    return dst;
}

/* 41d969: NULL if key is not in cache idx */
static PVOID CacheLookup(CSAPI_CONTEXT *c, ULONG key, ULONG idx)
{
    if (TagGet(&c->Tags[idx], key) == key) {
        return c->pCacheData[idx] + (key & CS_TAG_MASK) * g_CacheEntrySize[idx];
    }
    return NULL;
}

/* ------------------------------------------------------------------------
 * Decoding helpers
 * --------------------------------------------------------------------- */

/* 41d9b0: number of bytes that may be read at addr (16 or 0) */
static USHORT CodeBytesValid(ULONG addr)
{
    if (!MmIsAddressValid((PVOID)addr) || !MmIsAddressValid((PVOID)(addr + 0x10))) {
        return 0;
    }
    return 0x10;
}

/* 41e986: decode pc into the context's decoder unless it is already there */
static X86DEC *DecodeCached(CSAPI_CONTEXT *c, ULONG pc, ULONG len)
{
    if (pc != c->LastDecodedPc) {
        X86Decode(c->pDecoder, pc, 0, (const BYTE *)pc, len);
        c->LastDecodedPc = pc;
    }
    return c->pDecoder;
}

/* 41d9de: decoder holding the instruction at pc, NULL if pc is unreadable.
 * Note: a decode failure is not reported (as in the original). */
static X86DEC *DecodeAt(CSAPI_CONTEXT *c, ULONG pc)
{
    USHORT len = CodeBytesValid(pc);

    if (len == 0) {
        return NULL;
    }
    return DecodeCached(c, pc, len);
}

/* 41ddbe: pc is inside a registered image and readable */
static BOOL PcIsCode(CSAPI_CONTEXT *c, ULONG pc)
{
    if (ImageSetFind(c->pImageSet, pc) == 0) {
        return FALSE;
    }
    return MmIsAddressValid((PVOID)pc) != 0;
}

/*
 * 41da59: successors of the instruction at pc (control flow edges).
 *   out[0] fall-through, out[1] branch/call target, out[2] unused
 */
static void Successors(CSAPI_CONTEXT *c, ULONG pc, ULONG out[3])
{
    X86DEC *d;
    LONG cls;
    ULONGLONG t;

    out[0] = 0;
    out[1] = 0;
    out[2] = 0;

    d = DecodeAt(c, pc);
    if (d == NULL) {
        return;
    }

    cls = (LONG)X86OpClass(d);

    if (!((cls >= 4 && cls <= 6) || cls == 8) && *(const BYTE *)pc != 0xcc) {
        out[0] = pc + X86Length(d);
    }

    if ((cls > 3 && cls < 7) || (cls > 9 && cls < 0xe)) {
        t = X86BranchTarget(d, 1);
        if (t != 0) {
            out[1] = (ULONG)t;
        }
    }

    if (cls == 7) {
        t = X86IndirectJmpTarget(d);
        if (t == 0) {
            /* The original probes for "jmp [abs32]" here but writes the
             * result into its own argument slot, i.e. it is discarded. */
            ULONG discard;
            MatchJmpIndirectAbs((const BYTE *)pc, &discard);
        } else {
            out[1] = (ULONG)t;
        }
        out[2] = 0;
    }
}

/* ------------------------------------------------------------------------
 * Breadth first searches
 * --------------------------------------------------------------------- */

#define CS_MAX_SCAN         0x1389      /* instruction budget per search */

static void AnalyseFunction(CSAPI_CONTEXT *c, ULONG pc, CSAPI_FPO *pFpo);

/*
 * 41db03: can 'target' be reached from 'start'?  Result cached in cache 1
 * keyed by target.
 */
static BOOL SearchReach(CSAPI_CONTEXT *c, ULONG start, ULONG target)
{
    CSAPI_POOL *pool = &c->Pool;
    CSAPI_TAGSET *visited = SetAlloc(pool);
    CSAPI_STACK *q = StkAlloc(pool);
    ULONG iter = 0;
    ULONG pc, succ[3];
    BOOL found = FALSE;
    int i;

    StkPush(q, start);
    for (;;) {
        for (;;) {
            if (StkCount(q) == 0) {
                goto Done;
            }
            StkPeek(q, &pc);
            StkPop(q);
            if (pc != TagGet(visited, pc)) {
                break;
            }
        }
        TagSet(visited, pc, pc);
        if (pc == target) {
            found = TRUE;
            goto Done;
        }
        if (DecodeAt(c, pc) == NULL) {
            continue;
        }
        Successors(c, pc, succ);
        for (i = 0; i < 3; i++) {
            if (succ[i] != 0) {
                StkPush(q, succ[i]);
            }
        }
        if (++iter >= CS_MAX_SCAN) {
            break;
        }
    }

Done:
    c->TmpReach.Start = start;
    c->TmpReach.Found = found;      /* original stores the byte only */
    CacheStore(c, target, &c->TmpReach, sizeof(CSAPI_REACH), CS_CACHE_REACH);
    StkFree(q);
    SetFree(visited);
    return found;
}

/* 41dc0d: cached front end of SearchReach */
static BOOL Reachable(CSAPI_CONTEXT *c, ULONG start, ULONG pc)
{
    CSAPI_REACH *r = (CSAPI_REACH *)CacheLookup(c, pc, CS_CACHE_REACH);

    if (r != NULL) {
        if (start == r->Start) {
            return (BYTE)r->Found;
        }
        if ((BYTE)r->Found == 1) {
            return FALSE;
        }
    }
    return SearchReach(c, start, pc);
}

/*
 * 41dc47: from 'start', follow control flow until a RET.  Returns 1 if none
 * was found, else flags describing the path: bit 1 = the instruction before
 * the RET was a push (thunk), bit 3 = a call was crossed.  *ppRet receives
 * the address of the RET.
 */
static ULONG SearchRet(CSAPI_CONTEXT *c, ULONG start, ULONG *ppRet)
{
    CSAPI_POOL *pool = &c->Pool;
    CSAPI_TAGSET *visited;
    CSAPI_STACK *qPc;
    CSAPI_STACK *qFlags;
    ULONG iter = 0;
    ULONG pc, flags, result, succ[3];
    X86DEC *d;
    int i;

    *ppRet = 0;
    visited = SetAlloc(pool);
    qPc = StkAlloc(pool);
    qFlags = StkAlloc(pool);

    StkPush(qPc, start);
    StkPush(qFlags, 0);

    for (;;) {
        for (;;) {
            for (;;) {
                if (StkCount(qPc) == 0) {
                    result = 1;
                    goto Done;
                }
                pc = 0;
                flags = 0;
                StkPeek(qPc, &pc);
                StkPop(qPc);
                StkPeek(qFlags, &flags);
                StkPop(qFlags);
                if (pc != TagGet(visited, pc)) {
                    break;
                }
            }
            TagSet(visited, pc, pc);
            d = DecodeAt(c, pc);
            if (d != NULL) {
                break;
            }
        }

        if (X86Mnemonic(d) == X86MN_RET) {
            *ppRet = pc;
            result = flags;
            goto Done;
        }
        if (X86Mnemonic(d) == X86MN_PUSH) {
            flags |= 2;
        } else {
            flags &= ~2UL;
        }
        if (X86Mnemonic(d) == X86MN_CALL) {
            flags |= 8;
        }

        Successors(c, pc, succ);
        for (i = 0; i < 3; i++) {
            if (succ[i] != 0) {
                StkPush(qPc, succ[i]);
                StkPush(qFlags, flags);
            }
        }
        if (++iter >= CS_MAX_SCAN) {
            result = 1;
            goto Done;
        }
    }

Done:
    SetFree(visited);
    StkFree(qPc);
    StkFree(qFlags);
    return result;
}

/*
 * 41dee0: interpret the instruction at node->Pc and update the node's
 * FPO state (stack depth tracking, prologue/epilogue state, ...).
 */
static void ScanInstruction(CSAPI_CONTEXT *c, CSAPI_NODE *node)
{
    CSAPI_FPO *f = &node->Fpo;
    const BYTE *pc = (const BYTE *)node->Pc;
    X86DEC *d;
    ULONG len;
    LONG mn;
    ULONG imm;
    LONG limm;
    const BYTE *next;
    const BYTE *target;
    ULONG r;
    ULONG oldFlags;

    d = DecodeAt(c, (ULONG)pc);
    if (d == NULL) {
        return;
    }
    len = X86Length(d);
    next = pc + len;
    mn = X86Mnemonic(d);

    if (mn > 0x14d) {
        if (mn == X86MN_POP) {
            if (MatchPopEbp(pc) &&
                (f->EspAdjust >= 0 || f->Anomalies != f->Nops)) {
                LONG saved = f->EspAdjust;

                if ((f->Flags & FPO_PHASE_MASK) == FPO_PHASE_MOVESP) {
                    f->Flags = (f->Flags & 0xfffcffff) | FPO_PHASE_DONE;
                }
                f->Bits24 |= 1;                 /* FPO_EBP_SAVED */
                f->EspAdjust = 0;
                f->SaveSlot = saved;
            }
            f->EspAdjust += 4;
            return;
        }
        if (mn == X86MN_PUSH) {
            if (MatchPushEbp(pc) && (f->Flags & FPO_PHASE_MASK) == FPO_PHASE_NONE) {
                f->Flags = (f->Flags & 0xfff9ffff) | FPO_PHASE_PUSH;
            }
            f->EspAdjust -= 4;
            return;
        }
        if (mn == X86MN_RET) {
            LONG l = MatchRet(pc);

            f->Bits16 &= ~0x10;                 /* clear FPO_SEARCHING */
            f->RetAdjust = l + 4;
            return;
        }
        if (mn != X86MN_SUB) {
            return;
        }
        imm = 0;
        if (!MatchSubEspImm8(pc, &imm, len)) {
            MatchSubEspImm32(pc, &imm, len);
        }
        f->EspAdjust -= (LONG)imm;
        return;
    }

    if (mn == X86MN_NOP) {
        f->Nops++;
        return;
    }

    if (mn == X86MN_ADD) {
        imm = 0;
        if (!MatchAddEspImm8(pc, &imm, len) && !MatchAddEspImm32(pc, &imm, len)) {
            if (!MatchZeroWord(pc, len)) {
                if (MatchAddEbpImm8(pc, &imm, len)) {
                    f->EbpAdjust += (LONG)imm;
                    imm = 0;
                }
            } else {
                f->Anomalies++;
            }
        }
        f->EspAdjust += (LONG)imm;
        return;
    }

    if (mn != X86MN_CALL) {
        if (mn == X86MN_LEA) {
            if (!MatchLeaEbpEsp(pc, len)) {
                if (!MatchLeaEbpEspNeg(pc, &limm, len)) {
                    goto MovPatterns;
                }
                f->EbpAdjust -= limm;
            }
            f->Flags |= FPO_EBP_SET;
            if ((f->Flags & FPO_PHASE_MASK) == FPO_PHASE_PUSH) {
                f->Flags = (f->Flags & 0xfffaffff) | FPO_PHASE_MOVEBP;
            }
        } else if (mn == X86MN_LEAVE) {
            if ((f->Flags & FPO_PHASE_MASK) == FPO_PHASE_MOVEBP) {
                f->Flags = (f->Flags & 0xfffcffff) | FPO_PHASE_DONE;
            }
            f->Flags |= FPO_ESP_FROM_EBP | FPO_EBP_SAVED;
            f->SaveSlot = 0;
            f->EspAdjust = 4;
            return;
        } else if (mn != X86MN_MOV) {
            return;
        }

MovPatterns:
        if (MatchMovEspEbp(pc, len)) {
            ULONG fl;

            f->Flags |= FPO_ESP_FROM_EBP;
            fl = f->Flags;
            f->SaveSlot = 0;
            f->EspAdjust = 0;
            if ((fl & FPO_PHASE_MASK) != FPO_PHASE_MOVEBP) {
                return;
            }
            fl = (fl & 0xfffbffff) | FPO_PHASE_MOVESP;
            f->Flags = fl;
        } else if (MatchMovEbpEsp(pc, len)) {
            f->Flags |= FPO_EBP_SET;
            if ((f->Flags & FPO_PHASE_MASK) != FPO_PHASE_PUSH) {
                return;
            }
            f->Flags = (f->Flags & 0xfffaffff) | FPO_PHASE_MOVEBP;
        } else if (MatchMovEspEbpStore(pc, len)) {
            if ((f->Flags & FPO_PHASE_MASK) != FPO_PHASE_NONE) {
                return;
            }
            f->Flags = (f->Flags & 0xfff9ffff) | FPO_PHASE_PUSH;
        }
        return;
    }

    /* CALL */
    if (X86OpClass(d) == X86CLASS_CALL_REL) {
        target = next + *(const LONG *)(pc + 1);
    } else if (X86OpClass(d) == X86CLASS_CALL_IND) {
        target = NULL;
    } else {
        goto Unknown;
    }

    if (target != NULL) {
        ULONG retAt;

        r = SearchRet(c, (ULONG)target, &retAt);
        if (r == 0 || r == 8) {
            /* callee returns normally: account for its RET imm16 */
            imm = (ULONG)MatchRet((const BYTE *)retAt);
            f->EspAdjust += (LONG)imm;
            return;
        }
        if (r == 2) {
            /* callee is a "push x / ret" thunk: analyse what it jumps to */
            oldFlags = f->Flags;
            f->EspAdjust -= 4;
            AnalyseFunction(c, (ULONG)target, f);
            f->EspAdjust += f->RetAdjust;
            f->RetAdjust = 0;
            f->Flags = ((f->Flags & ~FPO_PATH_MASK) | (oldFlags & FPO_PATH_MASK))
                       | FPO_CALLEE_KNOWN | FPO_SEARCHING;
            return;
        }
    }

Unknown:
    f->Anomalies++;
}

/*
 * 41e262: compute the FPO record for the function containing pc by a
 * breadth first scan of the code starting at pc.  pFpo is the initial state
 * and receives the result.  The scan stops when a RET resolves the record,
 * or after 5000 instructions.  Successors that did not change the anomaly
 * counter are expanded before those that did (two alternating queues).
 */
static void AnalyseFunction(CSAPI_CONTEXT *c, ULONG pc, CSAPI_FPO *pFpo)
{
    CSAPI_POOL *pool = &c->Pool;
    CSAPI_TAGSET *visited = SetAlloc(pool);
    CSAPI_STACK *qCur = StkAlloc(pool);
    CSAPI_STACK *qNext = StkAlloc(pool);
    CSAPI_STACK *qTmp;
    CSAPI_NODE *node;
    CSAPI_NODE *n2;
    ULONG iter = 0;
    ULONG anomalies;
    ULONG path;
    ULONG succ[3];
    ULONG v;
    BOOL fNodeFreed = FALSE;
    int i;

    node = NodeAlloc(pool);
    node->Fpo = *pFpo;
    node->Fpo.Bits16 |= 0x10;               /* FPO_SEARCHING */
    node->Pc = pc;
    StkPush(qCur, (ULONG)node);
    node = NULL;

    for (;;) {
        if (StkCount(qCur) == 0 && StkCount(qNext) == 0) {
            break;
        }
        if (StkCount(qCur) == 0) {
            qTmp = qCur;
            qCur = qNext;
            qNext = qTmp;
        }
        v = 0;
        StkPeek(qCur, &v);
        node = (CSAPI_NODE *)v;
        StkPop(qCur);
        fNodeFreed = FALSE;

        if (node->Pc != TagGet(visited, node->Pc)) {
            TagSet(visited, node->Pc, node->Pc);
            if (DecodeAt(c, node->Pc) != NULL) {
                anomalies = node->Fpo.Flags & 0xff;
                ScanInstruction(c, node);
                if ((node->Fpo.Bits16 & 0x10) == 0) {
                    break;          /* resolved (RET reached) */
                }

                Successors(c, node->Pc, succ);
                path = 0x8000000;
                for (i = 0; i < 3; i++, path += 0x8000000) {
                    if (succ[i] == 0) {
                        continue;
                    }
                    n2 = NodeAlloc(pool);
                    if (n2 == NULL) {
                        break;
                    }
                    n2->Pc = succ[i];
                    n2->Fpo = node->Fpo;
                    if ((n2->Fpo.Flags & FPO_PATH_MASK) == 0) {
                        n2->Fpo.Flags = (n2->Fpo.Flags & ~FPO_PATH_MASK) |
                                        (path & FPO_PATH_MASK);
                    }
                    qTmp = qCur;
                    if (anomalies != (node->Fpo.Flags & 0xff)) {
                        qTmp = qNext;
                    }
                    StkPush(qTmp, (ULONG)n2);
                }

                iter++;
                if (iter > 5000) {
                    break;
                }
            }
        }
        NodeFree(node);
        fNodeFreed = TRUE;
    }

    /*
     * Result is the state of the last node examined.  (When both queues ran
     * dry the original frees that node a second time, corrupting the free
     * list; we only free it once.  Its contents are still intact.)
     */
    *pFpo = node->Fpo;
    if (!fNodeFreed) {
        NodeFree(node);
    }
    SetFree(visited);
    StkFree(qCur);
    StkFree(qNext);
}

/* 41e451: unwind record for the function at pc (cached); NULL if pc is not
 * in a registered image */
static CSAPI_FPO *GetFpo(CSAPI_CONTEXT *c, ULONG pc)
{
    CSAPI_FPO *p;

    if (!PcIsCode(c, pc)) {
        return NULL;
    }
    p = (CSAPI_FPO *)CacheLookup(c, pc, CS_CACHE_FPO);
    if (p == NULL) {
        p = &c->TmpFpo;
        CsZero(p, sizeof(*p));
        AnalyseFunction(c, pc, p);
        p = (CSAPI_FPO *)CacheStore(c, pc, p, sizeof(CSAPI_FPO), CS_CACHE_FPO);
    }
    return p;
}

/* stack readable range check shared by the two unwind helpers */
#define CS_IN_STACK(c, a)   ((a) < (c)->StackHigh && (c)->StackLow <= (a))

/*
 * 41ddec: apply the FPO record to frame -> out.  Computes the stack slot
 * holding the return address (out->Esp) and the caller's EBP.
 */
static void UnwindStep1(CSAPI_CONTEXT *c, const CSAPI_FRAME *frame,
                        CSAPI_FRAME *out, const CSAPI_FPO *fpo)
{
    ULONG fl = fpo->Flags;
    ULONG ebp = frame->Ebp;
    ULONG base;
    ULONG slot;

    if (!(fl & FPO_ESP_FROM_EBP)) {
        base = frame->Esp;
    } else {
        ebp += fpo->EbpAdjust;
        base = ebp;
        if (fl & FPO_EBP_SET) {
            base = frame->Esp;
        }
    }

    slot = base + fpo->SaveSlot;
    if ((fl & FPO_EBP_SAVED) && (fl & FPO_PHASE_MASK) != FPO_PHASE_DONE) {
        if (CS_IN_STACK(c, slot)) {
            ebp = *(ULONG *)slot;
        } else {
            ebp = 0xdeadbead;
        }
    }
    if ((fl & FPO_PHASE_MASK) != FPO_PHASE_DONE) {
        slot += fpo->EspAdjust;
    }

    out->Eip = frame->Eip;
    out->Esp = slot;
    out->Ebp = ebp;
}

/* 41de85: compute the caller's frame (pc read from the stack) */
static void UnwindStep2(CSAPI_CONTEXT *c, const CSAPI_FRAME *frame,
                        CSAPI_FRAME *out, const CSAPI_FPO *fpo)
{
    CSAPI_FRAME t;
    ULONG slot;
    ULONG eip;

    t = *frame;
    UnwindStep1(c, frame, &t, fpo);
    slot = t.Esp;
    if (CS_IN_STACK(c, slot)) {
        eip = *(ULONG *)slot;
    } else {
        eip = 0xdeadbeef;
    }
    out->Eip = eip;
    out->Esp = slot + fpo->RetAdjust;
    out->Ebp = t.Ebp;
}

/*
 * 41e4ad: one unwind attempt from 'cur' to 'next'.  Returns:
 *   0 ok, 2 reached the thread start, 4 next pc not decodable, 5 / 6 stack
 *   did not advance (5: record unresolved), 7 next pc not in an image,
 *   8 no unwind info for cur, 9 next pc is not preceded by a call.
 * 'attempt' is 1 for the first try (which computes 'next'); later tries
 * re-check the same 'next'.
 */
static ULONG StepFrame(CSAPI_CONTEXT *c, const CSAPI_FRAME *cur, CSAPI_FRAME *next,
                       ULONG stackHigh, ULONG stackLow, ULONG reserved,
                       ULONG start, ULONG attempt, ULONG fNotFirst)
{
    CSAPI_FPO *fpo;
    ULONG status;
    ULONG discard;

    c->StackHigh = stackHigh;
    c->StackLow = stackLow;
    c->Reserved100 = reserved;
    PoolInit(&c->Pool);

    status = 0;
    fpo = GetFpo(c, cur->Eip);
    if (fpo == NULL) {
        return 8;
    }
    if (attempt == 1) {
        UnwindStep2(c, cur, next, fpo);
    }

    if (!PcIsCode(c, next->Eip)) {
        return 7;
    }
    if (DecodeAt(c, next->Eip) == NULL) {
        return 4;
    }
    if (Reachable(c, start, next->Eip)) {
        return 2;
    }

    if ((fpo->Flags & 0xff) == fpo->Nops ||
        (PcIsCode(c, next->Eip - 5) &&
         MatchCallRel32((const BYTE *)(next->Eip - 5), &discard)) ||
        (PcIsCode(c, next->Eip - 6) &&
         MatchCallIndirectAbs((const BYTE *)(next->Eip - 6)))) {
        if (cur->Esp - fpo->RetAdjust < next->Esp) {
            if (fpo->Bits16 & 0x10) {
                status = 5;
            }
        } else {
            status = 6;
        }
    } else {
        status = 9;
    }
    return status;
}

/*
 * 41e605: the frame loop.  Returns the number of frames stored.
 *   depth       attempts per frame (0 -> 4); 1 disables stepping entirely
 *   maxFrames   capacity of the output arrays (> 0)
 */
static ULONG WalkFrames(CSAPI_CONTEXT *c, const CSAPI_FRAME *pStart, ULONG depth,
                        ULONG stackHigh, ULONG stackLow, ULONG start,
                        ULONG maxFrames, ULONG *pEips, ULONG *pEsps,
                        PVOID *ppFpo, LONG *pStatus)
{
    CSAPI_FRAME cur = *pStart;
    CSAPI_FRAME next = *pStart;
    ULONG status = 0;
    ULONG limit = 4;
    ULONG idx = 0;
    ULONG attempt;
    ULONG curEsp;

    if (Reachable(c, start, cur.Eip)) {
        status = 2;
    }
    if (depth != 0) {
        limit = depth;
    }

    if (limit == 1) {
        return 0;
    }

    while (idx < maxFrames) {
        curEsp = cur.Esp;

        if (pEips != NULL) {
            pEips[idx] = cur.Eip;
        }
        if (pEsps != NULL) {
            pEsps[idx] = cur.Esp;
        }
        if (ppFpo != NULL) {
            ppFpo[idx] = GetFpo(c, cur.Eip);
        }
        if (pStatus != NULL) {
            pStatus[idx] = (LONG)status;
        }

        if (status == 2 || idx >= maxFrames - 1) {
            return idx + 1;
        }

        attempt = 1;
        if (attempt < limit) {
            for (;;) {
                status = StepFrame(c, &cur, &next, stackHigh, stackLow, 0, start,
                                   attempt, idx != 0);
                if (status == 2 || status == 0) {
                    break;
                }
                if (status == 6 && idx == 0) {
                    break;
                }
                if (attempt > 1 && status == 9) {
                    break;
                }
                attempt++;
                if (limit <= attempt) {
                    break;
                }
            }
        }

        if (next.Esp <= curEsp && idx != 0) {
            return idx;         /* stack did not advance */
        }
        idx++;
        cur = next;
        if (attempt == limit) {
            return idx;
        }
    }
    return idx;
}

/* ------------------------------------------------------------------------
 * Public API
 * --------------------------------------------------------------------- */

/* 41da08 (+41ed30): initialise a context in caller memory */
static void ContextReset(CSAPI_CONTEXT *c)
{
    c->Decoder.Mode = 0;
    PoolInit(&c->Pool);

    c->pDecoder = &c->Decoder;
    X86DecInit(c->pDecoder, X86_MODE_32);
    c->LastDecodedPc = 0;

    TagClear(&c->Tags[0]);
    TagClear(&c->Tags[1]);
    c->pCacheData[0] = &c->FpoCache[0][0];
    c->pCacheData[1] = &c->ReachCache[0][0];
}

/* 41d52f */
LONG CsapiContextSize(ULONG *pcb, int fReserved)
{
    LONG status = CSAPI_SUCCESS;

    if (fReserved != 0) {
        status = CSAPI_E_INVALID_PARAMETER;
    }
    *pcb = sizeof(CSAPI_CONTEXT);
    return status;
}

/* 41d549 */
LONG CsapiContextInit(void *mem, void **ppCtx, int fReserved)
{
    LONG status = CSAPI_SUCCESS;
    LONG ret;

    if (fReserved != 0) {
        status = CSAPI_E_INVALID_PARAMETER;
    }
    ret = CSAPI_E_INVALID_PARAMETER;
    if (mem != NULL) {
        ContextReset((CSAPI_CONTEXT *)mem);
        *ppCtx = mem;
        ret = status;
    }
    return ret;
}

/* 41d575 */
LONG CsapiSetImageSet(void *ctx, void *imageSet)
{
    if (ctx == NULL) {
        return CSAPI_E_INVALID_CONTEXT;
    }
    ((CSAPI_CONTEXT *)ctx)->pImageSet = (CSAPI_IMAGESET *)imageSet;
    return CSAPI_SUCCESS;
}

/* 41d5f4 */
LONG CsapiImageSetSize(ULONG *pcb, int fReserved)
{
    LONG status = CSAPI_SUCCESS;

    if (fReserved != 0) {
        status = CSAPI_E_INVALID_PARAMETER;
    }
    *pcb = sizeof(CSAPI_IMAGESET);
    return status;
}

/* 41d60e (+41e918) */
LONG CsapiImageSetInit(void *mem, void **ppSet, int fReserved)
{
    LONG status = CSAPI_SUCCESS;
    LONG ret;

    if (fReserved != 0) {
        status = CSAPI_E_INVALID_PARAMETER;
    }
    ret = CSAPI_E_INVALID_PARAMETER;
    if (mem != NULL) {
        CsZero(mem, sizeof(CSAPI_IMAGESET));
        ((CSAPI_IMAGESET *)mem)->Count = 0;
        *ppSet = mem;
        ret = status;
    }
    return ret;
}

/* 41d647 */
LONG CsapiImageSetAddModule(void *set, char fAdd, ULONG base, ULONG size,
                            PVOID pvName)
{
    if (set == NULL) {
        return CSAPI_E_INVALID_CONTEXT;
    }
    if (fAdd != 0 && base == 0) {
        return CSAPI_E_INVALID_PARAMETER;
    }
    if (!ImageSetAdd((CSAPI_IMAGESET *)set, base, size, fAdd)) {
        return CSAPI_E_INVALID_PARAMETER;
    }
    return CSAPI_SUCCESS;
}

/* 41d590 */
LONG CsapiWalk(void *ctx,
               ULONG Eip, ULONG Ebp, ULONG Esp, ULONG StackHigh,
               ULONG StartAddr,
               ULONG *pcFrames,
               ULONG Depth,
               ULONG *pEips,
               ULONG *pEsps,
               PVOID *ppFpo,
               LONG *pStatus)
{
    CSAPI_FRAME frame;

    if (pcFrames != NULL && *pcFrames != 0) {
        if (ctx == NULL) {
            return CSAPI_E_INVALID_CONTEXT;
        }
        if (pEips != NULL) {
            frame.Eip = Eip;
            frame.Esp = Esp;
            frame.Ebp = Ebp;
            *pcFrames = WalkFrames((CSAPI_CONTEXT *)ctx, &frame, Depth,
                                   StackHigh, Esp, StartAddr, *pcFrames,
                                   pEips, pEsps, ppFpo, pStatus);
            return CSAPI_SUCCESS;
        }
    }
    return CSAPI_E_INVALID_PARAMETER;
}
