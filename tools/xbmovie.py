#!/usr/bin/env python3
# Copyright (c) 2026 Team Resurgent.
# SPDX-License-Identifier: GPL-3.0-or-later
"""Record a movie from a running Xbox title through the debug monitor.

    xbmovie.py HOST OUTPUT [options]

OUTPUT is an .avi file (uncompressed), or a folder that gets one PNG per frame.
The title must be linked with a libd3d8 that supports movie capture. Frames are
sent while the title runs, which slows it down; --cache records to the Xbox hard
disk first (E:\\devkit) and fetches the frames afterwards.
"""
import argparse, os, socket, struct, sys, time, zlib

START, STOP, NEXT, READBACK = 0x02000000, 0x01000000, 0x10000000, 0x20000000
FLAG_32BPP, FLAG_CACHE = 0x04, 0x80
FLIPS = ['title', 'one', 'two', 'three', 'immediate',
         'one-or-immediate', 'two-or-immediate', 'three-or-immediate']
HEADER = 0x40                       # in front of the pixels of every frame


class XbdmError(Exception):
    pass


class Xbdm:
    def __init__(self, host, port):
        self.s = socket.create_connection((host, port), 5)
        self.s.settimeout(15)
        self.f = self.s.makefile('rb', 1 << 16)
        self.check(self.line(), 201)

    def line(self):
        l = self.f.readline()
        if not l.endswith(b'\n'):
            raise XbdmError('the Xbox closed the connection')
        return l.decode('latin1').strip()

    @staticmethod
    def check(line, *codes):
        if not line[:3].isdigit() or int(line[:3]) not in codes:
            raise XbdmError(line)
        return line

    def snap(self, op, first=0, last=0, size=0):
        """Send one movie request; returns the binary part of the reply."""
        self.s.sendall(f'vssnap first={first} last={last} flags={op:#x}\r\n'.encode())
        self.check(self.line(), 203 if size else 200)
        data = self.f.read(size) if size else b''
        if len(data) != size:
            raise XbdmError('the Xbox closed the connection')
        return data

    def close(self):
        try:
            self.s.sendall(b'bye\r\n')
        except OSError:
            pass
        self.s.close()


