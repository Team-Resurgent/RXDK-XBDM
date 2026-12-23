/* Register and mnemonic names of the retail disassembler (DISX86), recovered
 * from the 5849 xbdm.dll (0x4038b0-0x404318).  Nothing in the retail monitor
 * reads them either: the stack walker only needs the mnemonic ids in csapi.c.
 * Kept so the image carries the same tables. */

#define DIS_KEEP __attribute__((used, retain))

DIS_KEEP const char g_rgszReg8[8][4] = {
    "al", "cl", "dl", "bl", "ah", "ch", "dh", "bh",
};

DIS_KEEP const char g_rgszReg8x[16][5] = {
    "al", "cl", "dl", "bl", "spl", "bpl", "sil", "dil", "r8b", "r9b", "r10b",
    "r11b", "r12b", "r13b", "r14b", "r15b",
};

DIS_KEEP const char g_rgszReg16[16][5] = {
    "ax", "cx", "dx", "bx", "sp", "bp", "si", "di", "r8w", "r9w", "r10w",
    "r11w", "r12w", "r13w", "r14w", "r15w",
};

DIS_KEEP const char g_rgszReg32[16][5] = {
    "eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi", "r8d", "r9d",
    "r10d", "r11d", "r12d", "r13d", "r14d", "r15d",
};

DIS_KEEP const char g_rgszReg64[16][5] = {
    "rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi", "r8", "r9", "r10",
    "r11", "r12", "r13", "r14", "r15",
};

DIS_KEEP const char g_rgszSReg[8][4] = {
    "es", "cs", "ss", "ds", "fs", "gs", "??", "??",
};

DIS_KEEP const char g_rgszBase16[8][8] = {
    "bx+si", "bx+di", "bp+si", "bp+di", "si", "di", "bp", "bx",
};

DIS_KEEP const unsigned char g_mptrmtatrmt[72] = {
    0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x12, 0x00, 0x00, 0x00,
    0x13, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00,
    0x02, 0x00, 0x00, 0x00, 0x09, 0x00, 0x00, 0x00, 0x09, 0x00, 0x00, 0x00,
    0x09, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00,
    0x04, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x0b, 0x00, 0x00, 0x00,
    0x0b, 0x00, 0x00, 0x00, 0x0b, 0x00, 0x00, 0x00, 0x10, 0x00, 0x00, 0x00,
};

