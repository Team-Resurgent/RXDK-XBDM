#!/usr/bin/env python3
"""Post-link fixer: make the lld-built xbdm.dll look like the original image to the Xbox loader.
 - zero-fill every section on disk up to its in-memory size (no implicit BSS tail)
 - mark code/data sections non-paged like the original (IMAGE_SCN_MEM_NOT_PAGED)
 - clear DllCharacteristics (no DYNAMIC_BASE/NX_COMPAT), OS version 5.0
usage: pe_fix.py in.dll out.dll"""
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
    if name == '.text': ch |= 0x80000000    # IAT lives in .text and is patched at init
    if name not in ('.rsrc', '.reloc', '.edata') and (ch & 0x20 or ch & 0x40 or ch & 0x80):
        ch |= 0x08000000                          # NOT_PAGED
    struct.pack_into('<II', out, p + 16, size, pos)
    struct.pack_into('<I', out, p + 36, ch)
    out += data
    pos += size
open(dst, 'wb').write(out)
print('wrote', dst, len(out), 'bytes')
