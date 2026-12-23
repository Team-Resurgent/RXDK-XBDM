#!/bin/bash
# Link the monitor (no /force: every symbol must resolve).  usage: link.sh out.dll [extra inputs]
. "$(dirname "$0")/env.sh"
XNETLIBS="${XNET_REF:-obj/net/*.o}"
out=$1; shift
[ -f "$RXDK_LIB_DIR/libkernel.lib" ] || { echo "no libkernel.lib in '$RXDK_LIB_DIR'; set RXDK_LIB_DIR" >&2; exit 1; }
exec "$RXDK_LLVM/bin/lld" -flavor link -dll -machine:x86 -nodefaultlib -subsystem:native -safeseh:no -base:0x400000 -align:32 -filealign:32 -fixed:no -opt:ref -merge:.rdata=.text "-out:$out" -map:out/xbdm.map -def:src/xbdm/xbdm.def -entry:DmEntryPoint \
  obj/*.o $XNETLIBS "$RXDK_LIB_DIR/libkernel.lib" "$RXDK_LIB_DIR/libxapi.lib" "$RXDK_LIB_DIR/libc.lib" "$RXDK_LIB_DIR/libcompat.lib" "$CLANG_RES/lib/windows/libclang_rt.builtins-i386.a" "$@"