DIS_KEEP const char *const g_mpopaszMnemonic[536] = {
    "aaa", "aad", "aadb", "aam", "aamb", "aas", "adc", "add", "addpd",
    "addps", "addsd", "addss", "and", "andnpd", "andnps", "andpd", "andps",
    "arpl", "bound", "bsf", "bsr", "bswap", "bt", "btc", "btr", "bts", "call",
    "cbw", "cdq", "cdqe", "clc", "cld", "clflush", "cli", "clts", "clx",
    "cmc", "cmova", "cmovae", "cmovb", "cmovbe", "cmove", "cmovg", "cmovge",
    "cmovl", "cmovle", "cmovne", "cmovno", "cmovnp", "cmovns", "cmovo",
    "cmovp", "cmovs", "cmp", "cmpeqpd", "cmpeqps", "cmpeqsd", "cmpeqss",
    "cmplepd", "cmpleps", "cmplesd", "cmpless", "cmpltpd", "cmpltps",
    "cmpltsd", "cmpltss", "cmpneqpd", "cmpneqps", "cmpneqsd", "cmpneqss",
    "cmpnlepd", "cmpnleps", "cmpnlesd", "cmpnless", "cmpnltpd", "cmpnltps",
    "cmpnltsd", "cmpnltss", "cmpordpd", "cmpordps", "cmpordsd", "cmpordss",
    "cmppd", "cmpps", "cmps", "cmpsd", "cmpss", "cmpunordpd", "cmpunordps",
    "cmpunordsd", "cmpunordss", "cmpxchg", "cmpxchg8b", "comisd", "comiss",
    "cpuid", "cqo", "cvtdq2pd", "cvtdq2ps", "cvtpd2dq", "cvtpd2pi",
    "cvtpd2ps", "cvtpi2pd", "cvtpi2ps", "cvtps2dq", "cvtps2pd", "cvtps2pi",
    "cvtsd2si", "cvtsd2ss", "cvtsi2sd", "cvtsi2ss", "cvtss2sd", "cvtss2si",
    "cvttpd2dq", "cvttpd2pi", "cvttps2dq", "cvttps2pi", "cvttsd2si",
    "cvttss2si", "cwd", "cwde", "daa", "das", "dec", "div", "divpd", "divps",
    "divsd", "divss", "emms", "enter", "f2xm1", "fabs", "fadd", "faddp",
    "fbld", "fbstp", "fchs", "fcmovb", "fcmovbe", "fcmove", "fcmovnb",
    "fcmovnbe", "fcmovne", "fcmovnu", "fcmovu", "fcom", "fcom2", "fcomi",
    "fcomip", "fcomp", "fcomp3", "fcomp5", "fcompp", "fcos", "fdecstp",
    "fdisi", "fdiv", "fdivp", "fdivr", "fdivrp", "femms", "feni", "ffree",
    "ffreep", "fiadd", "ficom", "ficomp", "fidiv", "fidivr", "fild", "fimul",
    "fincstp", "fist", "fistp", "fisub", "fisubr", "fld", "fld1", "fldcw",
    "fldenv", "fldl2e", "fldl2t", "fldlg2", "fldln2", "fldpi", "fldz", "fmul",
    "fmulp", "fnclex", "fninit", "fnop", "fnsave", "fnstcw", "fnstenv",
    "fnstsw", "fpatan", "fprem", "fprem1", "fptan", "frndint", "frstor",
    "fscale", "fsetpm", "fsin", "fsincos", "fsqrt", "fst", "fstp", "fstp1",
    "fstp8", "fstp9", "fsub", "fsubp", "fsubr", "fsubrp", "ftst", "fucom",
    "fucomi", "fucomip", "fucomp", "fucompp", "fxam", "fxch", "fxch4",
    "fxch7", "fxrstor", "fxsave", "fxtract", "fyl2x", "fyl2xp1", "hlt",
    "ibts", "idiv", "imul", "in", "inc", "ins", "int", "into", "invd",
    "invlpg", "iret", "iretd", "iretq", "ja", "jae", "jb", "jbe", "jcxz",
    "je", "jecxz", "jg", "jge", "jl", "jle", "jmp", "jmpe", "jne", "jno",
    "jnp", "jns", "jo", "jp", "js", "lahf", "lar", "ldmxcsr", "lds", "lea",
    "leave", "les", "lfence", "lfs", "lgdt", "lgs", "lidt", "lldt", "lmsw",
    "lods", "loop", "loope", "loopne", "lsl", "lss", "ltr", "maskmovdqu",
    "maskmovq", "maxpd", "maxps", "maxsd", "maxss", "mfence", "minpd",
    "minps", "minsd", "minss", "mov", "movapd", "movaps", "movd", "movdq2q",
    "movdqa", "movdqu", "movhlps", "movhpd", "movhps", "movlhps", "movlpd",
    "movlps", "movmskpd", "movmskps", "movntdq", "movnti", "movntpd",
    "movntps", "movntq", "movq", "movq2dq", "movs", "movsd", "movss", "movsx",
    "movsxd", "movupd", "movups", "movzx", "mul", "mulpd", "mulps", "mulsd",
    "mulss", "neg", "nop", "not", "or", "orpd", "orps", "out", "outs",
    "packssdw", "packsswb", "packuswb", "paddb", "paddd", "paddq", "paddsb",
    "paddsw", "paddusb", "paddusw", "paddw", "pand", "pandn", "pause",
    "pavgb", "pavgusb", "pavgw", "pcmpeqb", "pcmpeqd", "pcmpeqw", "pcmpgtb",
    "pcmpgtd", "pcmpgtw", "pextrw", "pfacc", "pfadd", "pfcmpeq", "pfcmpge",
    "pfcmpgt", "pfmax", "pfmin", "pfmul", "pfnacc", "pfpnacc", "pfrcp",
    "pfrcpit1", "pfrcpit2", "pfrsqit1", "pfrsqrt", "pfsub", "pfsubr", "pi2fd",
    "pi2fw", "pi2id", "pi2iw", "pinsrw", "pmaddwd", "pmaxsw", "pmaxub",
    "pminsw", "pminub", "pmovmskb", "pmulhrw", "pmulhuw", "pmulhw", "pmullw",
    "pmuludq", "pop", "popa", "popad", "popf", "popfd", "popfq", "por",
    "prefetch", "prefetchnta", "prefetcht0", "prefetcht1", "prefetcht2",
    "prefetchw", "psadbw", "pshufd", "pshufhw", "pshuflw", "pshufw", "pslld",
    "pslldq", "psllq", "psllw", "psrad", "psraw", "psrld", "psrldq", "psrlq",
    "psrlw", "psubb", "psubd", "psubq", "psubsb", "psubsw", "psubusb",
    "psubusw", "psubw", "pswapd", "punpckhbw", "punpckhdq", "punpckhqdq",
    "punpckhwd", "punpcklbw", "punpckldq", "punpcklqdq", "punpcklwd", "push",
    "pusha", "pushad", "pushf", "pushfd", "pushfq", "pxor", "rcl", "rcpps",
    "rcpss", "rcr", "rdmsr", "rdpmc", "rdtsc", "ret", "retf", "rol", "ror",
    "rsm", "rsqrtps", "rsqrtss", "sahf", "sal", "sar", "sbb", "scas", "seta",
    "setae", "setb", "setbe", "sete", "setg", "setge", "setl", "setle",
    "setne", "setno", "setnp", "setns", "seto", "setp", "sets", "sfence",
    "sgdt", "shl", "shld", "shr", "shrd", "shufpd", "shufps", "sidt", "sldt",
    "smsw", "sqrtpd", "sqrtps", "sqrtsd", "sqrtss", "stc", "std", "sti",
    "stmxcsr", "stos", "str", "stx", "sub", "subpd", "subps", "subsd",
    "subss", "swapgs", "syscall", "sysenter", "sysexit", "sysret", "sysretq",
    "test", "ucomisd", "ucomiss", "unpckhpd", "unpckhps", "unpcklpd",
    "unpcklps", "verr", "verw", "wait", "wbinvd", "wrmsr", "xadd", "xbts",
    "xchg", "xlat", "xor", "xorpd", "xorps",
};
