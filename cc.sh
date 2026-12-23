#!/bin/bash
# Compile one debug-monitor source.  usage: cc.sh file.c [extra flags]
# stdcall is the default calling convention, and SSE/MMX stay off because the
# monitor runs in kernel context, where the FPU state belongs to the title.
. "$(dirname "$0")/env.sh"
X="$RXDK_LIBS_ROOT/libs/libxapi"
f=$1; shift
exec "$CLANG" --target=i686-pc-windows-msvc -march=pentium3 -mno-sse -mno-mmx -fms-extensions -fms-compatibility -fno-builtin -ffreestanding -w \
 -D_X86_=1 -Di386=1 -DSTD_CALL -D_INTEGRAL_MAX_BITS=64 -DDEVKIT -DDEVL=1 -DFASTCALL=__fastcall \
 -include src/compat/crt/stddef.h -include src/compat/dmcompat.h -Xclang -fdefault-calling-conv=stdcall \
 -D_XBOX -DXBOX -DNTOS_KERNEL_RUNTIME=1 -DWIN32=100 -D_WIN32_WINNT=0x0500 -DWINVER=0x0500 \
 -I src/xbdm -I src/compat/crt -I src/compat/nt \
 -I "$X/support/inc/ntos" -I "$X/support/inc" -I "$X/support/crypto" -I "$X/internal" -I "$X/nt" \
 -I "$RXDK_LIBS_ROOT/shared/include" -I "$X/rtl" -I "$X/rtl/i386" \
 -Wno-incompatible-pointer-types -Wno-incompatible-function-pointer-types -Wno-int-conversion -Wno-implicit-function-declaration -ferror-limit=15 "$f" "$@"
