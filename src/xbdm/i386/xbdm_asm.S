/* Generated from MASM sources (dbregs/defer/dxtstart/funccall/muldiv/thread .asm) to GAS intel syntax. */
        .intel_syntax noprefix
        .text
/* ---- dbregs.asm ---- */
        .globl _SetDreg@20
_SetDreg@20:
        pushfd
        cli
        mov ecx, [esp+8]
        shl ecx, 1
        mov eax, 0x0f0003
        shl eax, cl
        not eax
        mov edx, dr7
        and eax, edx
        xor edx, edx
        mov dr7, eax
        mov dr6, edx
        mov dl, [esp+24]
        shr ecx, 1
        test edx, edx
        jz sd10
        test ecx, ecx
        mov eax, [esp+12]
        jnz cl0
        mov dr0, eax
        jmp sd1
cl0:
        dec ecx
        jnz cl1
        mov dr1, eax
        jmp sd1
cl1:
        dec ecx
        jnz cl2
        mov dr2, eax
        jmp sd1
cl2:
        dec ecx
        jnz reg3
        mov dr3, eax
sd1:
        xor edx, edx
        mov dl, [esp+20]
        shl edx, 2
        mov ecx, [esp+8]
        or dl, [esp+16]
        shl ecx, 1
        shl edx, 16
        or edx, 3
        mov eax, dr7
        shl edx, cl
        or edx, eax
        mov dr7, edx
sd10:
        popfd
        ret 0x14
reg3:
        int 3
        jmp sd10
        .globl @DwExchangeDr6@4
@DwExchangeDr6@4:
        mov eax, dr6
        mov dr6, ecx
        ret
/* ---- defer.asm ---- */
        .globl _QueueDfn@4
_QueueDfn@4:
        mov     eax, [esp+4]
        pushfd
        cli
        mov     ecx, DWORD PTR [_g_ppdfnNext]
        mov     [ecx], eax
        mov     DWORD PTR [_g_ppdfnNext], eax
        popfd
        ret     4
        .globl _ProcessDfns@0
_ProcessDfns@0:
        push    ebp
        mov     ebp, esp
        pushfd
        cli
        xor     ecx, ecx
        mov     eax, DWORD PTR [_g_ppdfnNext]
        mov     [eax], ecx
        mov     eax, DWORD PTR [_g_pdfnFirst]
        push    eax
        lea     eax, [_g_pdfnFirst]
        mov     DWORD PTR [_g_ppdfnNext], eax
        sti
        call    _ProcessDeferredNotifications@4
        popfd
        mov     esp, ebp
        pop     ebp
        ret
/* ---- dxtstart.asm ---- */
        .globl _CallDxtEntry@8
_CallDxtEntry@8:
        xor     ecx, ecx
        mov     eax, [esp+4]
        mov     edx, [esp+8]
        push    ebp
        mov     ebp, esp
        push    ecx
        push    ecx
        push    edx
        call    eax
        mov     esp, ebp
        pop     ebp
        ret     8
/* ---- funccall.asm ---- */
        .globl _SetupFuncCall@0
_SetupFuncCall@0:
        push    eax
        push    ebp
        mov     ebp, esp
        sub     esp, 24
        mov     [ebp-4], eax
        mov     [ebp-8], ecx
        mov     [ebp-12], edx
        mov     [ebp-16], esi
        mov     [ebp-20], edi
        lea     eax, [ebp-24]
        push    eax
        call    _DwPreFuncCall@4
        mov     ecx, eax
        sub     esp, eax
        mov     edx, [ebp-24]
        mov     edi, esp
        mov     esi, [edx]
        test    ecx, ecx
        mov     eax, [eax+esi]
        mov     [ebp+4], eax
        je      Sfc10
        rep     movsb
        pop     eax
        call    eax
        mov     [ebp-4], eax
Sfc10:
        push    DWORD PTR [ebp-24]
        call    _PostFuncCall@4
        mov     eax, [ebp-4]
        mov     ecx, [ebp-8]
        mov     edx, [ebp-12]
        mov     esi, [ebp-16]
        mov     edi, [ebp-20]
        mov     esp, ebp
        pop     ebp
        ret
/* ---- muldiv.asm ---- */
        .globl _MulDiv@12
