#!/bin/bash
# Build xbdm.dll with the RXDK LLVM toolchain.
#   ./build.sh            -> out/xbdm.dll (ready to install), out/xbdm.map
# Paths that can be overridden:
#   RXDK_LLVM       toolchain folder (holds bin/clang)
#   RXDK_LIBS_ROOT  RXDK-Libs checkout: libxnet sources and the kernel-side headers
#   RXDK_LIB_DIR    folder with libkernel/libxapi/libc/libcompat (.lib)
# libxnet is built with XNET_FEATURE_IPCFG (the 5849 stack); XNET_LEGACY=1 builds the older 4400 stack.
# XNET_TRACE=1    libxnet trace/debug output (checked-build text)
# XNET_ASSERT=1   libxnet ASSERT and leak-tracking checks
# XNET_CHECKED=1  libxnet with DBG=1 (ASSERT, TRACE, STATS and winsock parameter checks)
set -e
cd "$(dirname "$0")"

: "${RXDK_LLVM:=/c/ProgramData/RXDK/llvm/xbox-windows-x64}"
if [ -z "$RXDK_LIBS_ROOT" ]; then
  for d in ../RXDK-Libs ../rxdk-libs; do
    [ -d "$d/libs/libxnet" ] && { RXDK_LIBS_ROOT="$(cd "$d" && pwd)"; break; }
  done
fi
[ -d "$RXDK_LIBS_ROOT/libs/libxnet" ] || { echo "RXDK-Libs not found; clone it next to this repository or set RXDK_LIBS_ROOT" >&2; exit 1; }
if [ -z "$RXDK_LIB_DIR" ]; then
  # A locally built dist wins over the published SDK libraries.
  for d in "$RXDK_LIBS_ROOT/dist/lib" "$RXDK_LIBS_ROOT/sdk/lib"; do
    [ -f "$d/libkernel.lib" ] && { RXDK_LIB_DIR="$d"; break; }
  done
fi
[ -f "$RXDK_LIB_DIR/libkernel.lib" ] || { echo "no libkernel.lib in '$RXDK_LIB_DIR'; set RXDK_LIB_DIR" >&2; exit 1; }
CLANG="$RXDK_LLVM/bin/clang"
CLANG_RES="$(ls -d "$RXDK_LLVM"/lib/clang/*/ | head -n1)"; CLANG_RES="${CLANG_RES%/}"
export RXDK_LIBS_ROOT CLANG CLANG_RES

# Compile one debug-monitor source.  usage: compile_monitor file.c [extra flags]
# stdcall is the default calling convention, and SSE/MMX stay off because the
# monitor runs in kernel context, where the FPU state belongs to the title.
compile_monitor() {
  local X="$RXDK_LIBS_ROOT/libs/libxapi" f=$1; shift
  "$CLANG" --target=i686-pc-windows-msvc -march=pentium3 -mno-sse -mno-mmx -fms-extensions -fms-compatibility -fno-builtin -ffreestanding -w \
   -D_X86_=1 -Di386=1 -DSTD_CALL -D_INTEGRAL_MAX_BITS=64 -DDEVKIT -DDEVL=1 -DFASTCALL=__fastcall \
   -nostdlibinc -include picolibc.h -include stddef.h -Xclang -fdefault-calling-conv=stdcall \
   -D_XBOX -DXBOX -DNTOS_KERNEL_RUNTIME=1 -DWIN32=100 -D_WIN32_WINNT=0x0500 -DWINVER=0x0500 \
   -I src/xbdm \
   -I "$X/support/inc/ntos" -I "$X/support/inc" -I "$X/support/crypto" -I "$X/internal" -I "$X/nt" \
   -I "$RXDK_LIBS_ROOT/shared/include" -I "$X/rtl" -I "$X/rtl/i386" \
   -I "$RXDK_LIBS_ROOT/build/generated" -I "$RXDK_LIBS_ROOT/vendor/picolibc/libc/include" -I "$RXDK_LIBS_ROOT/vendor/picolibc/libc/machine/x86" -I "$RXDK_LIBS_ROOT/dist-include" \
   -Wno-incompatible-pointer-types -Wno-incompatible-function-pointer-types -Wno-int-conversion -Wno-implicit-function-declaration -ferror-limit=15 "$f" "$@"
}

