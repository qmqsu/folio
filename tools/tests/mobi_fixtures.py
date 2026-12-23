"""Small original Palm database fixtures for the native reader."""
from pathlib import Path
from struct import pack, pack_into
import sys

folder = Path(sys.argv[1])
folder.mkdir(parents=True, exist_ok=True)


def book(name, blocks, length, compression=1, extra=0, encoding=65001,
         images=(), dictionaries=(), encryption=0, version=6):
    def field(tag, data):
        return pack('>II', tag, len(data) + 8) + data
    metadata = (field(100, '林舟'.encode()) + field(503, '山川笔记'.encode()) +
                field(201, pack('>I', 0)))
    header = bytearray(248)
    pack_into('>HHIHHHH', header, 0, compression, 0, length, len(blocks), 4096, encryption, 0)
    pack_into('>4sIIIII', header, 16, b'MOBI', 232, 2, encoding, 321, version)
    pack_into('>III', header, 108, len(blocks) + 1 if images else 0xffffffff,
              1 + len(blocks) + len(images), len(dictionaries))
    if encoding == 65001:
        pack_into('>I', header, 128, 0x40)
        header += pack('>4sII', b'EXTH', 12 + len(metadata), 3) + metadata
    pack_into('>H', header, 242, extra)
    records = [header, *blocks, *images, *dictionaries]
    pdb = bytearray(78 + len(records) * 8 + 2)
    pdb[60:68] = b'BOOKMOBI'
    pack_into('>H', pdb, 76, len(records))
    for i, data in enumerate(records):
        pack_into('>I', pdb, 78 + 8*i, len(pdb))
        pdb.extend(data)
    (folder / name).write_bytes(pdb)


html = ('<html><head><title>hidden</title></head><body><!-- ignore > me -->'
        '<h2>第一章 山路</h2><p>雪&amp;风&#x3002;</p><style>hidden</style>'
        '<p>转过山口，见到一条河。</p><mbp:pagebreak/><p>河边有人。</p>'
        '<h2>第二章 远山</h2><p>' + '沿小路向前走。' * 96 + '</p></body></html>').encode()
# Split the markup, a Chinese character and an entity across records.
cuts = [0, 4, html.index('山'.encode()) + 1, html.index(b'&amp;') + 2, len(html)]
blocks = [html[a:b] for a, b in zip(cuts, cuts[1:])]
book('Chinese.MoBi', blocks, len(html))
lines = '<p><a filepos="120">第一節 風</a></p><p>第一節 風</p><p>行路。</p><p>第二节 山</p>'.encode()
book('sections.mobi', [lines], len(lines))
text = b'<p>abcabc A</p>'
book('packed.mobi', [b'<p>abc\x80\x18\xc1</p>\x01\x02\x02xy\x83'], len(text), compression=2, extra=3)
book('western.mobi', [b'<p>\x93caf\xe9\x94</p>'], 13, encoding=1252)
cover = (Path(__file__).parent / 'fixtures/cover/gradient-800x1200.jpg').read_bytes()
picture = b'<p>Before</p><img recindex="00001"/><p>After</p>'
book('image.mobi', [picture], len(picture), images=[cover])
huff = bytearray(1304)
pack_into('>4sIII', huff, 0, b'HUFF', 24, 24, 1048)
for i in range(256):
    pack_into('>I', huff, 24 + i*4, 0xff88)
# Phrase zero is literal, phrase one expands two occurrences of zero.
cdic = pack('>4sIIIHHH', b'CDIC', 16, 2, 1, 4, 9, 0x8003) + b'abc' + b'\0\x02\xff\xff'
book('dictionary.mobi', [b'\xfe'], 6, compression=17480, dictionaries=[huff, cdic])
book('cycle.mobi', [b'\xfe'], 6, compression=17480, dictionaries=[huff, cdic[:-2]+b'\xfe\xfe'])
book('encrypted.mobi', [text], len(text), encryption=1)
book('kf8.mobi', [text], len(text), version=8)
book('distance.mobi', [b'\x80\x08'], 3, compression=2)
book('trailing.mobi', [text+b'\xff'], len(text), extra=2)
book('truncated.mobi', [b'\xe4\xb8'], 2)
book('short.mobi', [text], len(text)+15)
bad = bytearray((folder / 'Chinese.MoBi').read_bytes())
pack_into('>I', bad, 86, len(bad)+1)
(folder / 'offset.mobi').write_bytes(bad)