_MulDiv@12:
        mov     eax, [esp + 4]
        or      eax, eax
        js      MD32_First
        mov     edx, [esp + 8]
        or      edx, edx
        js      MD32_Second
        mul     edx
        mov     ecx, DWORD PTR [esp + 12]
        or      ecx, ecx
        js      MD32_Third
        sar     ecx, 1
        add     eax, ecx
        adc     edx, 0
        cmp     edx, DWORD PTR [esp + 12]
        jae     MD32_error
        div     DWORD PTR [esp + 12]
        or      eax, eax
        js      MD32_error
        ret 12
MD32_error:
        xor     eax, eax
        dec     eax
        ret 12
MD32_First:
        neg     eax
        mov     edx, [esp + 8]
        or      edx, edx
        js      MD32_First10
        mul     edx
        mov     ecx, DWORD PTR [esp + 12]
        or      ecx, ecx
        js      MD32_First20
        sar     ecx, 1
        add     eax, ecx
        adc     edx, 0
        cmp     edx, DWORD PTR [esp + 12]
        jae     MD32_error10
        div     DWORD PTR [esp + 12]
        neg     eax
        jg      MD32_error10
        ret 12
MD32_First10:
        neg     edx
        mul     edx
        mov     ecx, DWORD PTR [esp + 12]
        or      ecx, ecx
        js      MD32_First30
        sar     ecx, 1
        add     eax, ecx
        adc     edx, 0
        cmp     edx, DWORD PTR [esp + 12]
        jae     MD32_error10
        div     DWORD PTR [esp + 12]
        or      eax, eax
        js      MD32_error10
        ret 12
MD32_error10:
        xor     eax, eax
        dec     eax
        ret 12
MD32_First20:
        neg     ecx
        push    ecx
        sar     ecx, 1
        add     eax, ecx
        adc     edx, 0
        pop     ecx
        cmp     edx, ecx
        jae     MD32_error10
        div     ecx
        or      eax, eax
        js      MD32_error10
        ret 12
MD32_First30:
        neg     ecx
        push    ecx
        sar     ecx, 1
        add     eax, ecx
        adc     edx, 0
        pop     ecx
        cmp     edx, ecx
        jae     MD32_error10
        div     ecx
        neg     eax
        jg      MD32_error10
        ret 12
MD32_Second:
        neg     edx
        mul     edx
        mov     ecx, DWORD PTR [esp + 12]
        or      ecx, ecx
        js      MD32_Second10
        sar     ecx, 1
        add     eax, ecx
        adc     edx, 0
        cmp     edx, DWORD PTR [esp + 12]
        jae     MD32_error20
        div     DWORD PTR [esp + 12]
        neg     eax
        jg      MD32_error20
        ret 12
MD32_error20:
        xor     eax, eax
        dec     eax
        ret 12
MD32_Second10:
        neg     ecx
        push    ecx
        sar     ecx, 1
        add     eax, ecx
        adc     edx, 0
        pop     ecx
        cmp     edx, ecx
        jae     MD32_error20
        div     ecx
        or      eax, eax
        js      MD32_error10
        ret 12
MD32_Third:
        neg     ecx
        push    ecx
        sar     ecx, 1
        add     eax, ecx
        adc     edx, 0
        pop     ecx
        cmp     edx, ecx
        jae     MD32_error20
        div     ecx
        neg     eax
        jg      MD32_error20
        ret 12
/* ---- thread.asm ---- */
        .globl _DmpThreadStartup@8
_DmpThreadStartup@8:
        mov     ecx, [esp+4]
        mov     eax, [esp+8]
        push    eax
        push    eax
        push    eax
        push    ecx
        lea     eax, [esp+8]
        push    eax
        call    _FStartThread@12
        pop     eax
        test    eax, eax
        jz      dts10
        int     3
dts10:
        pop     eax
        jmp     eax
        .globl _CallOnStack@12
_CallOnStack@12:
        push    ebp
        mov     ebp, esp
        push    esi
        push    edi
        mov     esi, [ebp+12]
        xor     eax, eax
        mov     edi, [esi]
        mov     [esi], eax
        test    edi, edi
        jz      cos10
        mov     esp, edi
cos10:
        mov     edx, [ebp+16]
        mov     eax, [ebp+8]
        push    edx
        call    eax
        mov     [esi], edi
        lea     esp, [ebp-8]
        pop     edi
        pop     esi
        pop     ebp
        ret     12