# Compile one libxnet source in XNET_BUILD_LIBM mode (the monitor's own net stack).
compile_net() {
  local R="$RXDK_LIBS_ROOT" f=$1 std; shift
  case $f in *.cpp) std="-std=c++17 -fno-exceptions -fno-rtti -nostdinc++ -x c++";; *) std="-std=c17";; esac
  "$CLANG" --target=i686-pc-windows-msvc -march=pentium3 -mno-sse -mno-mmx $std -DXNET_BUILD_LIBM=1 $([ -z "$XNET_LEGACY" ] && echo -DXNET_FEATURE_IPCFG) ${XNET_TRACE:+-DXNET_FEATURE_TRACE} ${XNET_CHECKED:+-DDBG=1} ${XNET_STATS:+-DXNET_FEATURE_STATS} ${XNET_ASSERT:+-DXNET_FEATURE_ASSERT -fmacro-prefix-map=$(cygpath -m "$R" 2>/dev/null || echo "$R")/libs/libxnet/net/=d:\\xbox-dec03\\private\\ntos\\net\\} -ffreestanding -fno-stack-protector -fdata-sections -ffunction-sections -nostdinc -fms-extensions -fms-compatibility -fasm-blocks -fno-operator-names -fno-sanitize=undefined -fno-builtin -mno-stack-arg-probe -fwrapv -Wno-everything -D_XAPI_ -Xclang -fdefault-calling-conv=stdcall \
   -include "$R/libs/libxnet/site/cdecl_libc.h" -include picolibc.h -include "$R/libs/libxapi/site/profile.h" -include "$R/libs/libxnet/site/bridge_xnet.h" \
   -I "$R/libs/libxnet/net" -I "$R/libs/libxnet/inc" -I "$R/libs/libxnet/lib" -I "$R/libs/libxnet/site" -I "$R/shared/include" -I "$R/libs/libxapi/internal" -I "$R/libs/libxapi/internal/shims" -I "$R/libs/libxapi/support/inc" -I "$R/libs/libxapi/support/inc/ntos" -I "$R/libs/libxapi/nt" -I "$R/libs/libxapi/rtl/inc" -I "$R/libs/libxapi/port" -I "$R/libs/libxapi/site" -I "$R/build/generated" -I "$R/vendor/picolibc/libc/include" -I "$R/vendor/picolibc/libc/machine/x86" \
   -isystem "$CLANG_RES/include" -ferror-limit=10 "$f" "$@"
}
export -f compile_monitor compile_net

