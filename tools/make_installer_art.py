"""make_installer_art.py: the setup wizard's pictures, drawn from the app icon.

    python tools/make_installer_art.py <output folder>

Writes, at twice the size NSIS lays out at 96 DPI so they stay sharp on high-DPI screens:

    welcome.bmp   328 x 628   the Welcome and Finish pages' left panel
    header.bmp    300 x 114   the top right of the other pages

Reads res/BareSplorer.ico (make it with tools/make_icon.py). Needs Pillow. CMake runs this when it
configures; without Pillow the wizard uses NSIS's own pictures.
"""
import os
import sys

from PIL import Image, ImageDraw, ImageFilter, ImageFont

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def icon(size):
    ico = Image.open(os.path.join(ROOT, "res", "BareSplorer.ico"))
    ico.size = max(ico.info["sizes"])   # the 256 px image
    return ico.convert("RGBA").resize((size, size), Image.LANCZOS)


def font(size, bold):
    for name in ("segoeuib.ttf" if bold else "segoeui.ttf", "arialbd.ttf" if bold else "arial.ttf"):
        try:
            return ImageFont.truetype(os.path.join(os.environ.get("WINDIR", r"C:\Windows"), "Fonts", name), size)
        except OSError:
            pass
    return ImageFont.load_default()


def welcome(path):
    """Night glass: a deep blue that lightens upward, a soft glow behind the icon, the name below it."""
    w, h = 328, 628
    img = Image.new("RGB", (w, h))
    px = img.load()
    top, bottom = (34, 52, 92), (11, 16, 30)
    for y in range(h):
        t = y / (h - 1)
        c = tuple(round(top[i] + (bottom[i] - top[i]) * t) for i in range(3))
        for x in range(w):
            px[x, y] = c
    glow = Image.new("L", (w, h), 0)
    ImageDraw.Draw(glow).ellipse((w / 2 - 150, 120, w / 2 + 150, 420), fill=120)
    glow = glow.filter(ImageFilter.GaussianBlur(60))
    img = Image.composite(Image.new("RGB", (w, h), (92, 140, 230)), img, glow)

    s = 176
    ic = icon(s)
    shadow = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    shadow.paste((0, 0, 0, 150), (w // 2 - s // 2, 196 + 14), ic.getchannel("A").point(lambda a: a))
    shadow = shadow.filter(ImageFilter.GaussianBlur(14))
    img = Image.alpha_composite(img.convert("RGBA"), shadow)
    img.alpha_composite(ic, (w // 2 - s // 2, 196))

    d = ImageDraw.Draw(img)
    f = font(38, True)
    text = "BareSplorer"
    tw = d.textlength(text, font=f)
    d.text(((w - tw) / 2, 404), text, font=f, fill=(244, 247, 252))
    f2 = font(22, False)
    sub = "File manager"
    sw = d.textlength(sub, font=f2)
    d.text(((w - sw) / 2, 456), sub, font=f2, fill=(160, 178, 210))
    img.convert("RGB").save(path)


def header(path):
    """The icon on the page's own white, at the right where NSIS puts it."""
    w, h = 300, 114
    img = Image.new("RGBA", (w, h), (255, 255, 255, 255))
    s = 92
    img.alpha_composite(icon(s), (w - s - 14, (h - s) // 2))
    img.convert("RGB").save(path)


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, "build-msvc", "installer")
    os.makedirs(out, exist_ok=True)
    welcome(os.path.join(out, "welcome.bmp"))
    header(os.path.join(out, "header.bmp"))
    print("installer art in", out)


if __name__ == "__main__":
    main()