class Avi:
    """Uncompressed AVI, 16 (5-5-5) or 24 bits per pixel."""
    def __init__(self, path, w, h, bpp):
        self.f, self.w, self.h, self.bpp = open(path, 'wb'), w, h, bpp
        self.row = (w * bpp // 8 + 3) & ~3
        self.size, self.n = self.row * h, 0
        self.f.write(self.head(30.0))

    def head(self, fps):
        chunk = lambda i, d: i + struct.pack('<I', len(d)) + d
        rate = max(1, round(fps * 1000))
        n, total = self.n, self.n * (self.size + 8)
        avih = struct.pack('<14I', round(1e6 / max(fps, .001)), 0, 0, 0x10, n, 0, 1,
                           self.size, self.w, self.h, 0, 0, 0, 0)
        strh = struct.pack('<4s4sIHHIIIIIIII4H', b'vids', b'DIB ', 0, 0, 0, 0, 1000, rate, 0, n,
                           self.size, 0xffffffff, 0, 0, 0, self.w, self.h)
        strf = struct.pack('<IiiHHIIiiII', 40, self.w, self.h, 1, self.bpp, 0, self.size, 0, 0, 0, 0)
        hdrl = b'hdrl' + chunk(b'avih', avih) + chunk(
            b'LIST', b'strl' + chunk(b'strh', strh) + chunk(b'strf', strf))
        body = b'AVI ' + chunk(b'LIST', hdrl)
        return (b'RIFF' + struct.pack('<I', len(body) + 12 + total + 8 + 16 * n) + body +
                b'LIST' + struct.pack('<I', total + 4) + b'movi')

    def room(self):
        return (self.n + 1) * (self.size + 24) < 0x7f000000

    def add(self, rows):
        pad = bytes(self.row - self.w * self.bpp // 8)
        self.f.write(b'00db' + struct.pack('<I', self.size) +
                     b''.join(r + pad for r in reversed(rows)))
        self.n += 1

    def close(self, fps):
        self.f.write(b'idx1' + struct.pack('<I', 16 * self.n) + b''.join(
            struct.pack('<4sIII', b'00db', 0x10, 4 + i * (self.size + 8), self.size)
            for i in range(self.n)))
        self.f.seek(0)
        self.f.write(self.head(fps))
        self.f.close()


class Pngs:
    """A folder with frame00000.png, frame00001.png, ..."""
    def __init__(self, path, w, h, bpp):
        os.makedirs(path, exist_ok=True)
        self.path, self.w, self.h, self.bpp, self.n = path, w, h, bpp, 0

    def room(self):
        return True

    def rgb(self, row):
        out = bytearray(self.w * 3)
        if self.bpp == 24:
            out[0::3], out[1::3], out[2::3] = row[2::3], row[1::3], row[0::3]
        else:
            px = struct.unpack(f'<{self.w}H', row)
            for c, shift in enumerate((10, 5, 0)):
                out[c::3] = bytes((v >> shift & 31) * 255 // 31 for v in px)
        return bytes(out)

    def add(self, rows):
        chunk = lambda i, d: struct.pack('>I', len(d)) + i + d + struct.pack('>I', zlib.crc32(i + d))
        data = b''.join(b'\0' + self.rgb(r) for r in rows)
        with open(os.path.join(self.path, f'frame{self.n:05}.png'), 'wb') as f:
            f.write(b'\x89PNG\r\n\x1a\n' +
                    chunk(b'IHDR', struct.pack('>IIBBBBB', self.w, self.h, 8, 2, 0, 0, 0)) +
                    chunk(b'IDAT', zlib.compress(data, 1)) + chunk(b'IEND', b''))
        self.n += 1

    def close(self, fps):
        pass


def pixels(data, w, h, bpp, pitch):
    """The rows of a frame, top row first, as packed BGR or 5-5-5."""
    rows = []
    for y in range(h):
        o = HEADER + y * pitch
        if bpp == 24:                   # sent as X8R8G8B8
            src, row = data[o:o + w * 4], bytearray(w * 3)
            row[0::3], row[1::3], row[2::3] = src[0::4], src[1::4], src[2::4]
            rows.append(bytes(row))
        else:
            rows.append(data[o:o + w * 2])
    return rows


def record(x, a):
    flags = {1: 0, 2: 1, 4: 2, 8: 3}[a.scale] | FLIPS.index(a.flip) << 4
    flags |= (FLAG_32BPP if a.bpp == 24 else 0) | (FLAG_CACHE if a.cache else 0)

    try:
        head = x.snap(START, flags, a.interval, 40)
    except XbdmError as e:
        if 'invalid state (2' not in str(e):
            raise
        print('ending a capture that was never finished')
        x.snap(STOP)
        head = x.snap(START, flags, a.interval, 40)
    _, w, h, _, bpp, _, size, _, _, _, pitch = struct.unpack('<IiiHHIIiiII', head)
    if size != HEADER + h * pitch:
        x.snap(STOP)
        raise XbdmError(f'unexpected frame format: {w}x{h}x{bpp}, {size} bytes, pitch {pitch}')
    print(f'{w}x{h}, {bpp} bits per pixel')

    out, times = None, []
    try:
        if a.cache:
            print(f'recording to the Xbox hard disk for {a.seconds:g} s...')
            try:
                time.sleep(a.seconds)
            except KeyboardInterrupt:
                pass
            x.snap(READBACK)

        out = (Avi if a.output.lower().endswith('.avi') else Pngs)(a.output, w, h, bpp)
        start = heard = time.monotonic()
        while out.room() and (a.frames is None or len(times) < a.frames):
            now = time.monotonic()
            if not a.cache and a.frames is None and now - start >= a.seconds:
                break
            try:
                data = x.snap(NEXT, size=size)
            except XbdmError as e:      # no frame for half a second
                if 'No response' not in str(e) or now - heard > 10 + a.interval / 1000:
                    raise
                continue
            heard = time.monotonic()
            ticks, freq = struct.unpack_from('<QQ', data)
            count, = struct.unpack_from('<i', data, 0x18)
            if not freq:
                break
            times.append(ticks / freq)
            out.add(pixels(data, w, h, bpp, pitch))
            print(f'\rframe {len(times)}', end='', flush=True)
            if a.cache and count <= 0:
                break
        if not out.room():
            print('\nstopped at the size limit of an AVI file', end='')
    except KeyboardInterrupt:
        # The reply that was interrupted is lost, so finish on a new connection.
        x.close()
        x = Xbdm(a.host, a.port)
    finally:
        if times:
            print()
        fps = (len(times) - 1) / (times[-1] - times[0]) if len(times) > 1 and times[-1] > times[0] else 30.0
        if out:
            out.close(a.fps or fps)
        x.snap(STOP)
        x.close()
    if not times:
        raise XbdmError('no frames captured')
    print(f'{len(times)} frames, captured at {fps:.2f} frames per second -> {a.output}')


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('host', help='name or address of the Xbox, optionally with :port')
    p.add_argument('output', help='.avi file, or a folder for PNG files')
    p.add_argument('-t', '--seconds', type=float, default=10, help='how long to record (default 10)')
    p.add_argument('-n', '--frames', type=int, help='stop after this many frames instead')
    p.add_argument('-s', '--scale', type=int, choices=(1, 2, 4, 8), default=1, help='divide the size by this')
    p.add_argument('-b', '--bpp', type=int, choices=(16, 24), default=24)
    p.add_argument('-i', '--interval', type=int, default=0, help='least time between frames in ms')
    p.add_argument('-c', '--cache', action='store_true', help='record to the Xbox hard disk first')
    p.add_argument('--flip', choices=FLIPS, default='title', help='present interval while recording')
    p.add_argument('--fps', type=float, help='playback rate of the AVI (default: as captured)')
    a = p.parse_args()
    a.host, _, port = a.host.partition(':')
    a.port = int(port or 731)
    try:
        record(Xbdm(a.host, a.port), a)
    except (XbdmError, OSError) as e:
        sys.exit(f'xbmovie: {e}')


if __name__ == '__main__':
    main()
