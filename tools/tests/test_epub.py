#!/usr/bin/env python3
"""Host regression tests for the bounded EPUB parser (system zlib inflater).

Run with Python 3. The target build exercises the ESP32-S3 ROM inflater instead.
Creates fixtures in a temporary SD root, leaves the project and book originals intact.
"""
from __future__ import annotations

import os
import io
from pathlib import Path
import random
import shutil
import struct
import subprocess
import tempfile
import zipfile


ROOT = Path(__file__).resolve().parents[2]
CONTAINER = '<container><rootfiles><rootfile full-path="OPS/book.opf" media-type="application/oebps-package+xml"/></rootfiles></container>'
OPF = '''<package xmlns:dc="http://purl.org/dc/elements/1.1/"><metadata><dc:title>页间 &amp; 测试</dc:title></metadata>
<manifest><item id="one" href="Text/one.xhtml" media-type="application/xhtml+xml"/>
<item id="two" href="Text/two.xhtml" media-type="application/xhtml+xml"/>
<item id="nav" href="nav.xhtml" media-type="application/xhtml+xml" properties="nav"/></manifest>
<spine><itemref idref="one"/><itemref idref="two"/></spine></package>'''
NAV = '''<html xmlns:epub="http://www.idpf.org/2007/ops"><body><nav epub:type="landmarks"><a href="Text/two.xhtml">忽略</a></nav>
<nav epub:type="toc"><ol><li><a href="Text/one.xhtml">第一章</a></li><li><a href="Text/one.xhtml#inside">片段</a></li>
<li><a href="Text/two.xhtml#end">第二章</a></li></ol></nav></body></html>'''
BODY1 = '''<?xml version="1.0" encoding="UTF-8"?><html><head><title>不要显示</title><style>坏样式</style></head>
<body><h1>首章</h1><p>你好，<em>世界</em>！ &amp; &#x4E66; &#20013;</p><p id="inside">片段正文</p>
<script>坏脚本</script><p hidden="hidden">隐藏正文</p><img alt="封面说明" src="cover.jpg"/></body></html>'''
BODY2 = '<html><body><h1>末章</h1><p id="end">完结。</p></body></html>'


