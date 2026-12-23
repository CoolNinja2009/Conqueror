"""Makes JPEG photos with each of the eight EXIF orientations, for tests of thumbnails and previews.

    python tools/make_orientation_fixture.py <folder> [--many N]

The folder must be new or empty. It gets these files:

- small-1.jpg to small-8.jpg: less than 1 MB. Bare reads a file of this size in full at once.
- large-1.jpg to large-8.jpg: more than 1 MB. Bare shows the thumbnail of the system first.
- wide-6.jpg: a landscape photo from a camera that was on its side.
- bad-0.jpg, bad-9.jpg, bad-cut.jpg: an orientation that is not valid, or EXIF data that stops too early.
- many/ with N small photos (--many), for a measurement of the scroll speed.

Each photo is correct when the arrow points up, the number reads normally and the red corner is at the top left.
Needs Pillow.
"""
import argparse
import os
import sys

from PIL import Image, ImageDraw, ImageFont, ImageOps

# The pixels that a camera stores, so that the orientation turns them back to the upright picture.
STORE = {
    1: None,
    2: Image.Transpose.FLIP_LEFT_RIGHT,
    3: Image.Transpose.ROTATE_180,
    4: Image.Transpose.FLIP_TOP_BOTTOM,
    5: Image.Transpose.TRANSPOSE,
    6: Image.Transpose.ROTATE_90,
    7: Image.Transpose.TRANSVERSE,
    8: Image.Transpose.ROTATE_270,
}


def upright(w, h, label, noise=False):
    im = Image.new("RGB", (w, h), (70, 110, 150))
    if noise:   # makes the file larger than 1 MB
        grain = Image.frombytes("RGB", (w, h), os.urandom(w * h * 3))
        im = Image.blend(im, grain, 0.25)
    d = ImageDraw.Draw(im)
    s = min(w, h)
    c = s // 5
    d.rectangle([0, 0, c, c], fill=(220, 40, 40))
    d.rectangle([w - c, 0, w, c], fill=(40, 180, 70))
    d.rectangle([0, h - c, c, h], fill=(50, 80, 230))
    d.rectangle([w - c, h - c, w, h], fill=(240, 200, 40))
    x, y = w // 2, h // 2
    d.polygon([(x, y - s * 0.42), (x - s * 0.2, y - s * 0.2), (x + s * 0.2, y - s * 0.2)], fill="white")
    d.text((x, y + s * 0.06), label, fill="white", anchor="mm", font=ImageFont.load_default(size=s * 0.42))
    return im


def save(im, path, orientation, stored=None, **kw):
    how = STORE.get(stored or orientation)
    raw = im.transpose(how) if how is not None else im
    exif = Image.Exif()
    exif[0x0112] = orientation
    raw.save(path, "JPEG", exif=exif, **kw)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("folder")
    ap.add_argument("--many", type=int, default=0)
    a = ap.parse_args()
    os.makedirs(a.folder, exist_ok=True)
    if os.listdir(a.folder):
        sys.exit("The folder is not empty: " + a.folder)

    def at(name):
        return os.path.join(a.folder, name)

    for o in range(1, 9):
        small, large = upright(600, 800, str(o)), upright(1500, 2000, str(o), noise=True)
        save(small, at(f"small-{o}.jpg"), o, quality=90)
        save(large, at(f"large-{o}.jpg"), o, quality=92)
        with Image.open(at(f"small-{o}.jpg")) as back:   # the reader of Pillow must agree
            px = ImageOps.exif_transpose(back).convert("RGB").tobytes()[:3]
            assert px[0] > 180 and px[1] < 90, (o, px)
        assert os.path.getsize(at(f"large-{o}.jpg")) > 1 << 20
    save(upright(800, 600, "W"), at("wide-6.jpg"), 6, quality=90)
    for o in (0, 9):
        save(upright(600, 800, "B"), at(f"bad-{o}.jpg"), o, stored=1, quality=90)
    with open(at("small-1.jpg"), "rb") as f:
        data = bytearray(f.read())
    tiff = data.index(b"Exif\0\0") + 6
    big = data[tiff:tiff + 2] == b"MM"
    data[tiff + 4:tiff + 8] = (0x7FFFFFF0).to_bytes(4, "big" if big else "little")   # the directory is outside the file
    with open(at("bad-cut.jpg"), "wb") as f:
        f.write(data)

    if a.many:
        os.makedirs(at("many"))
        shots = []
        for o in range(1, 9):
            save(upright(900, 1200, str(o)), at("shot.tmp"), o, quality=85)
            with open(at("shot.tmp"), "rb") as f:
                shots.append(f.read())
        os.remove(at("shot.tmp"))
        for i in range(a.many):
            with open(os.path.join(a.folder, "many", f"IMG_{i:05d}.jpg"), "wb") as f:
                f.write(shots[i % 8])


if __name__ == "__main__":
    main()
