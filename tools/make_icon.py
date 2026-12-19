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

The .ico files are in the repository. The .png files are made locally (.gitignore keeps them out), and the build
embeds them when they are there.

Needs Pillow, and rsvg-convert (librsvg) or ImageMagick's magick on the PATH to draw the SVG files. Run it again
when the artwork changes, then rebuild.
"""
import io
import os
import shutil
import subprocess
import sys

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
        art.resize((128, 128), Image.LANCZOS).save(brand)
        print("make_icon: wrote %s and %s" % (os.path.relpath(ico, ROOT), os.path.relpath(brand, ROOT)))


if __name__ == "__main__":
    main()
