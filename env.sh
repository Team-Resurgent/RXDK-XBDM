# Shared settings for the build scripts (sourced, not run).
#   RXDK_LLVM       toolchain folder (holds bin/clang)
#   RXDK_LIBS_ROOT  RXDK-Libs checkout: libxnet sources and the kernel-side headers
#   RXDK_LIB_DIR    folder with libkernel/libxapi/libc/libcompat (.lib)
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
: "${RXDK_LLVM:=/c/ProgramData/RXDK/llvm/xbox-windows-x64}"
if [ -z "$RXDK_LIBS_ROOT" ]; then
  for d in "$HERE/external/RXDK-Libs" "$HERE/../rxdk-libs"; do
    [ -d "$d/libs/libxnet" ] && { RXDK_LIBS_ROOT="$(cd "$d" && pwd)"; break; }
  done
fi
[ -d "$RXDK_LIBS_ROOT/libs/libxnet" ] || { echo "RXDK-Libs not found; set RXDK_LIBS_ROOT or run: git submodule update --init external/RXDK-Libs" >&2; exit 1; }
if [ -z "$RXDK_LIB_DIR" ]; then
  # A locally built dist wins over the published SDK libraries.
  for d in "$RXDK_LIBS_ROOT/dist/lib" "$RXDK_LIBS_ROOT/sdk/lib"; do
    [ -f "$d/libkernel.lib" ] && { RXDK_LIB_DIR="$d"; break; }
  done
fi
CLANG="$RXDK_LLVM/bin/clang"
CLANG_RES="$(ls -d "$RXDK_LLVM"/lib/clang/*/ | head -n1)"; CLANG_RES="${CLANG_RES%/}"
export RXDK_LLVM RXDK_LIBS_ROOT RXDK_LIB_DIR CLANG CLANG_RES