echo "toolchain: $RXDK_LLVM"; echo "rxdk-libs: $RXDK_LIBS_ROOT"; echo "libraries: $RXDK_LIB_DIR"
rm -rf obj out
mkdir -p obj/net out
JOBS=${JOBS:-$(nproc 2>/dev/null || echo 4)}
N="$RXDK_LIBS_ROOT/libs/libxnet"
{
  for f in src/xbdm/*.c src/rtl/*.c; do printf 'compile_monitor\0%s\0-c\0-o\0obj/%s.o\0' "$f" "$(basename "$f" .c)"; done
  if [ -z "$XNET_REF" ]; then
    for f in "$N"/net/*.cpp "$N/lib/tcpipxsum.c"; do n=$(basename "$f"); printf 'compile_net\0%s\0-c\0-o\0obj/net/%s.o\0' "$f" "${n%.*}"; done
  fi
} | xargs -0 -n 5 -P "$JOBS" bash -c '"$0" "$@"'
"$CLANG" --target=i686-pc-windows-msvc -c src/xbdm/i386/xbdm_asm.S -o obj/xbdm_asm.o
PY=${PYTHON:-python}

# The version resource (VS_VERSION_INFO) as a .res, in place of rc.exe.
"$PY" - obj/xbdm_ver.res <<'EOF'
import struct, sys

def pad4(b): return b + b'\0' * (-len(b) % 4)
def wstr(s): return (s + '\0').encode('utf-16le')

def vs_node(key, value, vlen, text, children):
    raw = b'\0\0' + struct.pack('<HH', vlen, text) + wstr(key)
    raw = pad4(raw) + value
    if children:
        raw = pad4(raw) + children
    return struct.pack('<H', len(raw)) + raw[2:]

STRINGS = [
    ('CompanyName', 'Microsoft Corporation'),
    ('FileDescription', 'Xbox debug monitor'),
    ('FileVersion', '1.00.6800.0'),
    ('InternalName', 'xbdm.dll'),
    ('LegalCopyright', 'Copyright (c) 2000-2003  Microsoft Corporation.  All rights reserved.'),
    ('OriginalFilename', 'xbdm.dll'),
    ('ProductName', 'Microsoft(R) Xbox(TM)'),
    ('ProductVersion', '1.00.6800.0'),
]
VER = (1, 0, 6800, 0)

def build():
    ms = (VER[0] << 16) | VER[1]
    ls = (VER[2] << 16) | VER[3]
    fixed = struct.pack('<13I', 0xFEEF04BD, 0x10000, ms, ls, ms, ls,
                        0x3F, 0x9, 0x40004, 2, 0, 0, 0)
    strs = b''
    for k, v in STRINGS:
        val = wstr(v)
        strs += pad4(vs_node(k, val, len(val) // 2, 1, b''))
    st = vs_node('040904B0', b'', 0, 1, strs)
    sfi = vs_node('StringFileInfo', b'', 0, 1, pad4(st))
    tr = struct.pack('<HH', 0x409, 0x4B0)
    var = vs_node('Translation', tr, 4, 0, b'')
    vfi = vs_node('VarFileInfo', b'', 0, 1, pad4(var))
    return vs_node('VS_VERSION_INFO', fixed, len(fixed), 0, pad4(sfi) + vfi)

def res_entry(rtype, rname, data):
    hdr = struct.pack('<HHHH', 0xFFFF, rtype, 0xFFFF, rname)
    hdr += struct.pack('<IHHII', 0, 0x30, 0x409, 0, 0)
    return pad4(struct.pack('<II', len(data), 8 + len(hdr)) + hdr + data)

empty = struct.pack('<IIHHHHIHHII', 0, 32, 0xFFFF, 0, 0xFFFF, 0, 0, 0, 0, 0, 0)
open(sys.argv[1], 'wb').write(empty + res_entry(16, 1, build()))
EOF

# Link the monitor (no /force: every symbol must resolve).
"$RXDK_LLVM/bin/lld" -flavor link -dll -machine:x86 -nodefaultlib -subsystem:native -safeseh:no -base:0x400000 -align:32 -filealign:32 -fixed:no -opt:ref -merge:.rdata=.text -out:obj/xbdm.dll -map:out/xbdm.map -def:src/xbdm/xbdm.def -entry:DmEntryPoint \
  obj/*.o ${XNET_REF:-obj/net/*.o} "$RXDK_LIB_DIR/libkernel.lib" "$RXDK_LIB_DIR/libxapi.lib" "$RXDK_LIB_DIR/libc.lib" "$RXDK_LIB_DIR/libcompat.lib" "$CLANG_RES/lib/windows/libclang_rt.builtins-i386.a" obj/xbdm_ver.res


# Make the image lld built look like the original to the Xbox loader:
#  - the Xbox subsystem (14), as the MS linker set
#  - every section zero-filled on disk to its in-memory size (no implicit BSS tail)
#  - code and data sections non-paged (IMAGE_SCN_MEM_NOT_PAGED)
#  - no DllCharacteristics (DYNAMIC_BASE/NX_COMPAT), OS version 5.0
"$PY" - obj/xbdm.dll out/xbdm.dll <<'EOF'
import struct, sys

src, dst = sys.argv[1], sys.argv[2]
d = bytearray(open(src, 'rb').read())
pe = struct.unpack_from('<I', d, 0x3c)[0]
nsec, = struct.unpack_from('<H', d, pe + 6)
osz, = struct.unpack_from('<H', d, pe + 20)
o = pe + 24
fa, = struct.unpack_from('<I', d, o + 36)
struct.pack_into('<HH', d, o + 40, 5, 0)          # OS version 5.0
struct.pack_into('<HH', d, o + 48, 5, 0)          # subsystem version 5.0
struct.pack_into('<H', d, o + 68, 14)             # Subsystem: Xbox
struct.pack_into('<H', d, o + 70, 0)              # DllCharacteristics
struct.pack_into('<I', d, o + 64, 0)              # checksum
so = o + osz
secs = []
for i in range(nsec):
    p = so + i * 40
    name = bytes(d[p:p+8]).rstrip(b'\0').decode()
    vs, va, rs, ro = struct.unpack_from('<IIII', d, p + 8)
    ch, = struct.unpack_from('<I', d, p + 36)
    secs.append([p, name, vs, va, rs, ro, ch, bytes(d[ro:ro+rs])])
hdrsize, = struct.unpack_from('<I', d, o + 60)
out = bytearray(d[:hdrsize])
pos = hdrsize
al = lambda x: (x + fa - 1) // fa * fa
for p, name, vs, va, rs, ro, ch, data in secs:
    size = al(max(vs, rs))
    data = data + b'\0' * (size - len(data))
    if name not in ('.rsrc', '.reloc', '.edata') and (ch & 0x20 or ch & 0x40 or ch & 0x80):
        ch |= 0x08000000                          # NOT_PAGED
    struct.pack_into('<II', out, p + 16, size, pos)
    struct.pack_into('<I', out, p + 36, ch)
    out += data
    pos += size
open(dst, 'wb').write(out)
print('wrote', dst, len(out), 'bytes')
EOF

# Check the result: image header, exports against the .def, and the FPU rules.
"$PY" - out/xbdm.dll out/xbdm.map src/xbdm/xbdm.def <<'EOF'
import re, struct, sys

dll, mapf, deff = sys.argv[1:4]
d = open(dll, 'rb').read()
bad = []
pe = struct.unpack_from('<I', d, 0x3c)[0]
opt = pe + 24
nsec, optsz = struct.unpack_from('<H', d, pe + 6)[0], struct.unpack_from('<H', d, pe + 20)[0]
secs = [struct.unpack_from('<IIII', d, opt + optsz + 40 * i + 8) for i in range(nsec)]

def off(rva):
    for vsz, va, rsz, raw in secs:
        if va <= rva < va + max(vsz, rsz):
            return raw + rva - va
    raise ValueError('rva %#x is outside every section' % rva)

def cstr(rva):
    o = off(rva)
    return d[o:d.index(b'\0', o)].decode()

if struct.unpack_from('<I', d, opt + 28)[0] != 0x400000: bad.append('image base is not 0x400000')
if struct.unpack_from('<H', d, opt + 68)[0] != 14: bad.append('subsystem is not Xbox (14)')

exp = off(struct.unpack_from('<I', d, opt + 96)[0])
if cstr(struct.unpack_from('<I', d, exp + 12)[0]).lower() != 'xbdm.dll': bad.append('module name is not xbdm.dll')
base, nfun = struct.unpack_from('<II', d, exp + 16)
funs = struct.unpack_from('<%dI' % nfun, d, off(struct.unpack_from('<I', d, exp + 28)[0]))
have = {base + i for i, f in enumerate(funs) if f}
want = {int(m) for m in re.findall(r'@\s*(\d+)', open(deff).read())}
if not want: bad.append('no ordinals found in ' + deff)
if have != want: bad.append('export ordinals differ from the .def: %s' % sorted(have ^ want))

# The monitor runs in kernel context, where the FPU state belongs to the title.
m = open(mapf).read()
if re.search('RxdkRunDpcFpuSafe|RxdkFpuSafeDpc', m): bad.append('title-side FPU DPC wrapper was linked in')
if 'NicFlush@CXbdmServer' not in m: bad.append('CXbdmServer::NicFlush is missing')

for b in bad: print('FAIL:', b)
if bad: sys.exit(1)
print('ok: Xbox image, %d exports, no title FPU code' % len(have))
EOF
echo "built out/xbdm.dll ($(wc -c < out/xbdm.dll) bytes)"
