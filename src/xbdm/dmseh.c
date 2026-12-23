/* Minimal structured-exception helper.  The original source used MSVC
 * __try/__except, which needs the CRT's __except_handler3 and the MSVC frame
 * layout.  RXDK's clang toolchain has no such runtime, so the three protected
 * regions are run through DmpProtectedCall (i386\xbdm_asm.S) instead. */
#include "dmp.h"

typedef struct _DMPFRAME {
    void *Next;
    void *Handler;
    ULONG (__stdcall *Filter)(PEXCEPTION_POINTERS);
    PULONG pCode;
} DMPFRAME;

extern void __cdecl DmpProtectedResume(void);

EXCEPTION_DISPOSITION __cdecl DmpSehHandler(PEXCEPTION_RECORD per, PVOID pvFrame,
    PCONTEXT pctx, PVOID pvDispatch)
{
    DMPFRAME *pf = (DMPFRAME *)pvFrame;

    if(per->ExceptionFlags & (EXCEPTION_UNWINDING | EXCEPTION_EXIT_UNWIND))
        return ExceptionContinueSearch;
    if(pf->Filter) {
        EXCEPTION_POINTERS ep;
        ep.ExceptionRecord = per;
        ep.ContextRecord = pctx;
        if(pf->Filter(&ep) != EXCEPTION_EXECUTE_HANDLER)
            return ExceptionContinueSearch;
    }
    *pf->pCode = per->ExceptionCode;
    /* Resume in DmpProtectedCall with its frame intact: esp = frame, ebp =
     * frame + 16 (registration) + 12 (ebx/esi/edi). */
    pctx->Eip = (ULONG)DmpProtectedResume;
    pctx->Esp = (ULONG)pf;
    pctx->Ebp = (ULONG)pf + 28;
    pctx->Eax = 1;
    return ExceptionContinueExecution;
}
