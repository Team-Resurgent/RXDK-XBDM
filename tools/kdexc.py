#!/usr/bin/env python3
"""Decode the Xbox kernel-debugger exception state-change packets in an xemu -serial stdio log."""
import struct, re, sys
d = open(sys.argv[1], 'rb').read()
seen = set()
for m in re.finditer(rb'0000', d[1500:4_000_000]):
    p = 1500 + m.start()
    if p + 16 > len(d): break
    typ, bc, pid, csum = struct.unpack_from('<HHII', d, p + 4)
    if typ != 7 or not 0 < bc < 2000: continue
    b = d[p+16:p+16+bc]
    if len(b) < 80: continue
    ns, pl, pr, nproc, thr, pc = struct.unpack_from('<IHHIQQ', b, 0)
    code, flags, rec, addr, npar = struct.unpack_from('<IIQQI', b, 32)
    if ns != 0x3030: continue
    par = struct.unpack_from('<4Q', b, 32 + 28 + 4)
    key = (code, addr)
    if key in seen: continue
    seen.add(key)
    print('exception code=%08x at %08x params=%s' % (code, addr & 0xffffffff, [hex(x & 0xffffffff) for x in par[:npar]]))
