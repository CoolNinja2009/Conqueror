# Writes glyphs.json: the outlines of Archivo at nine points of its width and weight axes, and of Caveat at one.
# engine.js mixes the nine outlines, so each letter of the video can change its width and weight in each frame.
#
#   python promo\launch\glyphs.py <folder with the fonts> <glyphs.json>
import json
import pathlib
import sys

from fontTools.pens.recordingPen import DecomposingRecordingPen
from fontTools.ttLib import TTFont

FONTS, OUT = pathlib.Path(sys.argv[1]), sys.argv[2]
CHARS = ''.join(chr(c) for c in range(32, 127)) + '\u2019\u2026\u00b7'


def outline(font, gs, ch, upm):
    name = font.getBestCmap().get(ord(ch))
    if not name:
        return None
    pen = DecomposingRecordingPen(gs)
    gs[name].draw(pen)
    ops = []
    for op, args in pen.value:
        if op == 'qCurveTo' and args[-1] is None:   # a contour with no on-curve point
            raise SystemExit(f'{ch}: not supported')
        ops.append([op[0]] + [round(v / upm, 5) for p in args for v in p])
    return [round(gs[name].width / upm, 5), ops]


out = {}
f = TTFont(FONTS / 'Archivo-Variable.ttf')
upm = f['head'].unitsPerEm
W, G = [62, 100, 125], [100, 600, 900]
data = {}
for ch in CHARS:
    m = [outline(f, f.getGlyphSet(location=dict(wdth=w, wght=g)), ch, upm) for w in W for g in G]
    if m[0]:
        shape = [[len(o) for o in x[1]] for x in m]
        assert all(s == shape[0] for s in shape), ch
        data[ch] = m
out['archivo'] = dict(wdth=W, wght=G, g=data)
f = TTFont(FONTS / 'Caveat-Variable.ttf')
upm = f['head'].unitsPerEm
gs = f.getGlyphSet(location=dict(wght=620))
out['caveat'] = dict(wdth=[100], wght=[600], g={c: [o] for c in CHARS if (o := outline(f, gs, c, upm))})
json.dump(out, open(OUT, 'w'), separators=(',', ':'))
print({k: len(v['g']) for k, v in out.items()})
