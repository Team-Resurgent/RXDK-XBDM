"""Generate a .res holding the VS_VERSION_INFO resource (replaces rc.exe).
usage: mkver.py out.res"""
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
    ('FileVersion', '1.00.5849.4'),
    ('InternalName', 'xbdm.dll'),
    ('LegalCopyright', 'Copyright (c) 2000-2003  Microsoft Corporation.  All rights reserved.'),
    ('OriginalFilename', 'xbdm.dll'),
    ('ProductName', 'Microsoft(R) Xbox(TM)'),
    ('ProductVersion', '1.00.5849.4'),
]
VER = (1, 0, 5849, 4)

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
    root = vs_node('VS_VERSION_INFO', fixed, len(fixed), 0, pad4(sfi) + vfi)
    return root

def res_entry(rtype, rname, data):
    hdr = struct.pack('<HHHH', 0xFFFF, rtype, 0xFFFF, rname)
    hdr += struct.pack('<IHHII', 0, 0x30, 0x409, 0, 0)
    hs = 8 + len(hdr)
    return pad4(struct.pack('<II', len(data), hs) + hdr + data)

if __name__ == '__main__':
    blob = build()
    empty = struct.pack('<IIHHHHIHHII', 0, 32, 0xFFFF, 0, 0xFFFF, 0, 0, 0, 0, 0, 0)
    open(sys.argv[1], 'wb').write(empty + res_entry(16, 1, blob))