def main() -> None:
    compiler = os.environ.get('CC') or '/Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/bin/clang'
    if not Path(compiler).is_file():
        compiler = shutil.which('clang') or shutil.which('cc') or ''
    if not compiler:
        raise SystemExit('A C11 host compiler and zlib are required')
    sdk = Path('/Applications/Xcode.app/Contents/Developer/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk')
    platform_args = ['-isysroot', str(sdk)] if sdk.is_dir() else []
    with tempfile.TemporaryDirectory(prefix='folio-epub-tests-') as temp:
        folder = Path(temp)
        sd = folder / 'sd'
        sd.mkdir()
        binary = folder / 'epub-reader'
        subprocess.run([
            compiler, *platform_args, '-std=c11', '-Wall', '-Wextra', '-Werror', '-g',
            '-fsanitize=address,undefined', '-DFOLIO_EPUB_HOST_TEST',
            f'-DFOLIO_SD_ROOT="{sd}"', '-I', str(ROOT / 'main/book'),
            str(ROOT / 'tools/tests/epub_host_runner.c'),
            *(str(ROOT / 'main/book' / name) for name in ('folio_epub.c', 'folio_zip.c', 'folio_xml.c')),
            '-lz', '-o', str(binary),
        ], check=True)
        count = 0

        def write_book(name: str, replacements: dict[str, str | bytes] | None = None, *, compression: int = zipfile.ZIP_DEFLATED) -> Path:
            entries: dict[str, str | bytes] = {
                'META-INF/container.xml': CONTAINER, 'OPS/book.opf': OPF,
                'OPS/nav.xhtml': NAV, 'OPS/Text/one.xhtml': BODY1, 'OPS/Text/two.xhtml': BODY2,
            }
            entries.update(replacements or {})
            path = folder / name
            with zipfile.ZipFile(path, 'w', compression=compression) as archive:
                archive.writestr('mimetype', 'application/epub+zip', compress_type=zipfile.ZIP_STORED)
                for key, value in entries.items():
                    archive.writestr(key, value)
            return path

        def run(path: Path, expected: bool = True) -> tuple[Path | None, str, list[tuple[int, str]]]:
            nonlocal count
            outcome = subprocess.run([str(binary), str(path)], capture_output=True, text=True, timeout=30)
            assert outcome.returncode in (0, 1), (path.name, outcome.returncode, outcome.stderr)
            assert (outcome.returncode == 0) == expected, (path.name, outcome.stdout, outcome.stderr)
            assert 'Sanitizer' not in outcome.stderr and 'runtime error' not in outcome.stderr, outcome.stderr
            count += 1
            if not expected:
                assert outcome.stderr.strip(), 'Failure should report a visible reason'
                return None, '', []
            cache = None
            toc: list[tuple[int, str]] = []
            title = ''
            for line in outcome.stdout.splitlines():
                parts = line.split('\t')
                if parts[0] == 'CACHE': cache = Path(parts[1])
                elif parts[0] == 'TITLE': title = parts[1]
                elif parts[0] == 'TOC': toc.append((int(parts[1]), parts[2]))
            assert cache is not None and cache.is_file()
            text = cache.read_text()
            assert toc == sorted(toc, key=lambda value: value[0])
            assert all(0 <= offset < cache.stat().st_size for offset, _ in toc)
            assert all(cache.read_bytes()[offset:].decode('utf-8') for offset, _ in toc)
            return cache, title, toc

        links = ''.join(f'<a href="#n{i}">{i}</a>' for i in range(32))
        targets = ''.join(f'<p id="n{i}">注释{i}</p>' for i in range(32))
        notes = write_book('notes.epub', {
            'OPS/book.opf': OPF.replace('</manifest>', '<item id="notes" href="Text/notes.xhtml" media-type="application/xhtml+xml"/></manifest>'),
            'OPS/Text/one.xhtml': f'<html><body><aside id="x" hidden="hidden">前置甲</aside><p><a href="#x">甲</a>'
                                  f'<a href="notes.xhtml#cross">乙</a>{links}<a href="#unknown">?</a></p>{targets}</body></html>',
            'OPS/Text/two.xhtml': '<html><body><a href="#x">丙</a><aside id="x">后置丙</aside></body></html>',
            'OPS/Text/notes.xhtml': '<html><body><p><a name="cross"/>跨<em>文件</em>乙</p></body></html>',
        })
        expected = [('甲', '前置甲'), ('乙', '跨文件乙')] + [(str(i), f'注释{i}') for i in range(32)] + [('丙', '后置丙')]
        for attempt in range(3):
            output = subprocess.check_output([str(binary), str(notes)], text=True)
            data = [line.split('\t') for line in output.splitlines()]
            note_cache = Path(next(line[1] for line in data if line[0] == 'CACHE'))
            body = note_cache.read_bytes()
            actual = [(body[int(a):int(b)].decode(), t) for kind, a, b, t in (r for r in data if r[0] == 'NOTE')]
            assert actual == expected, actual
            if attempt == 1:
                Path(str(note_cache) + '.notes').unlink()  # Regenerate a missing sidecar on the next open.
            count += 1

        # Optional notes can produce tokens before their streaming CRC is known.
        damaged = write_book('damaged-notes.epub', {
            'OPS/book.opf': OPF.replace('</manifest>', '<item id="notes" href="Text/notes.xhtml" media-type="application/xhtml+xml"/></manifest>'),
            'OPS/Text/one.xhtml': '<html><body><p><a href="notes.xhtml#cross">甲</a></p></body></html>',
            'OPS/Text/notes.xhtml': '<html><body><p id="cross">optional</p><p>' + 'z' * 530000 + '</p></body></html>',
        }, compression=zipfile.ZIP_STORED)
        output = subprocess.check_output([str(binary), str(damaged)], text=True)
        assert '\toptional\n' in output
        corrupt = bytearray(damaged.read_bytes())
        corrupt[corrupt.index(b'z' * 100) + 520000] = ord('x')
        # Use a new path so a same-size, same-second rewrite cannot reuse the cache.
        damaged_copy = folder / 'bad-crc-notes.epub'
        damaged_copy.write_bytes(corrupt)
        output = subprocess.check_output([str(binary), str(damaged_copy)], text=True)
        assert '\toptional\n' not in output
        count += 2

        linked = write_book('linked.epub', {
            'OPS/Text/one.xhtml': '<html><body><a href="two.xhtml#chapter">目录</a></body></html>',
            'OPS/Text/two.xhtml': '<html><body><section id="chapter"><p>正文<a href="#n">[1]</a>'
                                  '<a href="#fig1"><img src="photo.jpg"/></a>'
                                  '<a epub:type="noteref" href="#z"><img src="icon.jpg"/></a></p>'
                                  '<p id="fig1">图一</p><aside id="n">脚注</aside>'
                                  '<aside id="z">图标</aside></section></body></html>',
        })
        output = subprocess.check_output([str(binary), str(linked)], text=True)
        assert [r.split('\t')[-1] for r in output.splitlines() if r.startswith('NOTE\t')] == ['脚注', '图标'], output
        count += 1

        # Older progress and bookmarks include the hash of these exact bytes.
        # 1.1.2 wrote marker pairs even on unresolved links. Only backlinks
        # inside targets of the first 24 local references were suppressed.
        def old_marker(fragment: str, text: str) -> bytes:
            value = 14695981039346656037
            for byte in fragment.encode():
                value = ((value ^ byte) * 1099511628211) & ((1 << 64) - 1)
            return b'\x1f' + f'{value:016x}'.encode() + text.encode() + b'\x1c'

        references = ''.join(f'<a id="r{i}" href="#n{i}">{i}</a>' for i in range(26))
        backlinks = ''.join(f'<p id="n{i}"><a href="#r{i}">R</a>{i}</p>' for i in range(26))
        special = ['invalid%Q1', 'x' * 150, 'y' * 254, 'z' * 255]
        extra_links = ''.join(f'<a href="#{name}">x</a>' for name in special)
        old = write_book('bookmarked.epub', {
            'OPS/Text/one.xhtml': f'<html><body><p>{references}<a href="two.xhtml#q">Q</a></p>'
                                  f'{backlinks}<p>{extra_links}</p></body></html>',
            'OPS/Text/two.xhtml': '<html><body><p id="q"><a href="#return">back</a>note</p></body></html>',
        })
        old_cache, _, _ = run(old)
        expected_bytes = b''.join(old_marker(f'n{i}', str(i)) for i in range(26)) + b'Q\n'
        expected_bytes += b''.join((b'R' if i < 24 else old_marker(f'r{i}', 'R')) +
                                   f'{i}\n'.encode() for i in range(26))
        expected_bytes += b''.join(old_marker(name, 'x') for name in special[:-1]) + b'x\n'
        expected_bytes += old_marker('return', 'back') + b'note\n'
        assert old_cache.read_bytes() == expected_bytes
        repeated = '<a href="#missing">x</a>' * 4097
        dense = write_book('dense.epub', {
            'OPS/Text/one.xhtml': f'<html><body><p>{repeated}</p></body></html>',
            'OPS/Text/two.xhtml': '<html><body><p>End</p></body></html>',
        })
        dense_cache, _, _ = run(dense)
        assert dense_cache.read_bytes() == old_marker('missing', 'x') * 4097 + b'\nEnd\n'

        good = write_book('basic.epub')
        cache, title, toc = run(good)
        assert cache is not None
        content = cache.read_text()
        assert title == '页间 & 测试'
        assert '你好，世界！ & 书 中' in content
        assert all(hidden not in content for hidden in ('不要显示', '坏样式', '坏脚本', '隐藏正文'))
        assert '[图片] 封面说明' in content
        assert [label for _, label in toc] == ['第一章', '片段', '第二章']
        assert cache.read_bytes()[toc[1][0]:].startswith('片段正文'.encode())
        assert cache.read_bytes()[toc[2][0]:].startswith('完结。'.encode())
        index = Path(str(cache) + '.toc')
        before = index.stat().st_mtime_ns
        assert run(good) == (cache, title, toc)
        assert index.stat().st_mtime_ns == before
        index.write_bytes(index.read_bytes()[:-1])
        assert run(good) == (cache, title, toc)
        cache.write_text('damaged cache')
        repaired, _, _ = run(good)
        assert repaired is not None and repaired.read_text() == content
        good = write_book('basic.epub', {'OPS/Text/two.xhtml': BODY2.replace('完结。', '新的结尾。')})
        changed, _, _ = run(good)
        assert changed != cache
        run(write_book('stored.epub', compression=zipfile.ZIP_STORED))
        legacy = folder / 'legacy-585.epub'
        with zipfile.ZipFile(legacy, 'w', compression=zipfile.ZIP_DEFLATED) as archive:
            archive.writestr('mimetype', 'application/epub+zip\r\n', compress_type=zipfile.ZIP_STORED)
            archive.writestr('META-INF/container.xml', CONTAINER)
            items, spine = [], []
            for i in range(585):
                items.append(f'<item id="c{i}" href="{i}.xhtml" media-type="application/xhtml+xml"/>')
                spine.append(f'<itemref idref="c{i}"/>')
                archive.writestr(f'OPS/{i}.xhtml', f'<html><body><h1>Chapter {i+1}</h1></body></html>')
            archive.writestr('OPS/book.opf', '<package><manifest>' + ''.join(items) +
                             '</manifest><spine>' + ''.join(spine) + '</spine></package>')
        with zipfile.ZipFile(legacy) as archive:
            central = archive.start_dir
        raw = bytearray(legacy.read_bytes())
        raw[6] |= 16
        raw[central + 8] |= 16
        legacy.write_bytes(raw)
        _, _, chapters = run(legacy)
        assert len(chapters) == 585 and chapters[-1][1] == 'Chapter 585'

        class NonSeekable(io.BytesIO):
            def seek(self, *_args: object) -> int:
                raise io.UnsupportedOperation('stream')
        stream = NonSeekable()
        with zipfile.ZipFile(stream, 'w', compression=zipfile.ZIP_DEFLATED) as archive:
            archive.writestr('mimetype', 'application/epub+zip', compress_type=zipfile.ZIP_STORED)
            for key, value in {'META-INF/container.xml': CONTAINER, 'OPS/book.opf': OPF,
                               'OPS/nav.xhtml': NAV, 'OPS/Text/one.xhtml': BODY1, 'OPS/Text/two.xhtml': BODY2}.items():
                archive.writestr(key, value)
        descriptor_book = folder / 'descriptor.epub'
        descriptor_book.write_bytes(stream.getvalue())
        run(descriptor_book)

        # Common repackagers deflate or omit the marker, add ./ prefixes or
        # reserve ZIP64 local sizes even though the directory fits in ZIP32.
        for variant in ('compressed', 'absent', 'wrong', 'dot-prefix', 'small-zip64', 'stream-zip64', 'alias'):
            destination = NonSeekable() if variant == 'stream-zip64' else io.BytesIO()
            with zipfile.ZipFile(good) as source, zipfile.ZipFile(destination, 'w', zipfile.ZIP_DEFLATED) as out:
                for name in source.namelist():
                    if name == 'mimetype' and variant == 'absent': continue
                    value = b'text/plain' if name == 'mimetype' and variant == 'wrong' else source.read(name)
                    member = './' + name if variant == 'dot-prefix' else name
                    with out.open(member, 'w', force_zip64=variant.endswith('zip64')) as stream_out:
                        stream_out.write(value)
                if variant == 'alias': out.writestr('./mimetype', 'application/epub+zip')
            fixture = folder / (variant + '.epub')
            fixture.write_bytes(destination.getvalue())
            run(fixture, variant not in ('wrong', 'alias'))
        resources = {f'OPS/images/{i}.png': b'x' for i in range(3000)}
        extra = ''.join(f'<item id="p{i}" href="images/{i}.png" media-type="image/png"/>' for i in range(3000))
        resources['OPS/book.opf'] = OPF.replace('</manifest>', extra + '</manifest>')
        _, title, chapters = run(write_book('large-manifest.epub', resources))
        assert title == '页间 & 测试' and len(chapters) == 3

        ncx_opf = OPF.replace('href="nav.xhtml" media-type="application/xhtml+xml" properties="nav"', 'href="toc.ncx" media-type="application/x-dtbncx+xml"').replace('<spine>', '<spine toc="nav">')
        ncx = '''<ncx><navMap><navPoint><navLabel><text>主章节</text></navLabel><content src="Text/one.xhtml"/>
        <navPoint><navLabel><text>内章节</text></navLabel><content src="Text/one.xhtml#inside"/></navPoint></navPoint>
        <navPoint><navLabel><text>后章节</text></navLabel><content src="Text/two.xhtml"/></navPoint></navMap></ncx>'''
        _, _, ncx_toc = run(write_book('ncx.epub', {'OPS/book.opf': ncx_opf, 'OPS/toc.ncx': ncx}))
        assert [label for _, label in ncx_toc] == ['主章节', '内章节', '后章节']
        no_nav = OPF.replace('<item id="nav" href="nav.xhtml" media-type="application/xhtml+xml" properties="nav"/>', '')
        _, _, fallback = run(write_book('fallback.epub', {'OPS/book.opf': no_nav}))
        assert [label for _, label in fallback] == ['首章', '末章']
        percent_opf = OPF.replace('href="Text/two.xhtml"', 'href="Text/../Text/tw%6f.xhtml"')
        run(write_book('relative.epub', {'OPS/book.opf': percent_opf}))
        randomizer = random.Random(42)
        long_text = ''.join(chr(0x4E00 + randomizer.randrange(4000)) for _ in range(50000))
        large, _, _ = run(write_book('chunked.epub', {'OPS/Text/one.xhtml': f'<html><body><p>{long_text}</p></body></html>'}))
        assert large is not None and long_text in large.read_text()
        # Exercise both ZIP methods and splits inside UTF-8, entities and tags.
        for method in (zipfile.ZIP_STORED, zipfile.ZIP_DEFLATED):
            body = '<html><body><p>'
            for marker in ('汉字', '&amp;', '<em title=">">跨块</em>', '<!-- <x> -->', '<![CDATA[<字>]]>'):
                body += 'a' * (65536 - len(body.encode()) % 65536 - 1) + marker
            body += '正文' * 100000 + '尾页</p></body></html>'
            path = write_book(f'stream-{method}.epub', {'OPS/Text/one.xhtml': body}, compression=method)
            cache, _, _ = run(path)
            parsed = cache.read_text()
            assert all(marker in parsed for marker in ('汉字', '&', '跨块', '<字>', '正文' * 100000 + '尾页'))
            assert '<x>' not in parsed
            run(path)
            broken = bytearray(path.read_bytes())
            with zipfile.ZipFile(path) as z:
                local = z.getinfo('OPS/Text/one.xhtml').header_offset
            offset = local + 30 + sum(struct.unpack_from('<HH', broken, local+26))
            broken[offset+20] ^= 1
            bad_stream = folder / f'bad-stream-{method}.epub'
            bad_stream.write_bytes(broken)
            run(bad_stream, False)
        # A many-chapter book with a large optional, unreferenced resource.
        items = ''.join(f'<item id="s{i}" href="s{i}.xhtml" media-type="application/xhtml+xml"/>' for i in range(2050))
        spine = ''.join(f'<itemref idref="s{i}"/>' for i in range(2050))
        long_book = {f'OPS/s{i}.xhtml': f'<html><body><p>第{i}页</p></body></html>' for i in range(2050)}
        long_book['OPS/book.opf'] = f'<package><manifest>{items}</manifest><spine>{spine}</spine></package>'
        long_book['OPS/fonts/unused.ttf'] = b'X' * (9 * 1024 * 1024)
        cache, _, toc = run(write_book('long-spine.epub', long_book))
        assert len(toc) == 2050 and '第2049页' in cache.read_text()
        run(write_book('doctype.epub', {'OPS/Text/one.xhtml': '<!DOCTYPE html PUBLIC "-//W3C//DTD XHTML 1.1//EN" "http://www.w3.org/TR/xhtml11/DTD/xhtml11.dtd">' + BODY1}))

        for name, replacements in {
            'traversal-entry': {'../escape.xhtml': 'bad'},
            'absolute-entry': {'/escape.xhtml': 'bad'},
            'backslash-entry': {'OPS\\escape.xhtml': 'bad'},
            'traversal-uri': {'OPS/book.opf': OPF.replace('Text/one.xhtml', '../../escape.xhtml')},
            'remote-uri': {'OPS/book.opf': OPF.replace('Text/one.xhtml', 'https://example.com/read.xhtml')},
            'duplicate-id': {'OPS/book.opf': OPF.replace('id="two"', 'id="one"')},
            'unknown-spine': {'OPS/book.opf': OPF.replace('idref="two"', 'idref="missing"')},
            'empty-spine': {'OPS/book.opf': OPF.replace('<itemref idref="one"/><itemref idref="two"/>', '')},
            'xml-mismatch': {'OPS/Text/one.xhtml': '<html><body><p>bad</body></p></html>'},
            'bad-utf8': {'OPS/Text/one.xhtml': b'<html><body>\xff</body></html>'},
            'nul-xml': {'OPS/Text/one.xhtml': b'<html><body>\x00</body></html>'},
            'entity-attack': {'OPS/Text/one.xhtml': '<!DOCTYPE html [<!ENTITY x "bad">]><html><body>&x;</body></html>'},
            'missing-semicolon': {'OPS/Text/one.xhtml': '<html><body>&amp</body></html>'},
            'bad-scalar': {'OPS/Text/one.xhtml': '<html><body>&#xD800;</body></html>'},
            'encrypted-resource': {'META-INF/encryption.xml': '<encryption/>'},
            'unterminated-stream': {'OPS/Text/one.xhtml': '<html><body>' + 'x' * (512 * 1024) + '</html>'},
            'overdeep': {'OPS/Text/one.xhtml': '<html><body>' + '<div>' * 65 + 'x' + '</div>' * 65 + '</body></html>'},
            'fixed-layout': {'OPS/book.opf': OPF.replace('</metadata>', '<meta property="rendition:layout">pre-paginated</meta></metadata>')},
        }.items():
            run(write_book(name + '.epub', replacements), False)

        original = write_book('mutation-base.epub').read_bytes()
        central = original.index(b'PK\x01\x02')
        def mutate(name: str, data: bytes) -> None:
            path = folder / (name + '.epub')
            path.write_bytes(data)
            run(path, False)
        mismatch = bytearray(original); mismatch[30] ^= 1
        mutate('local-name-mismatch', mismatch)
        mismatch = bytearray(original); mismatch[central + 16] ^= 1
        mutate('central-crc-mismatch', mismatch)
        mismatch = bytearray(original); mismatch[central + 20:central + 24] = struct.pack('<I', 0xFFFFFFFF)
        mutate('zip64-size', mismatch)
        mismatch = bytearray(original); mismatch[6:8] = struct.pack('<H', 1); mismatch[central + 8:central + 10] = struct.pack('<H', 1)
        mutate('encrypted-flag', mismatch)
        mismatch = bytearray(stream.getvalue()); descriptor = mismatch.index(b'PK\x07\x08'); mismatch[descriptor + 4] ^= 1
        mutate('descriptor-crc', mismatch)
        for missing in (1, 10, 21, 80, len(original) // 2):
            mutate('truncated-' + str(missing), original[:-missing])
        assert not list((sd / '.folio/cache').glob('*.tmp')), 'Failed parses must clean temporary output'
        print(f'EPUB regressions passed: {count} fixtures/runs (ASan + UBSan)')


if __name__ == '__main__':
    main()
