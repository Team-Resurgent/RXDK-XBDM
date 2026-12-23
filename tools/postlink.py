"""Post-link fixup: coerce the lld-produced PE to the Xbox subsystem (14), as MS link did."""
import struct, sys
p = sys.argv[1]
d = bytearray(open(p, 'rb').read())
pe = struct.unpack_from('<I', d, 0x3c)[0]
opt = pe + 24
struct.pack_into('<H', d, opt + 68, 14)  # Subsystem
open(p, 'wb').write(d)
