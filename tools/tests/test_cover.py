#!/usr/bin/env python3
"""Run the actual cover decoders; all image fixtures are original test data."""
import binascii
import os
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import zlib

ROOT = Path(__file__).resolve().parents[2]


def chunk(kind, data):
    return struct.pack('>I', len(data)) + kind + data + struct.pack('>I', binascii.crc32(kind + data) & 0xffffffff)


def gray_jpeg(width, height):
    # A single grayscale component. Each 8x8 block uses two one-bit codes
    # (DC difference zero, end-of-block) so all pixels decode to middle gray.
    def segment(marker, data):
        return bytes([0xff, marker]) + struct.pack('>H', len(data) + 2) + data

    table = b'\x01' + bytes(16)
    assert width % 32 == 0 and height % 8 == 0
    return (b'\xff\xd8' + segment(0xdb, b'\x00' + b'\x01' * 64)
            + segment(0xc0, struct.pack('>BHHBBBB', 8, height, width, 1, 1, 0x11, 0))
            + segment(0xc4, b'\x00' + table + b'\x10' + table)
            + segment(0xda, b'\x01\x01\x00\x00\x3f\x00')
            + bytes(width * height // 256) + b'\xff\xd9')


def png(width, height, color=6, depth=8, interlace=0, raw=None, extra=b'', palette=b'\x10\x50\x80'):
    if raw is None:
        pixel = {0: b'\x00', 2: b'\x30\x70\x90', 3: b'\x00', 4: b'\x00\x00', 6: b'\x30\x70\x90\xff'}[color]
        raw = (b'\x00' + pixel * width) * height
    palette = chunk(b'PLTE', palette) if color == 3 else b''
    return b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', width, height, depth, color, 0, 0, interlace)) + palette + extra + chunk(b'IDAT', zlib.compress(raw)) + chunk(b'IEND', b'')


def packed_rows(depth, levels):
    # Eleven pixels force padding at each supported sub-byte depth.
    raw = bytearray()
    for y in range(3):
        row = bytearray((11 * depth + 7) // 8)
        for x in range(11):
            row[x * depth // 8] |= ((x + y) % levels) << (8 - depth - x * depth % 8)
        raw += b'\0' + row
    return bytes(raw)


def main():
    with tempfile.TemporaryDirectory(prefix='folio-cover-') as temporary:
        folder = Path(temporary)
        fixtures = {
            'wallpaper.png': png(684,1216,0,raw=(b'\x00'+bytes([0,255])*342)*1216),
            'rgba.png': png(600, 900), 'rgba-large.png': png(800, 1200),
            'palette.png': png(100, 100, 3), 'transparent.png': png(100, 50, 4),
            'wide.png': png(400, 100, 0), 'interlaced.png': png(20, 20, interlace=1),
            'depth16.png': png(20, 20, depth=16),
            'huge.png': png(0xffffffff, 1, raw=b'\x00'),
            'too-many-pixels.png': png(2000, 1001, raw=b'\x00'),
            'excess-inflate.png': png(20, 20, raw=(b'\x00'+b'\x00\x00\x00\xff'*20)*21),
            'short-inflate.png': png(20, 20, raw=(b'\x00'+b'\x00\x00\x00\xff'*20)*19),
            'bad.jpg': b'\xff\xd8invalid\xff\xd9',
        }
        for depth in (1, 2, 4):
            fixtures[f'gray-{depth}.png'] = png(11, 3, 0, depth, raw=packed_rows(depth, 1 << depth))
            fixtures[f'indexed-{depth}.png'] = png(11, 3, 3, depth, raw=packed_rows(depth, 2),
                palette=b'\x00\x00\x00\xff\x00\x00', extra=chunk(b'tRNS', b'\x00\x80'))
        packed = packed_rows(2, 4)
        fixtures['gray-key.png'] = png(11, 3, 0, 2, raw=packed, extra=chunk(b'tRNS', b'\0\0'))
        fixtures['packed-long.png'] = png(11, 3, 0, 2, raw=packed + b'\0')
        fixtures['packed-short.png'] = png(11, 3, 0, 2, raw=packed[:-1])
        fixtures['packed-index.png'] = png(11, 3, 3, 2, raw=packed)  # One palette entry only.
        fixtures['packed-alpha.png'] = png(11, 3, 3, 2, raw=packed_rows(2, 1), extra=chunk(b'tRNS', b'\0\0'))
        fixtures['packed-bad-key.png'] = png(11, 3, 0, 2, raw=packed, extra=chunk(b'tRNS', b'\0\x04'))
        fixtures['packed-rgb.png'] = png(11, 3, 2, 4, raw=packed)
        fixtures['packed-interlaced.png'] = png(11, 3, 0, 2, interlace=1, raw=packed)
        clear = (b'\0' + b'\x17\x40\x80\0' * 720) * 436
        fixtures['clear.png'] = png(720, 436, raw=clear)
        fixtures['last-dot.png'] = png(720, 436, raw=clear[:-1] + b'\1')
        fixtures['clear-indexed.png'] = png(11, 3, 3, 1, raw=packed_rows(1, 1), extra=chunk(b'tRNS', b'\0'))
        fixtures['clear-large.png'] = png(720, 436, raw=clear, extra=chunk(b'tEXt', b'Note\0' + b'x' * 16384))
        fixtures['clear-bad-crc.png'] = fixtures['clear.png'][:-1] + bytes([fixtures['clear.png'][-1] ^ 1])
        fixtures['clear-short.png'] = png(720, 436, raw=clear[:-1])
        fixtures['bad-crc.png'] = fixtures['rgba.png'][:-1] + bytes([fixtures['rgba.png'][-1] ^ 1])
        raw = (b'\x00' + b'\x7f' * 127) * 256
        fixtures['missing-adler.png'] = (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', 127, 256, 8, 0, 0, 0, 0))
                                         + chunk(b'IDAT', zlib.compress(raw)[:-4]) + chunk(b'IEND', b''))
        fixtures['truncated.png'] = fixtures['rgba.png'][:-15]
        fixtures['diagram.png'] = png(1920, 1080, 0, raw=(b'\0' + b'\x11' * 960 + b'\xee' * 960) * 1080)
        fixtures['panorama.jpg'] = gray_jpeg(4608, 512)
        fixtures['too-wide.jpg'] = gray_jpeg(8224, 64)
        fixtures['too-wide.png'] = png(8193, 64, 0)
        fixtures['too-large.png'] = png(8000, 4001, 0, raw=b'\0')
        jpg = (ROOT / 'tools/tests/fixtures/cover/gradient-800x1200.jpg').read_bytes()
        fixtures['large.jpg'] = jpg
        fixtures['no-scan.jpg'] = jpg[:jpg.index(b'\xff\xda')] + b'\xff\xd9'
        sos = jpg.index(b'\xff\xda')
        fixtures['missing-restart.jpg'] = jpg[:sos] + b'\xff\xdd\x00\x04\x00\x01' + jpg[sos:]
        fixtures['bad-post-sof.jpg'] = jpg[:sos] + b'\xff\xf0\x00\x02' + jpg[sos:]
        fixtures['truncated.jpg'] = jpg[:len(jpg)//2]
        for name, data in fixtures.items():
            (folder/name).write_bytes(data)
        toolchain = Path('/Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/bin')
        sdk = Path('/Applications/Xcode.app/Contents/Developer/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk')
        compiler = os.environ.get('CC', str(toolchain/'clang') if (toolchain/'clang').exists() else 'cc')
        flags = ['-isysroot', str(sdk), '-B'+str(toolchain)] if sdk.exists() else []
        command = [compiler, '-std=c11', '-D_POSIX_C_SOURCE=200809L', '-g', '-O1', '-fno-omit-frame-pointer',
                   '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-Wall', '-Wextra', '-Werror',
                   *flags, '-Itools/tests/cover_stubs', '-Imain/book', 'tools/tests/test_cover.c','main/book/folio_jpeg.c','main/book/folio_mobi.c', '-lm', '-o', str(folder/'test-cover')]
        subprocess.run(command, cwd=ROOT, check=True)
        subprocess.run([str(folder/'test-cover'), str(folder)], cwd=ROOT, check=True)


if __name__ == '__main__':
    main()
