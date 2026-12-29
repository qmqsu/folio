#!/usr/bin/env python3
"""Small end-to-end test: actual EPUB extraction and actual image decoders."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import zipfile
import struct
import sys
import zlib

ROOT = Path(__file__).resolve().parents[2]
FIXTURES = ROOT / 'tools/tests/fixtures'
CONTAINER = '<container><rootfiles><rootfile full-path="OPS/book.opf" media-type="application/oebps-package+xml"/></rootfiles></container>'


def package(manifest='', metadata='', guide=''):
    return (f'<package><metadata>{metadata}</metadata><manifest>{manifest}</manifest>'
            f'<spine/>{guide}</package>')


def large_pictures():
    # Real 2048x1536 grayscale images, over 3 MiB each without EXIF padding.
    def chunk(kind, data):
        return struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data))
    w, h = 2048, 1536
    raw = (b'\0' + b'\x12' * (w // 2) + b'\xdc' * (w // 2)) * h
    png = (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 0, 0, 0, 0))
           + chunk(b'IDAT', zlib.compress(raw, level=0)) + chunk(b'IEND', b''))
    # Each 8x8 block codes zero DC (8-bit code) and 63 AC coefficients
    # (7-bit code + positive amplitude bit), i.e. 64 bytes of entropy.
    def segment(marker, data):
        return bytes([255, marker]) + struct.pack('>H', len(data) + 2) + data
    dc = bytes([0]) + bytes(7) + bytes([1]) + bytes(8) + bytes([0])
    ac = bytes([16]) + bytes(6) + bytes([1]) + bytes(9) + bytes([1])
    jpeg = (b'\xff\xd8' + segment(0xdb, bytes([0]) + bytes([1]) * 64)
            + segment(0xc0, struct.pack('>BHHBBBB', 8, h, w, 1, 1, 0x11, 0))
            + segment(0xc4, dc + ac) + segment(0xda, b'\x01\x01\x00\x00\x3f\x00')
            + (bytes([0]) + bytes([1]) * 63) * (w * h // 64) + b'\xff\xd9')
    assert len(jpeg) > 3 * 1024**2 and len(png) > 3 * 1024**2
    return jpeg, png


def illustration_books(folder, jpeg, png):
    def make(name, data, stored, corrupt=False):
        path = folder / (name + '.epub')
        opf = ('<package><metadata><title>Book</title></metadata><manifest>'
               '<item id="one" href="text.xhtml" media-type="application/xhtml+xml"/>'
               '</manifest><spine><itemref idref="one"/></spine></package>')
        image = 'art.' + ('png' if data.startswith(b'\x89PNG') else 'jpg')
        body = f'<html><body><p>Start</p><img alt="图示" src="{image}"/><p>End</p></body></html>'
        with zipfile.ZipFile(path, 'w') as z:
            z.writestr('mimetype', 'application/epub+zip')
            z.writestr('META-INF/container.xml', CONTAINER)
            z.writestr('OPS/book.opf', opf)
            z.writestr('OPS/text.xhtml', body)
            z.writestr('OPS/' + image, data, zipfile.ZIP_STORED if stored else zipfile.ZIP_DEFLATED)
            member = z.getinfo('OPS/' + image)
        if corrupt:
            # Keep the image bytes valid. Only the archive CRC is wrong.
            raw = bytearray(path.read_bytes())
            crc = struct.pack('<I', member.CRC)
            assert raw.count(crc) == 2
            path.write_bytes(raw.replace(crc, bytes(4)))
        return path

    subprocess.run([sys.executable, str(ROOT / 'tools/tests/mobi_fixtures.py'), str(folder)], check=True)
    mobi = folder / 'image.mobi'
    data = mobi.read_bytes()
    # The last Palm record holds a JPEG, with no offset following it.
    count = struct.unpack_from('>H', data, 76)[0]
    offset = struct.unpack_from('>I', data, 78 + 8 * (count - 1))[0]
    assert data[offset:].startswith(b'\xff\xd8')
    mobi.write_bytes(data[:offset] + jpeg)
    return [make('direct', jpeg, True), make('compressed', png, False),
            make('compressed-jpeg', jpeg, False), make('direct-png', png, True), mobi,
            make('truncated', jpeg[:-3], True), make('bad-png', png[:-4] + bytes(4), False),
            make('bad-crc', jpeg, False, True), make('bad-stored-crc', png, True, True)]


def main():
    compiler = os.environ.get('CC') or '/Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/bin/clang'
    if not Path(compiler).is_file():
        compiler = shutil.which('clang') or shutil.which('cc') or ''
    sdk = Path('/Applications/Xcode.app/Contents/Developer/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk')
    platform_args = ['-isysroot', str(sdk)] if sdk.is_dir() else []
    with tempfile.TemporaryDirectory(prefix='folio-cover-integration-') as temp:
        folder = Path(temp)
        sd = folder / 'sd'; sd.mkdir()
        binary = folder / 'cover-integration'
        subprocess.run([
            compiler, *platform_args, '-std=c11', '-D_POSIX_C_SOURCE=200809L', '-g', '-O1',
            '-Wall', '-Wextra', '-Werror', '-fno-omit-frame-pointer',
            '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
            '-DFOLIO_EPUB_HOST_TEST', f'-DFOLIO_SD_ROOT="{sd}"',
            '-I', str(ROOT / 'tools/tests/cover_stubs'), '-I', str(ROOT / 'main'), '-I', str(ROOT / 'main/book'),
            str(ROOT / 'tools/tests/cover_integration_runner.c'),
            *(str(ROOT / 'main/book' / name) for name in (
                'folio_cover.c', 'folio_wallpaper.c', 'folio_jpeg.c', 'folio_epub.c', 'folio_mobi.c', 'folio_zip.c', 'folio_xml.c', 'folio_text.c', 'folio_gbk_table.c')),
            '-lz', '-lm', '-o', str(binary),
        ], check=True)

        def book(name, opf, resources=None):
            path = folder / (name + '.epub')
            with zipfile.ZipFile(path, 'w', compression=zipfile.ZIP_DEFLATED) as archive:
                archive.writestr('mimetype', 'application/epub+zip', compress_type=zipfile.ZIP_STORED)
                archive.writestr('META-INF/container.xml', CONTAINER)
                archive.writestr('OPS/book.opf', opf)
                for key, value in (resources or {}).items(): archive.writestr(key, value)
            return path

        png_item = '<item id="cover" href="Images/light.png" media-type="image/png" properties="cover-image"/>'
        png = (FIXTURES / 'ui-cover-light.png').read_bytes()
        paths = [book('epub3-png', package(png_item), {'OPS/Images/light.png': png})]
        paths.append(book('epub2-jpeg', package(
            '<item id="old-cover" href="Images/letter.jpg" media-type="image/jpeg"/>',
            '<meta name="cover" content="old-cover"/>'),
            {'OPS/Images/letter.jpg': (FIXTURES / 'ui-cover-letter.jpg').read_bytes()}))
        paths.append(book('guide-svg', package(
            '<item id="page" href="Text/cover.xhtml" media-type="application/xhtml+xml"/>',
            guide='<guide><reference type="cover" href="Text/cover.xhtml"/></guide>'), {
                'OPS/Text/cover.xhtml': '<html><body><svg xmlns:xlink="http://www.w3.org/1999/xlink"><image xlink:href="../Images/mountain.png"/></svg></body></html>',
                'OPS/Images/mountain.png': (FIXTURES / 'ui-cover-mountain.png').read_bytes(),
            }))
        corrupted = bytearray(png); corrupted[-1] ^= 1
        paths.append(book('corrupt-cover', package(png_item), {'OPS/Images/light.png': corrupted}))
        paths.append(book('missing-cover', package()))
        subprocess.run([str(binary), *(str(path) for path in paths)], check=True, timeout=60)
        assert not list(sd.iterdir()), 'Cover drawing must not convert the EPUB text or write a cache to the card'

        pics = illustration_books(folder, *large_pictures())
        subprocess.run([str(binary), '--pictures', *map(str, pics)], check=True, timeout=120)

        # Simulate a card with valid v5 text/index files. The converted text
        # and offsets must survive, but the reader now needs the picture spans.
        indexes = list(sd.rglob('*.txt.toc'))
        assert len(indexes) == len(pics) - 1
        for index in indexes:
            data = index.read_bytes()
            assert struct.unpack_from('<I', data)[0] == 0x36434f54
            assert struct.unpack_from('<I', data, len(data) - 24)[0] == 1
            old = struct.pack('<I', 0x35434f54) + data[4:-24]  # remove count, span and checksum
            index.write_bytes(old + struct.pack('<I', zlib.crc32(old)))
            assert index.with_suffix('').read_text() == 'Start\n[图片] 图示\nEnd\n'
        subprocess.run([str(binary), '--pictures', *map(str, pics)], check=True, timeout=120)
        assert all(index.read_bytes().startswith(b'TOC6') for index in indexes)


if __name__ == '__main__':
    main()
