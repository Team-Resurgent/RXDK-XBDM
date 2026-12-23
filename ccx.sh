#!/bin/bash
# compile one libxnet source in XNET_BUILD_LIBM mode (xbdm-embedded net stack) using rxdk-libs headers
. "$(dirname "$0")/env.sh"; R="$RXDK_LIBS_ROOT"
f=$1; shift
case $f in *.cpp) LANG="-std=c++17 -fno-exceptions -fno-rtti -nostdinc++ -x c++";; *) LANG="-std=c17";; esac
exec "$CLANG" --target=i686-pc-windows-msvc -march=pentium3 -mno-sse -mno-mmx $LANG -DXNET_BUILD_LIBM=1 $([ -z "$XNET_LEGACY" ] && echo -DXNET_FEATURE_IPCFG) ${XNET_TRACE:+-DXNET_FEATURE_TRACE} ${XNET_CHECKED:+-DDBG=1} ${XNET_STATS:+-DXNET_FEATURE_STATS} ${XNET_ASSERT:+-DXNET_FEATURE_ASSERT -fmacro-prefix-map=$(cygpath -m "$R" 2>/dev/null || echo "$R")/libs/libxnet/net/=d:\\xbox-dec03\\private\\ntos\\net\\} -ffreestanding -fno-stack-protector -fdata-sections -ffunction-sections -nostdinc -fms-extensions -fms-compatibility -fasm-blocks -fno-operator-names -fno-sanitize=undefined -fno-builtin -mno-stack-arg-probe -fwrapv -Wno-everything -D_XAPI_ -Xclang -fdefault-calling-conv=stdcall \
 -include "$R/libs/libxnet/site/cdecl_libc.h" -include picolibc.h -include "$R/libs/libxapi/site/profile.h" -include src/compat/bridge_xnetm.h \
 -I src/compat/override -I "$R/libs/libxnet/net" -I "$R/libs/libxnet/inc" -I "$R/libs/libxnet/lib" -I "$R/libs/libxnet/site" -I "$R/shared/include" -I "$R/libs/libxapi/internal" -I "$R/libs/libxapi/internal/shims" -I "$R/libs/libxapi/support/inc" -I "$R/libs/libxapi/support/inc/ntos" -I "$R/libs/libxapi/nt" -I "$R/libs/libxapi/rtl/inc" -I "$R/libs/libxapi/port" -I "$R/libs/libxapi/site" -I "$R/build/generated" -I "$R/vendor/picolibc/libc/include" -I "$R/vendor/picolibc/libc/machine/x86" \
 -isystem "$CLANG_RES/include" -ferror-limit=10 "$f" "$@"
