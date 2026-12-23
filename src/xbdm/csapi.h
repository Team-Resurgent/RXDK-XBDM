/*++

Module Name:

    csapi.h

Abstract:

    "CSAPI" call stack walking library used by the xbdm CPU profiler
    (lopx.cpp in the original source tree).  It walks a thread's stack
    without symbols by statically analysing the code it finds, using a small
    built-in x86 instruction decoder.

    This is a port of the routines in the shipping xbdm.dll 5849.4
    (VA 0x41d52f - 0x41f8b7).  The walker performs no allocation and takes
    no locks; all of its scratch state lives in a caller supplied memory
    block (see CsapiContextSize).  Stack memory is validated by range
    checking against the supplied stack bounds, code memory is validated
    with MmIsAddressValid and by membership in the registered image set.

    Status codes follow the original: 0 = success.

--*/

#ifndef _CSAPI_H_
#define _CSAPI_H_

#define CSAPI_SUCCESS               0
#define CSAPI_E_INVALID_CONTEXT     2   /* NULL context / image set */
#define CSAPI_E_INVALID_PARAMETER   3

/* Per-frame status values written to the optional status array by
 * CsapiWalk (internal step results). */
#define CSAPI_FRAME_OK              0
#define CSAPI_FRAME_AT_START        2   /* reached the thread start routine */
#define CSAPI_FRAME_NO_FPO          8   /* no unwind information for the pc */

/*
 * Context.  Memory must be zero-filled by the caller before CsapiContextInit
 * (the original callers allocate with zeroed pool).
 *
 * *pcb receives the number of bytes required (0x10b154).  fReserved must
 * be 0 (non-zero returns CSAPI_E_INVALID_PARAMETER but still writes *pcb).
 */
LONG CsapiContextSize(ULONG *pcb, int fReserved);
LONG CsapiContextInit(void *mem, void **ppCtx, int fReserved);
LONG CsapiSetImageSet(void *ctx, void *imageSet);

/*
 * Image set: a list of up to 256 [base, base+size) code ranges.  Only
 * addresses inside these ranges are decoded.  Size is 0x804 bytes.
 */
LONG CsapiImageSetSize(ULONG *pcb, int fReserved);
LONG CsapiImageSetInit(void *mem, void **ppSet, int fReserved);

/*
 * fAdd must be nonzero to add; if fAdd is nonzero base must be nonzero.
 * pvName is ignored by the library (the prebuilt passes the module name
 * as a 5th argument which is not used).
 * Returns CSAPI_E_INVALID_PARAMETER if the range table (256 entries) is full.
 */
LONG CsapiImageSetAddModule(void *set, char fAdd, ULONG base, ULONG size,
                            PVOID pvName);

/*
 * Walk the stack.
 *
 *   ctx         context from CsapiContextInit (image set already attached)
 *   Eip         starting instruction pointer
 *   Ebp, Esp    starting frame registers
 *   StackHigh   upper (exclusive) bound of the stack; [Esp, StackHigh) is
 *               the readable stack range
 *   StartAddr   address of the thread start routine; a frame whose pc is
 *               reachable from it terminates the walk (status 2)
 *   *pcFrames   in: capacity (>0) of the output arrays; out: frames written
 *   Depth       max look-ahead attempts per frame (0 selects the default, 4)
 *   pEips       (required) receives the pc of each frame
 *   pEsps       (optional) receives the esp of each frame
 *   ppFpo       (optional) receives a pointer to the cached unwind record
 *   pStatus     (optional) receives the per-frame status
 *
 * Returns CSAPI_SUCCESS, CSAPI_E_INVALID_CONTEXT or
 * CSAPI_E_INVALID_PARAMETER.
 */
LONG CsapiWalk(void *ctx,
               ULONG Eip, ULONG Ebp, ULONG Esp, ULONG StackHigh,
               ULONG StartAddr,
               ULONG *pcFrames,
               ULONG Depth,
               ULONG *pEips,
               ULONG *pEsps,
               PVOID *ppFpo,
               LONG *pStatus);

#endif /* _CSAPI_H_ */
