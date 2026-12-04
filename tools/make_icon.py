"""make_icon.py: turns the artwork in res/icon.png into the app's icons.

    python tools/make_icon.py [artwork]

The artwork can be PNG, WebP, JPEG or anything else Pillow reads, whatever its
file name says (a WebP saved as icon.png is fine). Without an argument it takes
res/icon.png, or the first res/icon.* there is. Artwork that isn't a real PNG is
rewritten as res/icon.png, so the source in the repository is a PNG.

The artwork is a glass tile on black. This cuts the tile out along its own
outline (the black around it becomes transparent; the dark inside stays), and
writes:

    res/BareSplorer.ico   16-256 px, for the .exe, the window and the taskbar
    res/brand.png         128 px, embedded and drawn next to the wordmark

Needs Pillow. Run it again whenever the artwork changes, then rebuild.
"""
import os
import sys

from PIL import Image, ImageChops, ImageDraw, ImageFilter

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def background(img):
    """The black backdrop as a mask (255 = backdrop), found by flooding inward from the corners
    over near-black pixels. The glass rim is bright all the way round, so the flood stops at it
    and the dark inside of the tile is kept: the cut follows the artwork's own outline."""
    grey = img.convert("L")
    dark = grey.point(lambda v: 255 if v <= 26 else 0)
    w, h = dark.size
    for corner in ((0, 0), (w - 1, 0), (0, h - 1), (w - 1, h - 1)):
        if dark.getpixel(corner) == 255:
            ImageDraw.floodfill(dark, corner, 128)
    return dark.point(lambda v: 255 if v == 128 else 0)


def cut_out(img):
    bg = background(img)
    alpha = ImageChops.invert(bg)
    # Soften the edge a little (the flood's edge is a hard threshold), then square the tile up.
    n0 = max(img.size)
    alpha = alpha.filter(ImageFilter.GaussianBlur(n0 / 700))
    box = alpha.point(lambda v: 255 if v > 8 else 0).getbbox()
    if not box:
        sys.exit("make_icon: couldn't find the tile in the artwork")
    l, t, r, b = box
    side = max(r - l, b - t)
    pad = int(side * 0.02)   # a little room so the rim's glow isn't cut at the edge
    cx, cy = (l + r) / 2, (t + b) / 2
    half = side / 2 + pad
    square = (int(cx - half), int(cy - half), int(cx + half), int(cy + half))
    tile = img.convert("RGBA")
    tile.putalpha(alpha)
    return tile.crop(square)


def find_artwork():
    res = os.path.join(ROOT, "res")
    preferred = os.path.join(res, "icon.png")
    if os.path.exists(preferred):
        return preferred
    for name in sorted(os.listdir(res)):
        if name.lower().startswith("icon.") and name.lower() not in ("icon.ico",):
            return os.path.join(res, name)
    sys.exit("make_icon: save the artwork as " + preferred)


def main():
    src = sys.argv[1] if len(sys.argv) > 1 else find_artwork()
    art = Image.open(src)   # Pillow goes by the bytes, not the extension
    art.load()
    png = os.path.join(ROOT, "res", "icon.png")
    if art.format != "PNG" and (len(sys.argv) <= 1 or os.path.abspath(src) == os.path.abspath(png)):
        art.save(png, "PNG")   # keep the source a real PNG, whatever it arrived as
        print("make_icon: %s was %s; saved it as a PNG" % (os.path.relpath(src, ROOT), art.format))
        if os.path.abspath(src) != os.path.abspath(png):
            os.remove(src)
    tile = cut_out(art.convert("RGB"))
    sizes = [16, 20, 24, 32, 40, 48, 64, 96, 128, 256]
    big = tile.resize((256, 256), Image.LANCZOS)
    big.save(os.path.join(ROOT, "res", "BareSplorer.ico"), sizes=[(s, s) for s in sizes])
    tile.resize((128, 128), Image.LANCZOS).save(os.path.join(ROOT, "res", "brand.png"))
    print("make_icon: wrote res/BareSplorer.ico and res/brand.png from", src)


if __name__ == "__main__":
    main()
