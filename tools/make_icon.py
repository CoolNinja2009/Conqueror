"""make_icon.py: makes the app icons from the artwork in res/icon/.

    python tools/make_icon.py

The artwork is one SVG file for each app icon: res/icon/graphite.svg, amber.svg and teal.svg. Graphite is the
icon of the program file. Settings > Appearance > App icon (or :icon amber) puts another one on the window.

For each SVG file, the tool writes:

    res/Conqueror.ico          graphite, 16-256 px: the .exe, the window and the taskbar
    res/Conqueror-amber.ico    amber, the same sizes
    res/Conqueror-teal.ico     teal, the same sizes
    res/brand.png              graphite, 128 px: drawn beside the wordmark in the sidebar
    res/brand-amber.png        amber, 128 px
    res/brand-teal.png         teal, 128 px

The .ico and the brand .png files are in the repository. A build without the brand images shows no app icon in the
sidebar, so keep them there.

Needs Pillow, and rsvg-convert (librsvg) or ImageMagick's magick on the PATH to draw the SVG files. Run it again
when the artwork changes, then rebuild.
"""
import io
import os
import shutil
import subprocess
import sys
import tempfile

from PIL import Image

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ICONS = [("graphite", ""), ("amber", "-amber"), ("teal", "-teal")]   # the name and the suffix of its files
ICO_SIZES = [16, 20, 24, 32, 40, 48, 64, 96, 128, 256]
DRAW = 1024   # draw the artwork this large, then scale it down for each size


def draw(svg):
    """The SVG file as a DRAW x DRAW RGBA image, with a transparent background."""
    rsvg = shutil.which("rsvg-convert")
    if rsvg:
        cmd = [rsvg, "-w", str(DRAW), "-h", str(DRAW), "-f", "png", svg]
    else:
        magick = shutil.which("magick")
        if not magick:
            sys.exit("make_icon: install rsvg-convert (librsvg) or ImageMagick to draw the SVG artwork")
        cmd = [magick, "-background", "none", "-density", "1200", svg, "-resize", "%dx%d" % (DRAW, DRAW), "png:-"]
    out = subprocess.run(cmd, check=True, capture_output=True).stdout
    img = Image.open(io.BytesIO(out))
    img.load()
    return img.convert("RGBA")


# The brand image is small and lies on a dark or a light panel. The back of the graphite folder is almost black there,
# so the brand image has a lighter one.
BRAND_COLOURS = {"#3E424A": "#8E96A6", "#2A2D33": "#5E6675", "#A3A8B2": "#D9DEE8", "#727884": "#A2AAB9"}


def brand_art(svg):
    """The artwork for the sidebar: the lighter colours, cropped to a square around the drawing."""
    with open(svg, encoding="utf-8") as f:
        text = f.read()
    for old, new in BRAND_COLOURS.items():
        text = text.replace(old, new)
    with tempfile.TemporaryDirectory() as tmp:
        path = os.path.join(tmp, "brand.svg")
        with open(path, "w", encoding="utf-8") as f:
            f.write(text)
        art = draw(path)
    x0, y0, x1, y1 = art.getbbox()
    side = max(x1 - x0, y1 - y0)
    x, y = (x0 + x1 - side) // 2, (y0 + y1 - side) // 2
    return art.crop((x, y, x + side, y + side))


def main():
    res = os.path.join(ROOT, "res")
    for name, suffix in ICONS:
        svg = os.path.join(res, "icon", name + ".svg")
        if not os.path.exists(svg):
            sys.exit("make_icon: " + os.path.relpath(svg, ROOT) + " is missing")
        art = draw(svg)
        # Scale each size from the large drawing, so that small sizes stay sharp (not scaled from 256).
        frames = [art.resize((s, s), Image.LANCZOS) for s in ICO_SIZES]
        ico = os.path.join(res, "Conqueror%s.ico" % suffix)
        frames[-1].save(ico, sizes=[(s, s) for s in ICO_SIZES], append_images=frames[:-1])
        brand = os.path.join(res, "brand%s.png" % suffix)
        brand_art(svg).resize((128, 128), Image.LANCZOS).save(brand)
        print("make_icon: wrote %s and %s" % (os.path.relpath(ico, ROOT), os.path.relpath(brand, ROOT)))


if __name__ == "__main__":
    main()
