#!/bin/bash
# Build xbdm.dll with the RXDK LLVM toolchain.
#   ./build.sh            -> out/xbdm.dll (ready to install), out/xbdm.map
# Paths come from env.sh; override RXDK_LLVM, RXDK_LIBS_ROOT or RXDK_LIB_DIR as needed.
# libxnet is built with XNET_FEATURE_IPCFG (the 5849 stack); XNET_LEGACY=1 builds the older 4400 stack.
# XNET_TRACE=1    libxnet trace/debug output (checked-build text)
# XNET_ASSERT=1   libxnet ASSERT and leak-tracking checks
# XNET_CHECKED=1  libxnet with DBG=1 (ASSERT, TRACE, STATS and winsock parameter checks)
set -e
cd "$(dirname "$0")"
. ./env.sh
echo "toolchain: $RXDK_LLVM"; echo "rxdk-libs: $RXDK_LIBS_ROOT"; echo "libraries: $RXDK_LIB_DIR"
rm -rf obj out
mkdir -p obj/net out
JOBS=${JOBS:-$(nproc 2>/dev/null || echo 4)}
N="$RXDK_LIBS_ROOT/libs/libxnet"
{
  for f in src/xbdm/*.c src/rtl/*.c; do printf './cc.sh\0%s\0-c\0-o\0obj/%s.o\0' "$f" "$(basename "$f" .c)"; done
  if [ -z "$XNET_REF" ]; then
    for f in "$N"/net/*.cpp "$N/lib/tcpipxsum.c"; do n=$(basename "$f"); printf './ccx.sh\0%s\0-c\0-o\0obj/net/%s.o\0' "$f" "${n%.*}"; done
  fi
} | xargs -0 -n 5 -P "$JOBS" bash
"$CLANG" --target=i686-pc-windows-msvc -c src/xbdm/i386/xbdm_asm.S -o obj/xbdm_asm.o
PY=${PYTHON:-python}
"$PY" tools/mkver.py obj/xbdm_ver.res
./link.sh obj/xbdm.dll obj/xbdm_ver.res
"$PY" tools/postlink.py obj/xbdm.dll
"$PY" tools/pe_fix.py obj/xbdm.dll out/xbdm.dll
"$PY" tools/check.py out/xbdm.dll out/xbdm.map src/xbdm/xbdm.def
echo "built out/xbdm.dll ($(wc -c < out/xbdm.dll) bytes)"