/* ---- dmseh (new): minimal SEH frame helper replacing MSVC __try/__except ---- */
/* ULONG DmpProtectedCall(void (__stdcall *pfn)(PVOID), PVOID ctx, PVOID filter, PULONG pcode)
   Returns 0 if pfn returned normally, 1 if an exception was caught (code in *pcode). */
        .globl _DmpProtectedCall@16
_DmpProtectedCall@16:
        push    ebp
        mov     ebp, esp
        push    ebx
        push    esi
        push    edi
        push    DWORD PTR [ebp + 20]
        push    DWORD PTR [ebp + 16]
        lea     eax, [_DmpSehHandler]
        push    eax
        push    DWORD PTR fs:[0]
        mov     DWORD PTR fs:[0], esp
        push    DWORD PTR [ebp + 12]
        call    DWORD PTR [ebp + 8]
        xor     eax, eax
        .globl _DmpProtectedResume
_DmpProtectedResume:
        pop     DWORD PTR fs:[0]
        add     esp, 12
        pop     edi
        pop     esi
        pop     ebx
        pop     ebp
        ret     16

/* ---- lopx: performance-counter interrupt stubs (ported from xbdm.dll 5849.4 0x41cc0e / 0x41d690) ---- */
        .globl _LopSpuriousIsr
_LopSpuriousIsr:
        iretd

        .globl _LopInterruptThunk
_LopInterruptThunk:
        push esp
        push ebp
        push ebx
        push esi
        push edi
        sub esp, 0x28
        mov ebp, esp
        mov [esp+0x20], eax
        mov [esp+0x1c], ecx
        mov [esp+0x18], edx
        mov ebx, fs:[0]
        mov dword ptr fs:[0], 0xffffffff
        mov [esp+0x24], ebx
        cld
        mov ebx, [ebp+0x34]
        mov edi, [ebp+0x3c]
        mov [ebp+0xc], edx
        mov dword ptr [ebp+8], 0xbadb0d00
        mov [ebp], ebx
        mov [ebp+4], edi
        sti
        push ebp
        call _LopSampleHandler@4
        mov esp, ebp
        cli
        pushfd
        pop edx
        test edx, 0x200
        jne lopt_bad
        cmp esp, ebp
        jne lopt_bad
lopt_sub:
        sub dword ptr [esp+8], 0xbadb0d00
        jne lopt_bad2
lopt_c1:
        cmp dword ptr fs:[0], 0
        jne lopt_c2
        push -1
        call _KeBugCheck@4
lopt_c2:
        mov edx, [esp+0x24]
        or edx, edx
        jne lopt_c3
        int3
lopt_c3:
        mov fs:[0], edx
        test word ptr [esp+0x40], 0xfff8
        je lopt_v86
        mov eax, [esp+0x20]
        mov edx, [ebp+0x18]
        mov ecx, [ebp+0x1c]
        lea esp, [ebp+0x28]
        mov edi, fs:[0x27c]
        test edi, edi
        jne lopt_apc
lopt_ret:
        pop edi
        pop esi
        pop ebx
        pop ebp
        add esp, 4
        iretd
lopt_apc:
        push eax
        mov eax, fs:[0x24]
        push ecx
        push edx
        test eax, eax
        jne lopt_apc2
        call edi
        test al, al
        je lopt_apc2
        sti
        mov ebp, [esp+0x18]
        int3
        cli
lopt_apc2:
        pop edx
        pop ecx
        pop eax
        jmp lopt_ret
lopt_bad2:
        add dword ptr [esp+8], 0xbadb0d00
lopt_bad:
        int3
        jmp lopt_sub
lopt_v86:
        mov ebx, [esp+0x10]
        mov [esp+0x40], ebx
        mov ebx, [esp+0x14]
        sub ebx, 0xc
        mov [esp+0x38], ebx
        mov esi, [esp+0x44]
        mov [ebx+8], esi
        mov esi, [esp+0x40]
        mov [ebx+4], esi
        mov esi, [esp+0x3c]
        mov [ebx], esi
        mov eax, [esp+0x20]
        mov edx, [esp+0x18]
        mov ecx, [esp+0x1c]
        add esp, 0x28
        pop edi
        pop esi
        pop ebx
        pop ebp
        mov esp, [esp]
        iretd
