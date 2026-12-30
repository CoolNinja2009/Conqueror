"""Makes one small file of each format and checks the picture that ConquerorDoc makes of it (src/doc_pic.c).

    python tools/test_pictures.py <build folder> [file or folder ...]

Without files, it makes them in a temporary folder (needs Pillow). With files, it only tells what each one gives: use this for real files.
"--keep <folder>" keeps the made files and pictures.
"""
import base64, io, os, struct, subprocess, sys, tempfile, zipfile, zlib
from concurrent.futures import ThreadPoolExecutor
from PIL import Image, ImageDraw, ImageOps

RED, BLUE = (220, 40, 40), (30, 60, 200)


def art(w, h):
    """Red at the left, blue at the right, so a wrong side or colour shows."""
    im = Image.new('RGB', (w, h), RED)
    ImageDraw.Draw(im).rectangle((w // 2, 0, w, h), fill=BLUE)
    return im


def coded(im, kind='JPEG', **k):
    b = io.BytesIO()
    im.save(b, kind, **k)
    return b.getvalue()


BIG, MID, THUMB = coded(art(3000, 2000)), coded(art(1800, 1200)), coded(art(160, 120))
PNG = coded(art(400, 300), 'PNG')
LOSSLESS = b'\xff\xd8\xff\xc3\x00\x0b\x0e\x07\xd0\x0b\xb8\x01\x01\x11\x00\xff\xda\x00\x08\x01\x01\x00\x01\x00\x00' + bytes(range(1, 250)) * 40 + b'\xff\xd9'


def tiff(ifds, order='<', magic=42, start=b''):
    """ifds: lists of (tag, type, value). A value of bytes goes after the lists, and its offset into the list. ('sub', n) is the offset of list n."""
    e = order
    at, places = 8 + len(start), []
    for d in ifds:
        places.append(at)
        at += 2 + 12 * len(d) + 4
    body, data = b'', b''
    for i, d in enumerate(ifds):
        body += struct.pack(e + 'H', len(d))
        for tag, typ, v in sorted(d, key=lambda x: x[0]):
            count = 1
            if isinstance(v, bytes):
                count, v2 = len(v) if typ == 7 else 1, at + len(data)
                data += v + b'\0' * (len(v) % 2)
                v = v2
            elif isinstance(v, tuple):
                v = places[v[1]]
            body += struct.pack(e + 'HHI', tag, typ, count) + (struct.pack(e + 'HH', v, 0) if typ == 3 else struct.pack(e + 'I', v))
        nxt = places[i + 1] if i + 1 < len(ifds) and ifds[i + 1] and ifds[i + 1][0][0] != 0xFE else 0
        body += struct.pack(e + 'I', nxt)
    return (b'II' if e == '<' else b'MM') + struct.pack(e + 'HI', magic, 8 + len(start)) + start + body + data


def jpg_tags(b):
    return [(0x201, 4, b), (0x202, 4, len(b))]


def strip(b, packed=6):
    return [(0x103, 3, packed), (0x111, 4, b), (0x117, 4, len(b))]


def old_sigma(w=64, h=48):
    """The packed picture of an old X3F. Each code has 8 bits here, so the data are the plain differences."""
    im, rows, starts = art(w, h).tobytes(), b'', []
    for y in range(h):
        r = im[y * w * 3:(y + 1) * w * 3]
        starts.append(len(rows))
        rows += bytes((r[i] - (r[i - 3] if i > 2 else 0)) & 255 for i in range(len(r)))
    sec = b'SECi' + struct.pack('<6I', 0x20000, 2, 11, w, h, 0) + struct.pack('<256I', *(8 << 27 | i for i in range(256)))
    sec += rows + struct.pack('<%dI' % h, *starts)
    return b'FOVb' + bytes(36) + sec + b'SECd' + struct.pack('<IIII4sI', 0x20000, 1, 40, len(sec), b'IMA2', 40 + len(sec))


def kodak(w, h):
    """The packed picture of a DCR, for a width up to 128."""
    im, out = art(w, h), b''
    for y in range(0, h, 2):
        vals, cb, cr, light = [], 0, 0, [0, 0]
        for x in range(0, w, 2):
            r, g, b = (c * 4 for c in im.getpixel((x, y)))
            low = -((b - g + r - g + 2) >> 2)
            for k in (0, 1):
                vals += [g - low - light[k], 0]
                light[k] = g - low
            vals += [b - g - cb, r - g - cr]
            cb, cr = b - g, r - g
        vals += [0] * (-len(vals) % 4)
        size = [abs(v).bit_length() for v in vals]
        out += bytes(size[i] | size[i + 1] << 4 for i in range(0, len(size), 2))
        bits, have = 0, 0
        for v, n in zip(vals, size):
            bits |= (v if v >= 0 else v + (1 << n) - 1) << have
            have += n
        raw = bits.to_bytes((have + 31) // 32 * 4, 'little')
        out += b''.join(raw[i + 1:i + 2] + raw[i:i + 1] for i in range(0, len(raw), 2))
    return tiff([[(0x100, 3, w), (0x101, 3, h), (0x106, 3, 6)] + strip(out, 65000)], '>')


def raws():
    turned = (0x112, 3, 6)
    yield 'canon.cr2', tiff([strip(BIG) + [turned], jpg_tags(THUMB), strip(LOSSLESS)]), (1706, 2560), 'turned'
    yield 'nikon.nef', tiff([[(0x14A, 4, ('at', 1)), (0x112, 3, 1)], [(0xFE, 4, 1)] + jpg_tags(MID)], '>'), (1800, 1200), 'plain'
    yield 'sony.arw', tiff([jpg_tags(MID) + [turned], jpg_tags(THUMB)]), (1200, 1800), 'turned'
    yield 'adobe.dng', tiff([[(0x14A, 4, ('at', 1)), (0x112, 3, 3)], [(0xFE, 4, 1)] + strip(MID, 7)]), (1800, 1200), 'half'
    yield 'panasonic.rw2', tiff([[(0x2E, 7, MID), (0x112, 3, 1)]], magic=0x55), (1800, 1200), 'plain'
    yield 'olympus.orf', tiff([[(0x100, 4, 4000), (0x112, 3, 1)]], magic=0x4F52) + LOSSLESS + b'\xff\xd8\xff\x00junk' + MID + b'end', (1800, 1200), 'plain'
    yield 'pentax.pef', tiff([jpg_tags(THUMB), jpg_tags(MID)], '>'), (1800, 1200), 'plain'
    raf = bytearray(b'FUJIFILMCCD-RAW 0201'.ljust(160, b'\0'))
    raf[84:92] = struct.pack('>II', 160, len(MID))
    yield 'fuji.raf', bytes(raf) + MID + LOSSLESS, (1800, 1200), 'plain'
    cmt = tiff([[turned]])
    cr3 = struct.pack('>I', 24) + b'ftypcrx \0\0\0\1crx isom' + struct.pack('>I', 8 + len(cmt)) + b'CMT1' + cmt
    yield 'canon.cr3', cr3 + b'\0' * 100 + THUMB + b'xx' + MID + LOSSLESS + os.urandom(20000).replace(b'\xff\xd8', b'\0\0'), (1200, 1800), 'turned'
    yield 'sigma.x3f', b'FOVb' + bytes(400) + MID, (1800, 1200), 'plain'
    crw = b'II' + struct.pack('<I', 26) + b'HEAPCCDR' + b'\0' * 12
    crw_data = struct.pack('<IIfi', 1800, 1200, 1.0, 90)
    crw_list = struct.pack('<HHII', 1, 0x1810, len(crw_data), 0) + struct.pack('<I', len(crw_data))
    part = crw_data + crw_list
    crw_body = part + MID
    crw_body += struct.pack('<HHIIHII', 2, 0x300A, len(part), 0, 0x2007, len(MID), len(part)) + struct.pack('<I', len(crw_body))
    yield 'canon.crw', crw + crw_body, (1200, 1800), 'turned'
    yield 'old_sigma.x3f', old_sigma(), (64, 48), 'plain'
    yield 'kodak.dcr', kodak(66, 48), (66, 48), 'plain'
    yield 'kodak.kdc', tiff([[(0x100, 3, 96), (0x101, 3, 64), (0x106, 3, 2), (0x115, 3, 3)] + strip(art(96, 64).tobytes(), 1)], '>'), (96, 64), 'plain'
    yield 'empty.nef', tiff([[(0x100, 4, 4000)]]) + LOSSLESS, None, ''


def zipped(files):
    b = io.BytesIO()
    with zipfile.ZipFile(b, 'w', zipfile.ZIP_DEFLATED) as z:
        for n, d in files.items():
            z.writestr(n, d)
    return b.getvalue()


def rle(row):
    out = b''
    for i in range(0, len(row), 100):
        p = row[i:i + 100]
        out += bytes([257 - len(p), p[0]]) if len(p) > 1 and len(set(p)) == 1 else bytes([len(p) - 1]) + p
    return out


def psd(w, h, big=False, depth=8, mode=3, packed=True):
    im = art(w, h)
    if mode == 4:
        planes = [bytes(255 - (255 - v) for v in c.tobytes()) for c in im.split()] + [b'\xff' * (w * h)]
    else:
        planes = [c.tobytes() for c in im.split()]
    if depth == 16:
        planes = [b''.join(bytes([v, v]) for v in p) for p in planes]
    row = w * depth // 8
    head = struct.pack('>4sH6xHIIHH', b'8BPS', 2 if big else 1, len(planes), h, w, depth, mode) + struct.pack('>II', 0, 0) + bytes(8 if big else 4)
    if not packed:
        return head + b'\0\0' + b''.join(planes)
    rows = [rle(p[i * row:(i + 1) * row]) for p in planes for i in range(h)]
    return head + b'\0\1' + b''.join(struct.pack('>I' if big else '>H', len(r)) for r in rows) + b''.join(rows)


def xcf(w, h, version=11, packed=1, real=False, hidden=False):
    """real: 32-bit floats in linear light. hidden: a green layer on top, in a group that does not show."""
    ptr = '>Q' if version >= 11 else '>I'
    p, size = struct.calcsize(ptr), 16 if real else 4
    head = b'gimp xcf v%03d\0' % version + struct.pack('>III', w, h, 0) + (struct.pack('>I', 600 if real else 150) if version >= 4 else b'')
    head += struct.pack('>IIB', 17, 1, packed) + struct.pack('>II', 0, 0)

    def layer(at, im, shown, *more):
        out = struct.pack('>III', w, h, 1) + struct.pack('>I', 2) + b'a\0' + struct.pack('>III', 6, 4, 255) + struct.pack('>III', 8, 4, shown)
        out += struct.pack('>IIii', 15, 8, 0, 0) + b''.join(more) + struct.pack('>II', 0, 0)
        hier = at + len(out) + p * 2
        level = hier + 12 + 2 * p
        out += struct.pack(ptr, hier) + struct.pack(ptr, 0) + struct.pack('>III', w, h, size) + struct.pack(ptr, level) + struct.pack(ptr, 0) + struct.pack('>II', w, h)
        tiles = []
        for y in range(0, h, 64):
            for x in range(0, w, 64):
                px = im.crop((x, y, min(x + 64, w), min(y + 64, h))).tobytes()
                if real:
                    px = b''.join(struct.pack('>f', c / 255 if i % 4 == 3 else (c / 255) ** 2.2) for i, c in enumerate(px))
                if packed == 2:
                    tiles.append(zlib.compress(px))
                elif packed == 0:
                    tiles.append(px)
                else:
                    rows = b''
                    for c in range(size):
                        q, i = px[c::size], 0
                        while i < len(q):
                            n = 1
                            while i + n < len(q) and q[i + n] == q[i] and n < 3000:
                                n += 1
                            rows += bytes([n - 1, q[i]]) if n <= 127 else b'\x7f' + struct.pack('>H', n) + q[i:i + 1]
                            i += n
                    tiles.append(rows)
        data = at + len(out) + p * (len(tiles) + 1)
        for t in tiles:
            out += struct.pack(ptr, data)
            data += len(t)
        return out + struct.pack(ptr, 0) + b''.join(tiles)

    layers = [(art(w, h).convert('RGBA'), 1)]
    if hidden:
        green = Image.new('RGBA', (w, h), (0, 200, 0, 255))
        layers = [(green, 0, struct.pack('>II', 29, 0), struct.pack('>III', 30, 4, 0)), (green, 1, struct.pack('>IIII', 30, 8, 0, 0))] + layers
    at, places, body = len(head) + p * (len(layers) + 2), b'', b''
    for a in layers:
        places += struct.pack(ptr, at + len(body))
        body += layer(at + len(body), *a)
    return head + places + bytes(p * 2) + body


def ase(w, h):
    px = art(w, h).convert('RGBA').tobytes()
    name = struct.pack('<H', 1) + b'a'
    layer = struct.pack('<HHHHHHB3x', 1, 0, 0, 0, 0, 0, 255) + name
    cel = struct.pack('<HhhBHh5x', 0, 0, 0, 255, 2, 0) + struct.pack('<HH', w, h) + zlib.compress(px)
    chunks = b''.join(struct.pack('<IH', len(c) + 6, t) + c for t, c in ((0x2004, layer), (0x2005, cel)))
    frame = struct.pack('<IHHH2xI', len(chunks) + 16, 0xF1FA, 2, 100, 2) + chunks
    head = struct.pack('<IHHHHHI', 128 + len(frame), 0xA5E0, 1, w, h, 32, 1)
    return head.ljust(128, b'\0') + frame


def cube():
    v = [(x, y, z) for x in (0, 10) for y in (0, 10) for z in (0, 10)]
    q = [(0, 1, 3, 2), (4, 6, 7, 5), (0, 4, 5, 1), (2, 3, 7, 6), (0, 2, 6, 4), (1, 5, 7, 3)]
    return v, q, [t for a, b, c, d in q for t in ((a, b, c), (a, c, d))]


def models():
    v, quads, tris = cube()
    yield 'binary.stl', bytes(80) + struct.pack('<I', 12) + b''.join(struct.pack('<12fH', 0, 0, 0, *v[a], *v[b], *v[c], 0) for a, b, c in tris)
    yield 'text.stl', ('solid a\n' + ''.join('facet normal 0 0 0\nouter loop\n' + ''.join('vertex %g %g %e\n' % v[i] for i in t) + 'endloop\nendfacet\n'
                                             for t in tris) + 'endsolid').encode()
    yield 'a.obj', (''.join('v %g %g %g\n' % p for p in v) + ''.join('f ' + ' '.join('%d/1/1' % (i + 1) for i in q) + '\n' for q in quads)).encode()
    yield 'a.off', ('OFF\n8 6 0\n' + ''.join('%g %g %g\n' % p for p in v) + ''.join('4 %d %d %d %d\n' % q for q in quads)).encode()
    for kind in ('ascii', 'binary_little_endian', 'binary_big_endian'):
        head = f'ply\nformat {kind} 1.0\nelement vertex 8\nproperty float x\nproperty float y\nproperty float z\nproperty uchar red\nproperty uchar green\n' \
               'property uchar blue\nelement face 6\nproperty list uchar int vertex_indices\nend_header\n'
        if kind == 'ascii':
            body = ''.join('%g %g %g 200 90 40\n' % p for p in v) + ''.join('4 %d %d %d %d\n' % q for q in quads)
            yield kind + '.ply', (head + body).encode()
        else:
            e = '<' if 'little' in kind else '>'
            yield kind + '.ply', head.encode() + b''.join(struct.pack(e + '3f3B', *p, 200, 90, 40) for p in v) + b''.join(struct.pack(e + 'B4i', 4, *q) for q in quads)
    import json
    pos, idx = b''.join(struct.pack('<3f', *p) for p in v), b''.join(struct.pack('<3H', *t) for t in tris)
    doc = {'asset': {'version': '2.0'}, 'scenes': [{'nodes': [0]}], 'nodes': [{'mesh': 0, 'rotation': [0, 0.2, 0, 0.98], 'scale': [2, 1, 1]}],
           'meshes': [{'primitives': [{'attributes': {'POSITION': 0}, 'indices': 1, 'material': 0}]}], 'materials': [{'pbrMetallicRoughness': {'baseColorFactor': [0.8, 0.2, 0.1, 1]}}],
           'accessors': [{'bufferView': 0, 'componentType': 5126, 'count': 8, 'type': 'VEC3'}, {'bufferView': 1, 'componentType': 5123, 'count': 36, 'type': 'SCALAR'}],
           'bufferViews': [{'buffer': 0, 'byteOffset': 0, 'byteLength': len(pos)}, {'buffer': 0, 'byteOffset': len(pos), 'byteLength': len(idx)}],
           'buffers': [{'byteLength': len(pos + idx)}]}
    j = json.dumps(doc).encode()
    j += b' ' * (-len(j) % 4)
    b = pos + idx
    yield 'a.glb', struct.pack('<4sII', b'glTF', 2, 28 + len(j) + len(b)) + struct.pack('<I4s', len(j), b'JSON') + j + struct.pack('<I4s', len(b), b'BIN\0') + b
    doc['buffers'][0]['uri'] = 'data:application/octet-stream;base64,' + base64.b64encode(b).decode()
    yield 'a.gltf', json.dumps(doc).encode()
    xml = '<model><resources><object id="1"><mesh><vertices>' + ''.join('<vertex x="%g" y="%g" z="%g"/>' % p for p in v) + '</vertices><triangles>' + \
          ''.join('<triangle v1="%d" v2="%d" v3="%d"/>' % t for t in tris) + '</triangles></mesh></object></resources></model>'
    yield 'plain.3mf', zipped({'3D/3dmodel.model': xml})


def others():
    small = (400, 300)
    for n, d in (('a.psd', psd(700, 500)), ('raw.psd', psd(700, 500, packed=False)), ('deep.psd', psd(300, 200, depth=16)), ('ink.psd', psd(300, 200, mode=4)),
                 ('large.psd', psd(6000, 4000)), ('a.psb', psd(700, 500, big=True))):
        size = {'large.psd': (2000, 1333), 'deep.psd': (300, 200), 'ink.psd': (300, 200)}.get(n, (700, 500))
        yield n, d, size, 'plain'
    for n, a in (('new.xcf', (11, 1)), ('old.xcf', (3, 1)), ('zlib.xcf', (12, 2)), ('flat.xcf', (11, 0)), ('float.xcf', (11, 1, True)), ('hidden.xcf', (11, 1, False, True))):
        yield n, xcf(300, 200, *a), (300, 200), 'plain'
    yield 'a.aseprite', ase(32, 16), (640, 320), 'plain'
    yield 'a.kra', zipped({'mimetype': 'application/x-krita', 'preview.png': coded(art(100, 75), 'PNG'), 'mergedimage.png': PNG}), small, 'plain'
    yield 'a.ora', zipped({'Thumbnails/thumbnail.png': PNG}), small, 'plain'
    yield 'a.sketch', zipped({'previews/preview.png': PNG}), small, 'plain'
    yield 'sliced.3mf', zipped({'Metadata/plate_1.png': PNG, '3D/3dmodel.model': '<model/>'}), small, 'plain'
    yield 'a.pages', zipped({'preview.jpg': coded(art(*small))}), small, 'plain'
    wrong = coded(Image.new('RGB', (50, 50)), 'PNG')
    opf = '<package><metadata><meta name="cover" content="c1"/></metadata><manifest><item id="x" href="i/no.png"/>' \
          '<item id="c1" href="i/the%20cover.png" media-type="image/png"/></manifest></package>'
    box = '<container><rootfiles><rootfile full-path="OEBPS/b.opf"/></rootfiles></container>'
    yield 'a.epub', zipped({'META-INF/container.xml': box, 'OEBPS/b.opf': opf, 'OEBPS/i/no.png': wrong, 'OEBPS/i/the cover.png': PNG}), small, 'plain'
    yield 'a.cbz', zipped({'p10.png': wrong, 'p2.png': PNG, 'p11.png': wrong}), small, 'plain'
    import tarfile
    b = io.BytesIO()
    with tarfile.open(fileobj=b, mode='w', format=tarfile.USTAR_FORMAT) as t:
        for n, d in (('p10.png', wrong), ('p2.png', PNG)):
            i = tarfile.TarInfo(n)
            i.size = len(d)
            t.addfile(i, io.BytesIO(d))
    yield 'a.cbt', b.getvalue(), small, 'plain'
    yield 'a.fb2', b'<FictionBook><coverpage><image l:href="#c.png"/></coverpage><binary id="n">AAAA</binary><binary content-type="image/png" id="c.png">' + \
        base64.encodebytes(PNG) + b'</binary></FictionBook>', small, 'plain'
    rec0 = bytearray(300)
    rec0[20:24], rec0[108:112], rec0[128:132] = struct.pack('>I', 232), struct.pack('>I', 1), struct.pack('>I', 0x40)
    rec0[248:272] = b'EXTH' + struct.pack('>II', 24, 1) + struct.pack('>III', 201, 12, 1)
    recs = [bytes(rec0), THUMB, coded(art(*small))]
    at, table = 78 + 8 * 3 + 2, b''
    for r in recs:
        table += struct.pack('>II', at, 0)
        at += len(r)
    yield 'a.mobi', b'book'.ljust(60, b'\0') + b'BOOKMOBI' + bytes(8) + struct.pack('>H', 3) + table + b'\0\0' + b''.join(recs), small, 'plain'
    yield 'a.icns', b'icns' + struct.pack('>I', 16 + len(PNG)) + b'ic08' + struct.pack('>I', 8 + len(PNG)) + PNG, small, 'plain'
    yield 'a.afphoto', b'\0\xffKA' + os.urandom(3000) + wrong + b'x' * 50 + PNG + b'tail', small, 'plain'
    yield 'a.gcode', b'; thumbnail begin 16x16 40\n; AAAA\n; thumbnail end\n; thumbnail begin 400x300 99\n; ' + \
        base64.encodebytes(PNG).replace(b'\n', b'\n; ') + b'thumbnail end\nG28\n', small, 'plain'
    yield 'qoi.gcode', b'; thumbnail_QOI begin 640x480 40\n; cW9pZgAA\n; thumbnail_QOI end\n; thumbnail begin 400x300 99\n; ' + \
        base64.encodebytes(PNG).replace(b'\n', b'\n; ') + b'thumbnail end\nG28\n', small, 'plain'
    yield 'none.gcode', b'G28\nG1 X0\n', None, ''
    bgra = art(64, 48).convert('RGBA').transpose(Image.Transpose.FLIP_TOP_BOTTOM).tobytes()
    yield 'a.blend', b'BLENDER-v300' + b'REND' + struct.pack('<IQII', 4, 0, 0, 1) + b'abcd' + b'TEST' + struct.pack('<IQII', len(bgra) + 8, 0, 0, 1) + \
        struct.pack('<II', 64, 48) + bgra, (64, 48), 'plain'
    yield 'new.blend', b'BLENDER17-01v0500' + b'TEST' + struct.pack('<IQQQ', 0, 0, len(bgra) + 8, 1) + struct.pack('<II', 64, 48) + bgra, (64, 48), 'plain'
    thumb = base64.encodebytes(coded(art(*small))).replace(b'\n', b'&#xA;')
    yield 'a.indd', os.urandom(70000) + b'<xmpGImg:image>' + thumb + b'</xmpGImg:image>', small, 'plain'
    dib = art(32, 32).transpose(Image.Transpose.FLIP_TOP_BOTTOM).convert('RGBA').tobytes('raw', 'BGRA')
    cur = struct.pack('<IIIHHIIIIII', 40, 32, 64, 1, 32, 0, 0, 0, 0, 0, 0) + dib + bytes(128)
    yield 'a.cur', struct.pack('<HHH', 0, 2, 1) + struct.pack('<BBBBHHII', 32, 32, 0, 0, 0, 0, len(cur), 22) + cur, (32, 32), 'plain'
    yield 'broken.psd', psd(700, 500)[:5000], (700, 500), 'any'
    for n in ('junk.psd', 'junk.xcf', 'junk.glb', 'junk.stl', 'junk.cr2', 'junk.epub', 'junk.ttf', 'junk.pdf', 'junk.ase', 'junk.icns', 'junk.mobi'):
        yield n, os.urandom(9000), None, ''
    fonts = os.path.join(os.environ.get('WINDIR', ''), 'Fonts')
    for n in ('arial.ttf', 'segmdl2.ttf', 'cambria.ttc'):
        if os.path.isfile(os.path.join(fonts, n)):
            yield n, open(os.path.join(fonts, n), 'rb').read(), (960, 720), 'any'


def helper(build):
    for p in ('bin/Release/ConquerorDoc.exe', 'bin/ConquerorDoc'):
        if os.path.isfile(os.path.join(build, p)):
            return os.path.abspath(os.path.join(build, p))
    sys.exit('ConquerorDoc is not in ' + build)


def near(a, b):
    return all(abs(x - y) < 40 for x, y in zip(a, b))


def main():
    args = sys.argv[1:]
    keep = None
    if '--keep' in args:
        i = args.index('--keep')
        keep = args[i + 1]
        del args[i:i + 2]
    if not args:
        sys.exit(__doc__)
    exe = helper(args[0])

    def make(src, dest):
        if os.path.exists(dest):
            os.remove(dest)
        r = subprocess.run([exe, 'picture', src, dest], capture_output=True, timeout=60)
        return r.returncode

    root = keep or tempfile.mkdtemp(prefix='conqueror-pictures-')
    os.makedirs(root, exist_ok=True)
    if len(args) > 1:
        todo = []
        for a in args[1:]:
            todo += [os.path.join(d, f) for d, _, fs in os.walk(a) for f in fs] if os.path.isdir(a) else [a]
        for n, p in enumerate(todo):
            dest = os.path.join(root, f'{n}-{os.path.basename(p)}.png')
            code = make(p, dest)
            print(f'{Image.open(dest).size if code == 0 else "nothing"}  code {code}  {p}')
        return 0
    cases = list(raws()) + list(others()) + [(n, d, (960, 720), 'model') for n, d in models()]

    def check(case):
        name, data, size, look = case
        src, dest = os.path.join(root, name), os.path.join(root, name + '.png')
        with open(src, 'wb') as f:
            f.write(data)
        code = make(src, dest)
        if size is None:
            return name, code == 2, f'code {code}, not 2'
        if code:
            return name, False, f'code {code}'
        im = ImageOps.exif_transpose(Image.open(dest)).convert('RGBA')
        im = Image.alpha_composite(Image.new('RGBA', im.size, 'white'), im).convert('RGB')   # a transparency that is wrong shows
        if im.size != size:
            return name, False, f'{im.size}, not {size}'
        w, h = im.size
        left, right, top, end = (im.getpixel(p) for p in ((w // 8, h // 2), (w * 7 // 8, h // 2), (w // 2, h // 8), (w // 2, h * 7 // 8)))
        good = {'plain': near(left, RED) and near(right, BLUE), 'half': near(left, BLUE) and near(right, RED),
                'turned': near(top, RED) and near(end, BLUE), 'model': not near(im.getpixel((w // 2, h // 2)), im.getpixel((5, h // 2))), 'any': True}[look]
        return name, good, f'wrong picture: {left} {right} {top} {end}'

    bad = 0
    with ThreadPoolExecutor(6) as pool:
        for name, ok, why in pool.map(check, cases):
            if not ok:
                bad += 1
                print('FAILED ', name, why)
    print(f'{len(cases) - bad} of {len(cases)} pictures are correct')
    if not keep:
        import shutil
        shutil.rmtree(root, ignore_errors=True)
    return 1 if bad else 0


sys.exit(main())
