#!/usr/bin/env python3
"""Sanity-check a built monitor: image header, exports against the .def, and FPU rules.
usage: check.py xbdm.dll xbdm.map xbdm.def"""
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
