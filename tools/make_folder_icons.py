"""make_folder_icons.py: draws Conqueror's folder, drive and place icons and packs them into res/icons.pack.

    python tools/make_folder_icons.py [--preview out.png]

The art is vector (SVG written here) and rsvg-convert renders it at 256 px. The pack holds three kinds of picture:

    base/<colour>   a folder with no emblem, RGBA (the folder colours of the icon picker)
    emb/<name>      an emblem as an 8-bit mask, placed where it sits on the front of a folder
    tile/<colour>   a rounded tile in a colour, RGBA (the "Colourful" style's small icons)
    glyph/<name>    an emblem as an 8-bit mask, larger and bolder, placed where it sits on a tile
    obj/<name>      a whole icon, RGBA: drives, This PC, Network, Home

src/icons.c puts a folder and an emblem together at run time (the emblem is pressed into the folder: a darker
fill and a light edge below it), so every colour goes with every emblem. In the "Colourful" style, a small icon with an emblem is a tile with
the glyph on it in white (or dark, on a light tile), because an emblem on a folder is too small to see at
16 to 32 px. --preview writes a sheet of the
results, put together the same way, to check the art.

Needs Pillow, numpy and rsvg-convert (MSYS2: mingw-w64-x86_64-librsvg). Run it again after a change to the
art, then rebuild. The pack is checked in, so a build does not need these tools.
"""
import colorsys
import io
import math
import os
import struct
import subprocess
import sys
import tempfile

import numpy as np
from PIL import Image

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SIZE = 256

# ---- colour -------------------------------------------------------------------------------------------------

def hx(c):
    c = c.lstrip("#")
    return tuple(int(c[i:i + 2], 16) / 255 for i in (0, 2, 4))


def to_hex(rgb):
    return "#%02X%02X%02X" % tuple(max(0, min(255, round(v * 255))) for v in rgb)


def shade(c, dl=0.0, ds=0.0):
    h, l, s = colorsys.rgb_to_hls(*hx(c))
    return to_hex(colorsys.hls_to_rgb(h, max(0, min(1, l + dl)), max(0, min(1, s + ds))))


# The folder colours. Each is the front of the folder at its middle; the rest is worked out from it.
COLOURS = [
    ("blue", "#4BA9F5", "Blue"),
    ("sky", "#5AC8FA", "Sky"),
    ("teal", "#3CC5BE", "Teal"),
    ("mint", "#4CD08A", "Mint"),
    ("green", "#5CBF4A", "Green"),
    ("yellow", "#F7C844", "Yellow"),
    ("orange", "#FF9F2E", "Orange"),
    ("red", "#FF5B52", "Red"),
    ("pink", "#FF6FA6", "Pink"),
    ("purple", "#B67BEA", "Purple"),
    ("indigo", "#6E7BF2", "Indigo"),
    ("brown", "#C29467", "Brown"),
    ("graphite", "#8E96A3", "Graphite"),
    ("silver", "#D9DEE5", "Silver"),
    ("midnight", "#3B4254", "Midnight"),
]


def palette(front):
    """Front top, front bottom, back top, back bottom, emblem top, emblem bottom, rim."""
    return dict(
        ft=shade(front, +0.12, +0.04), fb=shade(front, -0.05, +0.02),
        bt=shade(front, -0.04, +0.02), bb=shade(front, -0.16, +0.04),
        et=shade(front, -0.20, +0.06), eb=shade(front, -0.12, +0.06),
        rim=shade(front, -0.26, 0),
    )


# ---- the folder ----------------------------------------------------------------------------------------------

# The front panel (where the emblem goes) and the emblem's box, in the 256 px picture.
FRONT_Y = 86
EMB = (83, 107, 90)   # x, y, size of the 24-unit emblem grid


def folder_svg(front, paper=True):
    p = palette(front)
    back = ("M18 62 Q18 40 40 40 L86 40 Q96 40 103 47 L109 53 Q114 58 122 58 L216 58 Q238 58 238 80 "
            "L238 200 Q238 218 220 218 L36 218 Q18 218 18 200 Z")
    frontp = f"M18 {FRONT_Y + 16} Q18 {FRONT_Y} 34 {FRONT_Y} L222 {FRONT_Y} Q238 {FRONT_Y} 238 {FRONT_Y + 16} " \
             "L238 202 Q238 218 222 218 L34 218 Q18 218 18 202 Z"
    sheets = ""
    if paper:
        sheets = (
            '<rect x="34" y="64" width="188" height="70" rx="7" fill="url(#paper2)"/>'
            '<rect x="28" y="72" width="200" height="70" rx="7" fill="url(#paper)"/>'
        )
    return f'''<svg xmlns="http://www.w3.org/2000/svg" width="{SIZE}" height="{SIZE}" viewBox="0 0 256 256">
<defs>
  <linearGradient id="back" x1="0" y1="40" x2="0" y2="218" gradientUnits="userSpaceOnUse">
    <stop offset="0" stop-color="{p['bt']}"/><stop offset="1" stop-color="{p['bb']}"/></linearGradient>
  <linearGradient id="front" x1="0" y1="{FRONT_Y}" x2="0" y2="218" gradientUnits="userSpaceOnUse">
    <stop offset="0" stop-color="{p['ft']}"/><stop offset="1" stop-color="{p['fb']}"/></linearGradient>
  <linearGradient id="sheen" x1="0" y1="{FRONT_Y}" x2="0" y2="150" gradientUnits="userSpaceOnUse">
    <stop offset="0" stop-color="#FFFFFF" stop-opacity="0.22"/><stop offset="1" stop-color="#FFFFFF" stop-opacity="0"/></linearGradient>
  <linearGradient id="paper" x1="0" y1="72" x2="0" y2="110" gradientUnits="userSpaceOnUse">
    <stop offset="0" stop-color="#FFFFFF"/><stop offset="1" stop-color="#E9EDF2"/></linearGradient>
  <linearGradient id="paper2" x1="0" y1="64" x2="0" y2="100" gradientUnits="userSpaceOnUse">
    <stop offset="0" stop-color="#F4F6F9"/><stop offset="1" stop-color="#D9DFE6"/></linearGradient>
  <filter id="soft" x="-20%" y="-20%" width="140%" height="160%"><feGaussianBlur stdDeviation="6"/></filter>
  <filter id="tight" x="-10%" y="-10%" width="120%" height="130%"><feGaussianBlur stdDeviation="1.6"/></filter>
  <filter id="lift" x="-10%" y="-30%" width="120%" height="160%"><feGaussianBlur stdDeviation="2.2"/></filter>
  <clipPath id="frontclip"><path d="{frontp}"/></clipPath>
</defs>
<!-- the shadow under the folder: a wide soft one and a tight one where it meets the ground -->
<rect x="30" y="186" width="196" height="40" rx="20" fill="#000" opacity="0.30" filter="url(#soft)"/>
<rect x="24" y="206" width="208" height="16" rx="8" fill="#000" opacity="0.22" filter="url(#tight)"/>
<path d="{back}" fill="url(#back)"/>
<path d="{back}" fill="none" stroke="{p['rim']}" stroke-opacity="0.35" stroke-width="1"/>
<path d="M40 41 L86 41 Q95 41 101 47.5" fill="none" stroke="#FFFFFF" stroke-opacity="0.35" stroke-width="1.5" stroke-linecap="round"/>
{sheets}
<!-- the front lifts off what is behind it -->
<path d="{frontp}" transform="translate(0 -3)" fill="#000" opacity="0.16" filter="url(#lift)"/>
<path d="{frontp}" fill="url(#front)"/>
<g clip-path="url(#frontclip)">
  <rect x="18" y="{FRONT_Y}" width="220" height="70" fill="url(#sheen)"/>
  <path d="M18 {FRONT_Y + 1.25} L238 {FRONT_Y + 1.25}" stroke="#FFFFFF" stroke-opacity="0.65" stroke-width="2.5"/>
  <path d="M18 216.5 L238 216.5" stroke="{p['rim']}" stroke-opacity="0.35" stroke-width="3"/>
</g>
<path d="{frontp}" fill="none" stroke="{p['rim']}" stroke-opacity="0.30" stroke-width="1"/>
</svg>'''


# ---- the tile: the small icon of the "Colourful" style --------------------------------------------------------

TILE = (14, 228)    # x (and y) and size of the tile in the 256 px picture
GLYPH = (46, 164)   # x (and y) and size of the 24-unit grid on a tile
GLYPH_PEN = 2.7     # bolder than an emblem's pen, for 16 px


def squircle(x, s, n=5.0, steps=180):
    """A superellipse: the continuous corners of an app icon."""
    c, r = x + s / 2, s / 2
    pts = []
    for i in range(steps):
        t = 2 * math.pi * i / steps
        ct, st = math.cos(t), math.sin(t)
        pts.append("%.2f %.2f" % (c + r * math.copysign(abs(ct) ** (2 / n), ct),
                                  c + r * math.copysign(abs(st) ** (2 / n), st)))
    return "M" + " L".join(pts) + " Z"


def glyph_colour(front):
    """White on a tile, or a dark grey on a light tile (yellow, silver)."""
    r, g, b = hx(front)
    return "#FFFFFF" if 0.2126 * r + 0.7152 * g + 0.0722 * b < 0.72 else "#3A3F4A"


def tile_svg(front):
    x, s = TILE
    sq = squircle(x, s)
    top, bottom, rim = shade(front, +0.05, +0.04), shade(front, -0.09, +0.04), shade(front, -0.28, 0)
    return f'''<svg xmlns="http://www.w3.org/2000/svg" width="{SIZE}" height="{SIZE}" viewBox="0 0 256 256">
<defs>
  <linearGradient id="g" x1="0" y1="{x}" x2="0" y2="{x + s}" gradientUnits="userSpaceOnUse">
    <stop offset="0" stop-color="{top}"/><stop offset="1" stop-color="{bottom}"/></linearGradient>
  <linearGradient id="sheen" x1="0" y1="{x}" x2="0" y2="{x + s * 0.55}" gradientUnits="userSpaceOnUse">
    <stop offset="0" stop-color="#FFFFFF" stop-opacity="0.20"/><stop offset="1" stop-color="#FFFFFF" stop-opacity="0"/></linearGradient>
  <clipPath id="c"><path d="{sq}"/></clipPath>
</defs>
<path d="{sq}" fill="url(#g)"/>
<g clip-path="url(#c)">
  <rect x="0" y="0" width="256" height="{x + s * 0.55}" fill="url(#sheen)"/>
  <path d="{sq}" transform="translate(0 3)" fill="none" stroke="#FFFFFF" stroke-opacity="0.30" stroke-width="5"/>
</g>
<path d="{sq}" fill="none" stroke="{rim}" stroke-opacity="0.35" stroke-width="3"/>
</svg>'''


# The colour of each known folder in the "Colourful" style (its key in shell_places, and a colour).
PLACES = [("desktop", "indigo"), ("downloads", "green"), ("documents", "blue"), ("pictures", "orange"),
          ("music", "pink"), ("videos", "purple")]


# ---- emblems: a 24-unit grid, drawn with a 2-unit round pen ---------------------------------------------------
# A shape with fill="pen" is filled; everything else is a line.

def gear(cx=12, cy=12, r_out=9.2, r_in=7.0, teeth=8, hole=2.8):
    pts = []
    for i in range(teeth * 4):
        a = (i / (teeth * 4)) * 2 * math.pi - math.pi / 2
        r = r_out if (i % 4) in (1, 2) else r_in
        pts.append((cx + r * math.cos(a), cy + r * math.sin(a)))
    d = "M" + " L".join(f"{x:.2f} {y:.2f}" for x, y in pts) + " Z"
    return f'<path d="{d}"/><circle cx="{cx}" cy="{cy}" r="{hole}"/>'


def sun():
    rays = []
    for i in range(8):
        a = i * math.pi / 4
        x1, y1 = 12 + 7.2 * math.cos(a), 12 + 7.2 * math.sin(a)
        x2, y2 = 12 + 9.6 * math.cos(a), 12 + 9.6 * math.sin(a)
        rays.append(f"M{x1:.2f} {y1:.2f}L{x2:.2f} {y2:.2f}")
    return f'<circle cx="12" cy="12" r="4.2"/><path d="{"".join(rays)}"/>'


def sparkle(cx, cy, r, w=0.28):
    k = r * w
    return (f'<path fill="pen" d="M{cx} {cy - r} Q{cx + k} {cy - k} {cx + r} {cy} Q{cx + k} {cy + k} {cx} {cy + r} '
            f'Q{cx - k} {cy + k} {cx - r} {cy} Q{cx - k} {cy - k} {cx} {cy - r} Z"/>')


EMBLEMS = [
    # name, label, category, art
    # places
    ("desktop", "Desktop", "Places", '<rect x="3" y="4" width="18" height="12.5" rx="2.2"/><path d="M8.5 20.5h7M12 16.5v4"/>'),
    ("downloads", "Downloads", "Places", '<path d="M12 3.5v12M6.5 10.5l5.5 5.5 5.5-5.5M5 20.5h14"/>'),
    ("documents", "Documents", "Places", '<path d="M7 3h6.5L19 8.5V19a2 2 0 0 1-2 2H7a2 2 0 0 1-2-2V5a2 2 0 0 1 2-2z"/><path d="M13.5 3v5.5H19M9 13h6M9 17h6"/>'),
    ("pictures", "Pictures", "Places", '<rect x="3" y="4.5" width="18" height="15" rx="2.5"/><circle cx="8.5" cy="9.5" r="1.7"/><path d="M20.5 16l-4.5-4.5-8.5 8"/>'),
    ("music", "Music", "Places", '<path d="M9 18V5.5l11-2.2V16"/><circle cx="6.3" cy="18" r="2.7" fill="pen"/><circle cx="17.3" cy="16" r="2.7" fill="pen"/>'),
    ("videos", "Videos", "Places", '<rect x="2.5" y="6" width="13.5" height="12" rx="2.5"/><path d="M16 10.3l5.5-3.3v10l-5.5-3.3z"/>'),
    ("home", "Home", "Places", '<path d="M3.5 11L12 3.8 20.5 11"/><path d="M5.5 9.5V19a1.5 1.5 0 0 0 1.5 1.5h3V15h4v5.5h3a1.5 1.5 0 0 0 1.5-1.5V9.5"/>'),
    ("person", "Person", "Places", '<circle cx="12" cy="8" r="4"/><path d="M4 20.5c0-4.2 3.6-6.8 8-6.8s8 2.6 8 6.8"/>'),
    ("people", "People", "Places", '<circle cx="9" cy="8" r="3.5"/><path d="M2.5 20c0-3.6 2.9-6 6.5-6s6.5 2.4 6.5 6"/><circle cx="17" cy="9" r="2.6"/><path d="M17.5 14c2.5.2 4 2 4 4.5"/>'),
    ("cloud", "Cloud", "Places", '<path d="M7 19.5a4.6 4.6 0 0 1-.7-9.1A6.2 6.2 0 0 1 18.2 9 5.2 5.2 0 0 1 17.5 19.5z"/>'),
    ("star", "Favourites", "Places", '<path d="M12 3l2.7 5.6 6.1.9-4.4 4.3 1 6.1L12 17l-5.5 2.9 1-6.1L3.2 9.5l6.1-.9z"/>'),
    ("heart", "Heart", "Places", '<path d="M12 20s-8.5-4.9-8.5-10.8A4.6 4.6 0 0 1 12 6.8a4.6 4.6 0 0 1 8.5 2.4C20.5 15.1 12 20 12 20z"/>'),
    ("clock", "Recent", "Places", '<circle cx="12" cy="12" r="9"/><path d="M12 7v5l3.2 2.2"/>'),
    ("archive", "Archive", "Places", '<rect x="3" y="4" width="18" height="5" rx="1.5"/><path d="M5 9v9.5A1.5 1.5 0 0 0 6.5 20h11a1.5 1.5 0 0 0 1.5-1.5V9M10 13h4"/>'),
    ("trash", "Bin", "Places", '<path d="M4 6.5h16M9.5 3.5h5M6 6.5l.9 12.6A1.5 1.5 0 0 0 8.4 20.5h7.2a1.5 1.5 0 0 0 1.5-1.4L18 6.5M10 10.5v6M14 10.5v6"/>'),
    ("upload", "Upload", "Places", '<path d="M12 16.5v-12M6.5 9.5L12 4l5.5 5.5M5 20.5h14"/>'),
    ("sync", "Sync", "Places", '<path d="M19.5 10.5A7.8 7.8 0 0 0 5.6 7.4M4.5 3.5v4.2h4.2M4.5 13.5a7.8 7.8 0 0 0 13.9 3.1M19.5 20.5v-4.2h-4.2"/>'),
    ("backup", "Backups", "Places", '<path d="M4 12a8 8 0 1 0 2.4-5.7L4 8.7M4 4v4.7h4.7M12 8v4.5l3 1.8"/>'),
    # work
    ("briefcase", "Work", "Work", '<rect x="3" y="7" width="18" height="13" rx="2.5"/><path d="M9 7V5.5A1.5 1.5 0 0 1 10.5 4h3A1.5 1.5 0 0 1 15 5.5V7M3 12.5h18"/>'),
    ("chart", "Chart", "Work", '<path d="M4 20.5h16M7 16.5v-4M12 16.5V7M17 16.5v-7"/>'),
    ("pie", "Report", "Work", '<path d="M12 3a9 9 0 1 0 9 9h-9z"/><path d="M15 3.5A8 8 0 0 1 20.5 9H15z" fill="pen"/>'),
    ("calendar", "Calendar", "Work", '<rect x="3" y="5" width="18" height="16" rx="2.5"/><path d="M3 10h18M8 3v4M16 3v4"/><circle cx="8" cy="14.5" r="1" fill="pen"/><circle cx="12" cy="14.5" r="1" fill="pen"/><circle cx="16" cy="14.5" r="1" fill="pen"/>'),
    ("checklist", "Tasks", "Work", '<rect x="4.5" y="4.5" width="15" height="17" rx="2.5"/><path d="M9 3h6v3H9zM8.5 13l2.3 2.3 4.7-4.7"/>'),
    ("mail", "Mail", "Work", '<rect x="3" y="5" width="18" height="14" rx="2.5"/><path d="M4 7l8 6 8-6"/>'),
    ("inbox", "Inbox", "Work", '<path d="M3 13l2.6-7.4A1.5 1.5 0 0 1 7 4.5h10a1.5 1.5 0 0 1 1.4 1.1L21 13v5.5a1.5 1.5 0 0 1-1.5 1.5h-15A1.5 1.5 0 0 1 3 18.5z"/><path d="M3 13h5l1.5 2.5h5L16 13h5"/>'),
    ("presentation", "Slides", "Work", '<path d="M3 4h18M4.5 4v10a1.5 1.5 0 0 0 1.5 1.5h12a1.5 1.5 0 0 0 1.5-1.5V4M12 15.5v3M8 21l4-2.5 4 2.5"/>'),
    ("coins", "Money", "Work", '<ellipse cx="12" cy="6" rx="7" ry="2.8"/><path d="M5 6v6c0 1.6 3.1 2.8 7 2.8s7-1.2 7-2.8V6M5 12v6c0 1.6 3.1 2.8 7 2.8s7-1.2 7-2.8v-6"/>'),
    ("wallet", "Wallet", "Work", '<path d="M5 6.5A2.5 2.5 0 0 1 7.5 4H17v3"/><rect x="3.5" y="7" width="17" height="13" rx="2.5"/><path d="M15.5 13.5h2"/>'),
    ("receipt", "Receipts", "Work", '<path d="M6 3h12v18l-3-2-3 2-3-2-3 2z"/><path d="M9 8h6M9 12h6M9 16h3"/>'),
    ("bank", "Bank", "Work", '<path d="M3 9.5L12 4l9 5.5M5.5 10.5v7M9.8 10.5v7M14.2 10.5v7M18.5 10.5v7M3 20.5h18"/>'),
    ("pencil", "Drafts", "Work", '<path d="M15 4.5l4.5 4.5L9 19.5H4.5V15z"/><path d="M12.8 6.7l4.5 4.5"/>'),
    ("lightbulb", "Ideas", "Work", '<path d="M9 18h6M10 21h4"/><path d="M12 3a6 6 0 0 0-3.6 10.8c.7.6 1.1 1.3 1.1 2.2h5c0-.9.4-1.6 1.1-2.2A6 6 0 0 0 12 3z"/>'),
    ("target", "Goals", "Work", '<circle cx="12" cy="12" r="9"/><circle cx="12" cy="12" r="5"/><circle cx="12" cy="12" r="1.6" fill="pen"/>'),
    ("rocket", "Projects", "Work", '<path d="M12 2.8c3.2 2.2 4.8 5.6 4.8 9.6l-2 3.6H9.2l-2-3.6c0-4 1.6-7.4 4.8-9.6z"/><circle cx="12" cy="10" r="1.8"/><path d="M7.4 13.2L4.5 16l1.2 3.6 3.6-3.4M16.6 13.2l2.9 2.8-1.2 3.6-3.6-3.4M10.5 19.5L12 21.5l1.5-2"/>'),
    ("flag", "Flag", "Work", '<path d="M5 21V4M5 4.5h11.5l-2.2 4.2 2.2 4.3H5"/>'),
    ("tag", "Tag", "Work", '<path d="M3.5 12.2V5A1.5 1.5 0 0 1 5 3.5h7.2l8.6 8.6a1.5 1.5 0 0 1 0 2.1l-6.6 6.6a1.5 1.5 0 0 1-2.1 0z"/><circle cx="8.3" cy="8.3" r="1.6" fill="pen"/>'),
    ("paperclip", "Attachments", "Work", '<path d="M20 11.5l-8.3 8.3a5 5 0 0 1-7-7l8.6-8.6a3.4 3.4 0 0 1 4.8 4.8l-8.6 8.5a1.8 1.8 0 0 1-2.5-2.5L15 7"/>'),
    ("bookmark", "Bookmarks", "Work", '<path d="M6.5 3.5h11a1 1 0 0 1 1 1v16.5L12 16.5 5.5 21V4.5a1 1 0 0 1 1-1z"/>'),
    ("chat", "Chat", "Work", '<path d="M4.5 4.5h15A1.5 1.5 0 0 1 21 6v9.5a1.5 1.5 0 0 1-1.5 1.5H11l-5 4v-4H4.5A1.5 1.5 0 0 1 3 15.5V6a1.5 1.5 0 0 1 1.5-1.5z"/>'),
    ("box", "Packages", "Work", '<path d="M3.5 7.5L12 3.2l8.5 4.3v9L12 20.8l-8.5-4.3z"/><path d="M3.5 7.5L12 11.8l8.5-4.3M12 11.8v9M7.8 5.3l8.5 4.3"/>'),
    ("hourglass", "Pending", "Work", '<path d="M6 3h12M6 21h12M7.5 3v3.5c0 2 4.5 3.8 4.5 5.5s-4.5 3.5-4.5 5.5V21M16.5 3v3.5c0 2-4.5 3.8-4.5 5.5s4.5 3.5 4.5 5.5V21"/>'),
    # creative
    ("palette", "Design", "Creative", '<path d="M12 3a9 9 0 0 0 0 18c1.4 0 2.1-1 2.1-2 0-1.4-1.4-2-1.4-3.4 0-1 .8-1.6 2-1.6h2.3a4 4 0 0 0 4-4C21 6 17 3 12 3z"/><circle cx="7.5" cy="11" r="1.4" fill="pen"/><circle cx="10" cy="7" r="1.4" fill="pen"/><circle cx="15" cy="7.3" r="1.4" fill="pen"/>'),
    ("brush", "Art", "Creative", '<path d="M19 3.2a2 2 0 0 1 2.8 2.8L13.5 14.3l-2.8-2.8z"/><path d="M9.5 13.5c-2 0-3.4 1.5-3.4 3.4 0 1.6-1 2.6-2.6 2.6 1.3 1 3 1.5 4.6 1.5 2.9 0 4.8-2 4.8-4.6z"/>'),
    ("vector", "Vector", "Creative", '<rect x="3" y="3" width="5" height="5" rx="1"/><rect x="16" y="16" width="5" height="5" rx="1"/><path d="M8 5.5h5.5a5 5 0 0 1 5 5V16"/>'),
    ("camera", "Photos", "Creative", '<path d="M4.5 7.5h2.8l1.8-2.6A1 1 0 0 1 10 4.5h4a1 1 0 0 1 .9.4l1.8 2.6h2.8A1.5 1.5 0 0 1 21 9v9.5a1.5 1.5 0 0 1-1.5 1.5h-15A1.5 1.5 0 0 1 3 18.5V9a1.5 1.5 0 0 1 1.5-1.5z"/><circle cx="12" cy="13.5" r="3.6"/>'),
    ("film", "Films", "Creative", '<rect x="3" y="3" width="18" height="18" rx="2.5"/><path d="M7.5 3v18M16.5 3v18M3 8h4.5M3 12h18M3 16h4.5M16.5 8H21M16.5 16H21"/>'),
    ("clapper", "Clips", "Creative", '<path d="M3.5 9.5h17v9A1.5 1.5 0 0 1 19 20H5a1.5 1.5 0 0 1-1.5-1.5z"/><path d="M3.3 9.4L2.8 6.5A1.5 1.5 0 0 1 4 4.8L17.6 2.5a1.5 1.5 0 0 1 1.7 1.2l.4 2.4zM8 4.2l2.4 3.8M13.5 3.3l2.4 3.8"/>'),
    ("headphones", "Audio", "Creative", '<path d="M4 15.5V12a8 8 0 0 1 16 0v3.5"/><rect x="3" y="14" width="5" height="7" rx="2" fill="pen"/><rect x="16" y="14" width="5" height="7" rx="2" fill="pen"/>'),
    ("mic", "Recordings", "Creative", '<rect x="9" y="3" width="6" height="11" rx="3"/><path d="M5.5 11a6.5 6.5 0 0 0 13 0M12 17.5v3.5M9 21h6"/>'),
    ("podcast", "Podcasts", "Creative", '<circle cx="12" cy="10.5" r="2.2" fill="pen"/><path d="M8.4 14.3a5 5 0 1 1 7.2 0M5.8 17a8.6 8.6 0 1 1 12.4 0M12 14v7"/>'),
    ("guitar", "Instruments", "Creative", '<path d="M14.5 9.5l5.5-5.5M18.5 2.5l3 3"/><path d="M13.2 10.8a3.4 3.4 0 0 0-4.8-.2c-.8.8-.6 1.9-1.6 2.3-1.4.6-3 .4-3.8 1.8-1 1.7.4 4.3 2.4 5.4 2 1.1 4.6 1 5.4-.9.5-1.3.1-2.6 1-3.5.9-.9 2-.7 2.2-1.9.3-1.1-.3-2.3-.8-3z"/><circle cx="9.5" cy="15" r="1.2" fill="pen"/>'),
    ("sparkles", "Magic", "Creative", sparkle(10, 11, 7.5) + sparkle(18.3, 5.2, 3.3) + sparkle(18.2, 18.2, 2.6)),
    ("crown", "Best", "Creative", '<path d="M3.5 8l4.3 4L12 5l4.2 7 4.3-4-1.8 11.5H5.3z"/>'),
    ("gem", "Gems", "Creative", '<path d="M6.5 4h11l3.8 5.2L12 20.5 2.7 9.2z"/><path d="M2.7 9.2h18.6M9.3 4L8 9.2l4 11.3 4-11.3L14.7 4"/>'),
    ("tv", "Shows", "Creative", '<rect x="3" y="6" width="18" height="12.5" rx="2.2"/><path d="M8.5 21.5h7M8.5 2.5l3.5 3.5 3.5-3.5"/>'),
    ("book", "Books", "Creative", '<path d="M12 6.5C10 4.8 7 4.2 3.5 4.5v14c3.5-.3 6.5.3 8.5 2 2-1.7 5-2.3 8.5-2v-14c-3.5-.3-6.5.3-8.5 2zM12 6.5v14"/>'),
    ("quote", "Writing", "Creative", '<path fill="pen" d="M4 17.5v-5.2c0-4 1.9-6.6 5.6-7.8l.8 1.6c-2 .9-3.1 2.4-3.2 4.4H10v7zM13.5 17.5v-5.2c0-4 1.9-6.6 5.6-7.8l.8 1.6c-2 .9-3.1 2.4-3.2 4.4h2.8v7z"/>'),
    # tech
    ("code", "Code", "Tech", '<path d="M8 6.5L2.5 12 8 17.5M16 6.5l5.5 5.5-5.5 5.5M13.8 4l-3.6 16"/>'),
    ("terminal", "Terminal", "Tech", '<rect x="2.5" y="4" width="19" height="16" rx="2.5"/><path d="M6.5 9l3 3-3 3M12 15h5.5"/>'),
    ("gear", "Settings", "Tech", gear()),
    ("chip", "Hardware", "Tech", '<rect x="5.5" y="5.5" width="13" height="13" rx="2"/><rect x="9.3" y="9.3" width="5.4" height="5.4" rx="1" fill="pen"/><path d="M9 2.5v3M15 2.5v3M9 18.5v3M15 18.5v3M2.5 9h3M2.5 15h3M18.5 9h3M18.5 15h3"/>'),
    ("database", "Data", "Tech", '<ellipse cx="12" cy="5.5" rx="7.5" ry="2.8"/><path d="M4.5 5.5v13c0 1.5 3.4 2.8 7.5 2.8s7.5-1.3 7.5-2.8v-13M4.5 12c0 1.5 3.4 2.8 7.5 2.8s7.5-1.3 7.5-2.8"/>'),
    ("server", "Servers", "Tech", '<rect x="3" y="3.5" width="18" height="7.5" rx="2"/><rect x="3" y="13" width="18" height="7.5" rx="2"/><circle cx="7" cy="7.25" r="1.1" fill="pen"/><circle cx="7" cy="16.75" r="1.1" fill="pen"/><path d="M11 7.25h6M11 16.75h6"/>'),
    ("branch", "Repos", "Tech", '<circle cx="6" cy="5" r="2.3"/><circle cx="6" cy="19" r="2.3"/><circle cx="18" cy="7" r="2.3"/><path d="M6 7.3v9.4M18 9.3c0 5.2-7 3.7-11.3 7.8"/>'),
    ("bug", "Bugs", "Tech", '<rect x="7" y="7" width="10" height="13.5" rx="5"/><path d="M9.2 7.4a2.8 2.8 0 0 1 5.6 0M12 11v9.5M3 13.5h4M17 13.5h4M4 8.5l3 1.8M20 8.5l-3 1.8M4 19.5l3-2M20 19.5l-3-2"/>'),
    ("cube", "3D", "Tech", '<path d="M12 2.8l8 4.6v9.2l-8 4.6-8-4.6V7.4z"/><path d="M4 7.4l8 4.6 8-4.6M12 12v9.2"/>'),
    ("globe", "Web", "Tech", '<circle cx="12" cy="12" r="9"/><path d="M3 12h18M12 3c2.5 2.5 3.8 5.5 3.8 9s-1.3 6.5-3.8 9c-2.5-2.5-3.8-5.5-3.8-9S9.5 5.5 12 3z"/>'),
    ("wifi", "Network", "Tech", '<path d="M2.5 9.2a14 14 0 0 1 19 0M5.6 12.6a9.4 9.4 0 0 1 12.8 0M8.7 16a4.9 4.9 0 0 1 6.6 0"/><circle cx="12" cy="19.4" r="1.5" fill="pen"/>'),
    ("phone", "Phone", "Tech", '<rect x="6.5" y="2.5" width="11" height="19" rx="2.8"/><path d="M10.8 18.5h2.4"/>'),
    ("laptop", "Laptop", "Tech", '<rect x="4.5" y="5" width="15" height="10.5" rx="1.5"/><path d="M2 19h20"/>'),
    ("gamepad", "Games", "Tech", '<path d="M7.2 7h9.6a5 5 0 0 1 4.8 6.3l-1 3.8a2.6 2.6 0 0 1-4.5 1L14.5 16h-5l-1.6 2.1a2.6 2.6 0 0 1-4.5-1l-1-3.8A5 5 0 0 1 7.2 7z"/><path d="M7.8 9.7v4.2M5.7 11.8h4.2"/><circle cx="15.8" cy="10.6" r="1.1" fill="pen"/><circle cx="17.9" cy="12.9" r="1.1" fill="pen"/>'),
    ("lock", "Private", "Tech", '<rect x="4.5" y="10" width="15" height="11" rx="2.5"/><path d="M8 10V7a4 4 0 0 1 8 0v3"/><circle cx="12" cy="15.5" r="1.4" fill="pen"/>'),
    ("key", "Keys", "Tech", '<circle cx="8" cy="15.5" r="4.5"/><path d="M11.2 12.3L20 3.5M16.3 7.2l2.6 2.6M13.8 9.7l2 2"/>'),
    ("shield", "Secure", "Tech", '<path d="M12 2.8l8 3.2v6c0 4.6-3.4 8.3-8 9.2-4.6-.9-8-4.6-8-9.2V6z"/><path d="M8.5 12l2.5 2.5 4.5-5"/>'),
    ("bolt", "Fast", "Tech", '<path d="M13.5 2.5L4.5 13.5H12l-1.5 8 9-11H12z"/>'),
    ("link", "Links", "Tech", '<path d="M10 14a4.4 4.4 0 0 0 6.3 0l3.2-3.2a4.4 4.4 0 0 0-6.3-6.3l-1.1 1.1M14 10a4.4 4.4 0 0 0-6.3 0l-3.2 3.2a4.4 4.4 0 0 0 6.3 6.3l1.1-1.1"/>'),
    ("flask", "Science", "Tech", '<path d="M9 3h6M10 3v6.2L4.6 18.4A1.8 1.8 0 0 0 6.2 21h11.6a1.8 1.8 0 0 0 1.6-2.6L14 9.2V3M7.3 15h9.4"/>'),
    ("eye", "Watch", "Tech", '<path d="M2.5 12S6 5.5 12 5.5 21.5 12 21.5 12 18 18.5 12 18.5 2.5 12 2.5 12z"/><circle cx="12" cy="12" r="3" fill="pen"/>'),
    # life
    ("plane", "Travel", "Life", '<path d="M12 2.5c.9 0 1.5.8 1.5 1.8V10l7.5 4.5v2.2l-7.5-2.4v4.4l2.5 1.8v1.8L12 21.2l-4 1.1v-1.8l2.5-1.8v-4.4L3 16.7v-2.2L10.5 10V4.3c0-1 .6-1.8 1.5-1.8z"/>'),
    ("car", "Car", "Life", '<path d="M5.5 12l1.8-4.6A2 2 0 0 1 9.2 6h5.6a2 2 0 0 1 1.9 1.4L18.5 12"/><rect x="3" y="12" width="18" height="6" rx="2"/><path d="M5.5 18v2M18.5 18v2"/><circle cx="7.3" cy="15" r="1.1" fill="pen"/><circle cx="16.7" cy="15" r="1.1" fill="pen"/>'),
    ("map", "Maps", "Life", '<path d="M3 6.2L9 4l6 2.2L21 4v13.8L15 20l-6-2.2L3 20z"/><path d="M9 4v13.8M15 6.2V20"/>'),
    ("pin", "Places", "Life", '<path d="M12 21.2s-7-6.1-7-11.7a7 7 0 0 1 14 0c0 5.6-7 11.7-7 11.7z"/><circle cx="12" cy="9.5" r="2.5"/>'),
    ("graduation", "School", "Life", '<path d="M2 9l10-5 10 5-10 5z"/><path d="M6 11.2v4.8c2.2 2.3 9.8 2.3 12 0v-4.8M21 9.5v5"/>'),
    ("leaf", "Nature", "Life", '<path d="M5 19C5 10.5 10 4.5 20 4c0 10-6 15-15 15z"/><path d="M5 19c3-4 6.2-7 10-9.5"/>'),
    ("tree", "Outdoors", "Life", '<path d="M12 2.8l6 8h-3.2l4.2 6.2H5l4.2-6.2H6z"/><path d="M12 17v4.2"/>'),
    ("mountain", "Landscapes", "Life", '<path d="M2.5 19.5l6-9.5 4 5.8 3-4.3 6 8z"/><circle cx="17" cy="6.3" r="2.1"/>'),
    ("sun", "Summer", "Life", sun()),
    ("moon", "Night", "Life", '<path d="M20.2 14.6A8.4 8.4 0 0 1 9.4 3.8a8.4 8.4 0 1 0 10.8 10.8z"/>'),
    ("snowflake", "Winter", "Life", '<path d="M12 2.5v19M3.8 7.2l16.4 9.6M3.8 16.8l16.4-9.6M9.5 3.8L12 6.3l2.5-2.5M9.5 20.2L12 17.7l2.5 2.5M3.4 10.3l3.4.9-.9 3.4M20.6 13.7l-3.4-.9.9-3.4M5.9 9.4l.9 3.4M18.1 14.6l-.9-3.4"/>'),
    ("umbrella", "Weather", "Life", '<path d="M3 12a9 9 0 0 1 18 0z"/><path d="M12 12v6.5a2 2 0 0 1-4 0M12 3v-.5"/>'),
    ("coffee", "Coffee", "Life", '<path d="M4 9h13v4.5a5.5 5.5 0 0 1-5.5 5.5h-2A5.5 5.5 0 0 1 4 13.5z"/><path d="M17 10h1.3a2.6 2.6 0 0 1 0 5.2H17M8 2.8v3M12 2.8v3M4 21.5h13"/>'),
    ("food", "Recipes", "Life", '<path d="M7 3v7.5a2 2 0 0 0 2 2V21M11 3v7.5a2 2 0 0 1-2 2M9 3v5.5M17 21V3c-2.3 1.1-3.7 3.8-3.7 7.2 0 2 1.5 3.3 3.7 3.3"/>'),
    ("gift", "Gifts", "Life", '<rect x="3" y="8" width="18" height="4.2" rx="1"/><path d="M4.8 12.2v7.3A1.5 1.5 0 0 0 6.3 21h11.4a1.5 1.5 0 0 0 1.5-1.5v-7.3M12 8v13M12 8S10.5 3 7.8 3.6C5.5 4.1 6.7 7.6 12 8zM12 8s1.5-5 4.2-4.4C18.5 4.1 17.3 7.6 12 8z"/>'),
    ("bag", "Shopping", "Life", '<path d="M5 8h14l-1 12.1a1.5 1.5 0 0 1-1.5 1.4h-9A1.5 1.5 0 0 1 6 20.1z"/><path d="M9 10.5V7a3 3 0 0 1 6 0v3.5"/>'),
    ("cart", "Orders", "Life", '<path d="M2.5 4h2.6l2.3 11h10.9l2.2-8H6.2"/><circle cx="9" cy="19.5" r="1.6" fill="pen"/><circle cx="17" cy="19.5" r="1.6" fill="pen"/>'),
    ("dumbbell", "Fitness", "Life", '<path d="M6.5 6v12M17.5 6v12M3.5 9v6M20.5 9v6M6.5 12h11"/>'),
    ("trophy", "Awards", "Life", '<path d="M7 4h10v5a5 5 0 0 1-10 0z"/><path d="M7 6H4.5a1 1 0 0 0-1 1 4 4 0 0 0 4 4M17 6h2.5a1 1 0 0 1 1 1 4 4 0 0 1-4 4M12 14v3.5M8 21h8M9.5 21l.5-3.5h4l.5 3.5"/>'),
    ("health", "Health", "Life", '<path d="M2.5 12.5h4.3l2.2-5 3.6 10 2.4-5h6.5"/>'),
    ("medkit", "Medical", "Life", '<rect x="3" y="7" width="18" height="13.5" rx="2.5"/><path d="M9 7V5.5A1.5 1.5 0 0 1 10.5 4h3A1.5 1.5 0 0 1 15 5.5V7M12 10.5v6.5M8.7 13.75h6.6"/>'),
    ("paw", "Pets", "Life", '<ellipse cx="12" cy="16" rx="4.6" ry="4" fill="pen"/><ellipse cx="5.6" cy="11.4" rx="1.9" ry="2.4" fill="pen"/><ellipse cx="9.4" cy="6.6" rx="1.9" ry="2.5" fill="pen"/><ellipse cx="14.6" cy="6.6" rx="1.9" ry="2.5" fill="pen"/><ellipse cx="18.4" cy="11.4" rx="1.9" ry="2.4" fill="pen"/>'),
    ("smile", "Fun", "Life", '<circle cx="12" cy="12" r="9"/><path d="M8.3 14.3a4.6 4.6 0 0 0 7.4 0"/><circle cx="9" cy="9.8" r="1.2" fill="pen"/><circle cx="15" cy="9.8" r="1.2" fill="pen"/>'),
    ("baby", "Family", "Life", '<circle cx="12" cy="13" r="8"/><path d="M12 5c-1.6-1.5-.2-3 1.4-2.4M9.3 16a3.6 3.6 0 0 0 5.4 0"/><circle cx="9.3" cy="12" r="1.1" fill="pen"/><circle cx="14.7" cy="12" r="1.1" fill="pen"/>'),
    ("flame", "Hot", "Life", '<path d="M12 21.2c-4 0-7-2.8-7-6.7 0-3.6 2.6-5.4 3.7-8.8.4 1.6 1.4 2.8 2.6 3.5.3-2.8 1.8-5.4 4.4-6.8.2 3 1.6 4.6 2.8 6.3 1.2 1.7 1.5 3.4 1.5 5.4 0 4-3 7.1-8 7.1z"/>'),
    # marks
    ("check", "Done", "Marks", '<circle cx="12" cy="12" r="9"/><path d="M7.8 12.4l2.8 2.8 5.6-5.6"/>'),
    ("alert", "Important", "Marks", '<path d="M10.3 4.3a2 2 0 0 1 3.4 0l7.6 13.2a2 2 0 0 1-1.7 3H4.4a2 2 0 0 1-1.7-3z"/><path d="M12 9.5v4.5"/><circle cx="12" cy="17.2" r="1.2" fill="pen"/>'),
    ("question", "Unsorted", "Marks", '<circle cx="12" cy="12" r="9"/><path d="M9.4 9.3a2.7 2.7 0 0 1 5.2.9c0 1.8-2.6 2.4-2.6 4"/><circle cx="12" cy="17.2" r="1.2" fill="pen"/>'),
    ("plus", "New", "Marks", '<circle cx="12" cy="12" r="9"/><path d="M12 7.5v9M7.5 12h9"/>'),
    ("number1", "First", "Marks", '<circle cx="12" cy="12" r="9"/><path d="M10 8.5l2.6-1.6V17M9.6 17h5.4"/>'),
    ("infinity", "Forever", "Marks", '<path d="M12 12c-2-2.6-3.6-4-5.6-4a4 4 0 0 0 0 8c2 0 3.6-1.4 5.6-4zm0 0c2 2.6 3.6 4 5.6 4a4 4 0 0 0 0-8c-2 0-3.6 1.4-5.6 4z"/>'),
]

# Whole icons, drawn in full colour. The drive is a slab of brushed aluminium seen from a little above.

DRIVE_BODY = '''
<defs>
  <linearGradient id="top" x1="0" y1="78" x2="0" y2="132" gradientUnits="userSpaceOnUse">
    <stop offset="0" stop-color="{t0}"/><stop offset="1" stop-color="{t1}"/></linearGradient>
  <linearGradient id="face" x1="0" y1="130" x2="0" y2="190" gradientUnits="userSpaceOnUse">
    <stop offset="0" stop-color="{f0}"/><stop offset="1" stop-color="{f1}"/></linearGradient>
  <linearGradient id="brush" x1="20" y1="0" x2="236" y2="0" gradientUnits="userSpaceOnUse">
    <stop offset="0" stop-color="#FFFFFF" stop-opacity="0"/><stop offset="0.35" stop-color="#FFFFFF" stop-opacity="0.35"/>
    <stop offset="0.6" stop-color="#FFFFFF" stop-opacity="0.08"/><stop offset="1" stop-color="#FFFFFF" stop-opacity="0.25"/></linearGradient>
  <radialGradient id="led" cx="0.5" cy="0.5" r="0.5"><stop offset="0" stop-color="#FFFFFF"/>
    <stop offset="0.35" stop-color="{led}"/><stop offset="1" stop-color="{led}" stop-opacity="0"/></radialGradient>
  <filter id="soft" x="-20%" y="-40%" width="140%" height="180%"><feGaussianBlur stdDeviation="7"/></filter>
  <filter id="tight" x="-10%" y="-40%" width="120%" height="180%"><feGaussianBlur stdDeviation="2"/></filter>
</defs>
<rect x="34" y="168" width="188" height="36" rx="18" fill="#000" opacity="0.32" filter="url(#soft)"/>
<rect x="26" y="182" width="204" height="14" rx="7" fill="#000" opacity="0.25" filter="url(#tight)"/>
<path d="M44 80 L212 80 Q226 80 232 92 L240 130 L240 172 Q240 190 222 190 L34 190 Q16 190 16 172 L16 130 L24 92 Q30 80 44 80 Z" fill="url(#face)"/>
<path d="M44 80 L212 80 Q226 80 232 92 L240 130 Q240 136 232 136 L24 136 Q16 136 16 130 L24 92 Q30 80 44 80 Z" fill="url(#top)"/>
<path d="M44 80 L212 80 Q226 80 232 92 L240 130 Q240 136 232 136 L24 136 Q16 136 16 130 L24 92 Q30 80 44 80 Z" fill="url(#brush)"/>
<path d="M46 81.5 L210 81.5" stroke="#FFFFFF" stroke-opacity="0.8" stroke-width="2" stroke-linecap="round"/>
<path d="M18 137 L238 137" stroke="#FFFFFF" stroke-opacity="0.55" stroke-width="1.5"/>
<path d="M44 80 L212 80 Q226 80 232 92 L240 130 L240 172 Q240 190 222 190 L34 190 Q16 190 16 172 L16 130 L24 92 Q30 80 44 80 Z" fill="none" stroke="#000" stroke-opacity="0.18" stroke-width="1"/>
'''


def drive_svg(kind):
    silver = dict(t0="#F7F8FA", t1="#D3D8DF", f0="#C9CFD7", f1="#9AA3AF")
    led = "#34D27A"
    extra = ""
    if kind == "system":
        led = "#2F9BFF"
    if kind == "network":
        silver = dict(t0="#EEF3F9", t1="#C9D3E0", f0="#BCC7D5", f1="#8794A6")
        led = "#FFB238"
    body = DRIVE_BODY.format(led=led, **silver)
    # the face: vents on the left, a status light on the right
    vents = "".join(f'<rect x="{36 + i * 10}" y="155" width="5" height="18" rx="2.5" fill="#000" opacity="0.18"/>'
                    f'<rect x="{36 + i * 10}" y="156.5" width="5" height="18" rx="2.5" fill="#FFF" opacity="0.25"/>'
                    for i in range(5))
    lamp = (f'<circle cx="212" cy="164" r="13" fill="url(#led)" opacity="0.9"/>'
            f'<circle cx="212" cy="164" r="4.5" fill="{led}"/>'
            '<circle cx="210.8" cy="162.6" r="1.6" fill="#FFF" opacity="0.9"/>')
    if kind == "system":
        # a small engraved mark on the top: this is where the system lives
        extra = ('<g transform="translate(128 108) scale(1 0.42)" opacity="0.75">'
                 '<circle r="20" fill="none" stroke="#7D8794" stroke-width="5"/>'
                 '<circle r="6" fill="#7D8794"/></g>')
    if kind == "network":
        extra = ('<g transform="translate(128 108) scale(1 0.42)" opacity="0.8" fill="none" stroke="#6F7D90" '
                 'stroke-width="5" stroke-linecap="round"><circle r="22"/><path d="M-22 0H22M0 -22C10 -12 10 12 0 22'
                 'C-10 12 -10 -12 0 -22"/></g>')
    return wrap('<g transform="translate(0 -44) scale(1 1.32)">' + body + vents + lamp + extra + '</g>')


def wrap(inner):
    return f'<svg xmlns="http://www.w3.org/2000/svg" width="{SIZE}" height="{SIZE}" viewBox="0 0 256 256">{inner}</svg>'


def usb_svg():
    return wrap('''
<defs>
  <linearGradient id="body" x1="0" y1="0" x2="1" y2="1"><stop offset="0" stop-color="#FFB547"/><stop offset="1" stop-color="#F26B1D"/></linearGradient>
  <linearGradient id="metal" x1="0" y1="0" x2="1" y2="0"><stop offset="0" stop-color="#C5CBD3"/><stop offset="0.45" stop-color="#FFFFFF"/><stop offset="1" stop-color="#A7AFBA"/></linearGradient>
  <linearGradient id="gloss" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="#FFF" stop-opacity="0.45"/><stop offset="0.5" stop-color="#FFF" stop-opacity="0"/></linearGradient>
  <filter id="soft" x="-30%" y="-30%" width="160%" height="160%"><feGaussianBlur stdDeviation="7"/></filter>
</defs>
<g transform="rotate(-38 128 128)">
  <rect x="86" y="150" width="84" height="40" rx="20" fill="#000" opacity="0.30" filter="url(#soft)" transform="translate(6 34)"/>
  <rect x="102" y="26" width="52" height="62" rx="6" fill="url(#metal)"/>
  <rect x="102" y="26" width="52" height="62" rx="6" fill="none" stroke="#000" stroke-opacity="0.2"/>
  <rect x="114" y="40" width="10" height="10" rx="2" fill="#5B6470"/><rect x="132" y="40" width="10" height="10" rx="2" fill="#5B6470"/>
  <rect x="84" y="84" width="88" height="140" rx="22" fill="url(#body)"/>
  <rect x="84" y="84" width="88" height="140" rx="22" fill="url(#gloss)"/>
  <rect x="84" y="84" width="88" height="140" rx="22" fill="none" stroke="#000" stroke-opacity="0.18"/>
  <path d="M106 86 L150 86" stroke="#FFF" stroke-opacity="0.7" stroke-width="2.5" stroke-linecap="round"/>
  <circle cx="128" cy="196" r="9" fill="none" stroke="#FFF" stroke-opacity="0.55" stroke-width="4"/>
</g>''')


def optical_svg():
    return wrap('''
<defs>
  <radialGradient id="disc" cx="0.5" cy="0.5" r="0.5"><stop offset="0.2" stop-color="#FFFFFF"/><stop offset="1" stop-color="#C9D1DC"/></radialGradient>
  <linearGradient id="rain" x1="0" y1="0" x2="1" y2="1">
    <stop offset="0" stop-color="#7FD6FF" stop-opacity="0.75"/><stop offset="0.3" stop-color="#C69CFF" stop-opacity="0.6"/>
    <stop offset="0.55" stop-color="#FFFFFF" stop-opacity="0"/><stop offset="0.75" stop-color="#FFD37A" stop-opacity="0.65"/>
    <stop offset="1" stop-color="#7FF0C4" stop-opacity="0.7"/></linearGradient>
  <filter id="soft" x="-30%" y="-30%" width="160%" height="160%"><feGaussianBlur stdDeviation="7"/></filter>
</defs>
<circle cx="128" cy="136" r="104" fill="#000" opacity="0.28" filter="url(#soft)"/>
<circle cx="128" cy="128" r="104" fill="url(#disc)"/>
<circle cx="128" cy="128" r="104" fill="url(#rain)"/>
<circle cx="128" cy="128" r="103" fill="none" stroke="#000" stroke-opacity="0.18" stroke-width="2"/>
<circle cx="128" cy="128" r="34" fill="#E6EAF0" stroke="#000" stroke-opacity="0.12" stroke-width="2"/>
<circle cx="128" cy="128" r="14" fill="#FFF" stroke="#000" stroke-opacity="0.25" stroke-width="2"/>
<path d="M60 70 A96 96 0 0 1 128 32" fill="none" stroke="#FFF" stroke-opacity="0.8" stroke-width="5" stroke-linecap="round"/>''')


def pc_svg():
    return wrap('''
<defs>
  <linearGradient id="screen" x1="0" y1="0" x2="1" y2="1">
    <stop offset="0" stop-color="#1E7BFF"/><stop offset="0.5" stop-color="#7A4DFF"/><stop offset="1" stop-color="#FF5E9C"/></linearGradient>
  <radialGradient id="glow" cx="0.3" cy="0.25" r="0.8"><stop offset="0" stop-color="#FFF" stop-opacity="0.55"/><stop offset="1" stop-color="#FFF" stop-opacity="0"/></radialGradient>
  <linearGradient id="frame" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="#3A3F48"/><stop offset="1" stop-color="#1B1E23"/></linearGradient>
  <linearGradient id="stand" x1="0" y1="0" x2="1" y2="0"><stop offset="0" stop-color="#A9B0BA"/><stop offset="0.5" stop-color="#EEF1F4"/><stop offset="1" stop-color="#9DA5B0"/></linearGradient>
  <filter id="soft" x="-30%" y="-30%" width="160%" height="160%"><feGaussianBlur stdDeviation="6"/></filter>
</defs>
<ellipse cx="128" cy="226" rx="70" ry="10" fill="#000" opacity="0.3" filter="url(#soft)"/>
<path d="M108 178 L148 178 L156 220 L100 220 Z" fill="url(#stand)"/>
<rect x="84" y="216" width="88" height="9" rx="4.5" fill="url(#stand)"/>
<rect x="14" y="30" width="228" height="156" rx="16" fill="url(#frame)"/>
<rect x="22" y="38" width="212" height="140" rx="9" fill="url(#screen)"/>
<path d="M22 140 C70 110 120 160 234 112 L234 169 Q234 178 225 178 L31 178 Q22 178 22 169 Z" fill="#FFF" opacity="0.14"/>
<path d="M22 156 C90 130 150 176 234 142 L234 169 Q234 178 225 178 L31 178 Q22 178 22 169 Z" fill="#FFF" opacity="0.12"/>
<rect x="22" y="38" width="212" height="140" rx="9" fill="url(#glow)"/>
<path d="M30 31.5 L226 31.5" stroke="#FFF" stroke-opacity="0.35" stroke-width="1.5" stroke-linecap="round"/>''')


def network_svg():
    return wrap('''
<defs>
  <radialGradient id="ball" cx="0.35" cy="0.3" r="0.8"><stop offset="0" stop-color="#7EE0FF"/><stop offset="0.55" stop-color="#1E90F0"/><stop offset="1" stop-color="#0B4FC2"/></radialGradient>
  <radialGradient id="spec" cx="0.35" cy="0.22" r="0.45"><stop offset="0" stop-color="#FFF" stop-opacity="0.8"/><stop offset="1" stop-color="#FFF" stop-opacity="0"/></radialGradient>
  <filter id="soft" x="-30%" y="-30%" width="160%" height="160%"><feGaussianBlur stdDeviation="7"/></filter>
  <clipPath id="c"><circle cx="128" cy="124" r="100"/></clipPath>
</defs>
<ellipse cx="128" cy="232" rx="80" ry="10" fill="#000" opacity="0.3" filter="url(#soft)"/>
<circle cx="128" cy="124" r="100" fill="url(#ball)"/>
<g clip-path="url(#c)" fill="none" stroke="#FFF" stroke-opacity="0.55" stroke-width="5">
  <ellipse cx="128" cy="124" rx="44" ry="100"/><path d="M28 124 H228 M128 24 V224"/>
  <path d="M44 72 Q128 96 212 72 M44 176 Q128 152 212 176"/>
</g>
<circle cx="128" cy="124" r="100" fill="url(#spec)"/>
<circle cx="128" cy="124" r="99" fill="none" stroke="#000" stroke-opacity="0.15" stroke-width="2"/>''')


def home_svg():
    return wrap('''
<defs>
  <linearGradient id="roof" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="#FF7A59"/><stop offset="1" stop-color="#E5482F"/></linearGradient>
  <linearGradient id="wall" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="#FFFFFF"/><stop offset="1" stop-color="#E1E6EC"/></linearGradient>
  <linearGradient id="door" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="#5AB0FF"/><stop offset="1" stop-color="#2D7FE6"/></linearGradient>
  <filter id="soft" x="-30%" y="-30%" width="160%" height="160%"><feGaussianBlur stdDeviation="7"/></filter>
</defs>
<ellipse cx="128" cy="226" rx="88" ry="11" fill="#000" opacity="0.3" filter="url(#soft)"/>
<path d="M50 112 L206 112 L206 206 Q206 220 192 220 L64 220 Q50 220 50 206 Z" fill="url(#wall)"/>
<path d="M50 112 L206 112 L206 206 Q206 220 192 220 L64 220 Q50 220 50 206 Z" fill="none" stroke="#000" stroke-opacity="0.15"/>
<path d="M112 220 L112 166 Q112 156 122 156 L134 156 Q144 156 144 166 L144 220 Z" fill="url(#door)"/>
<rect x="160" y="134" width="30" height="30" rx="6" fill="url(#door)" opacity="0.9"/>
<path d="M22 124 L128 36 L234 124" fill="none" stroke="#000" stroke-opacity="0.18" stroke-width="30" stroke-linejoin="round" stroke-linecap="round" transform="translate(0 4)"/>
<path d="M22 124 L128 36 L234 124" fill="none" stroke="url(#roof)" stroke-width="26" stroke-linejoin="round" stroke-linecap="round"/>
<path d="M30 114 L128 33" fill="none" stroke="#FFF" stroke-opacity="0.45" stroke-width="3" stroke-linecap="round"/>''')


OBJECTS = [
    ("drive", lambda: drive_svg("plain")),
    ("drive-system", lambda: drive_svg("system")),
    ("drive-network", lambda: drive_svg("network")),
    ("drive-usb", usb_svg),
    ("drive-optical", optical_svg),
    ("pc", pc_svg),
    ("network", network_svg),
    ("home", home_svg),
]

# ---- rendering --------------------------------------------------------------------------------------------------

RSVG = os.environ.get("RSVG", "rsvg-convert")


def render(svg, tmp, name):
    src = os.path.join(tmp, name + ".svg")
    out = os.path.join(tmp, name + ".png")
    with open(src, "w", encoding="utf-8") as f:
        f.write(svg)
    for attempt in range(3):   # rsvg-convert on MSYS2 sometimes stops with an access violation: try again
        r = subprocess.run([RSVG, "-w", str(SIZE), "-h", str(SIZE), "-o", out, src])
        if r.returncode == 0:
            break
    else:
        raise RuntimeError(f"rsvg-convert failed on {name}")
    img = Image.open(out).convert("RGBA")
    img.load()
    return img


def emblem_svg(art):
    x, y, s = EMB
    k = s / 24
    art = art.replace('fill="pen"', 'fill="#FFF" stroke="none"')
    return (f'<svg xmlns="http://www.w3.org/2000/svg" width="{SIZE}" height="{SIZE}" viewBox="0 0 256 256">'
            f'<g transform="translate({x} {y}) scale({k})" fill="none" stroke="#FFF" stroke-width="2.3" '
            f'stroke-linecap="round" stroke-linejoin="round">{art}</g></svg>')


def glyph_svg(art):
    x, s = GLYPH
    art = art.replace('fill="pen"', 'fill="#FFF" stroke="none"')
    return (f'<svg xmlns="http://www.w3.org/2000/svg" width="{SIZE}" height="{SIZE}" viewBox="0 0 256 256">'
            f'<g transform="translate({x} {x}) scale({s / 24})" fill="none" stroke="#FFF" stroke-width="{GLYPH_PEN}" '
            f'stroke-linecap="round" stroke-linejoin="round">{art}</g></svg>')


def on_tile(tile, glyph, front):
    """The glyph on the tile, as src/icons.c does it (keep the two the same)."""
    t = np.asarray(tile, dtype=np.float32) / 255
    m = (np.asarray(glyph, dtype=np.float32) / 255)[..., None]
    t[..., :3] = t[..., :3] * (1 - m) + np.asarray(hx(glyph_colour(front))) * m
    return Image.fromarray((np.clip(t, 0, 1) * 255 + 0.5).astype(np.uint8))


def press(base, mask, front):
    """The emblem pressed into the folder, as src/icons.c does it (keep the two the same)."""
    p = palette(front)
    b = np.asarray(base, dtype=np.float32) / 255
    m = np.asarray(mask, dtype=np.float32) / 255
    h, w = m.shape

    def shifted(a, dy):
        out = np.zeros_like(a)
        out[dy:, :] = a[:h - dy, :]
        return out

    def over(dst, rgb, a):
        a = a[..., None]
        dst[..., :3] = dst[..., :3] * (1 - a) + np.asarray(rgb) * a
        return dst

    below = np.clip(shifted(m, 2) - m, 0, 1)        # the light edge under the emblem
    top = np.clip(m - shifted(m, 2), 0, 1)          # the shadow along the emblem's top edges
    b = over(b, (1, 1, 1), below * 0.55 * b[..., 3])
    t = np.linspace(0, 1, h, dtype=np.float32)[:, None]
    t = np.clip((t * h - EMB[1]) / EMB[2], 0, 1)
    et, eb = np.asarray(hx(p["et"])), np.asarray(hx(p["eb"]))
    fill = et[None, None, :] * (1 - t[..., None]) + eb[None, None, :] * t[..., None]
    a = (m * 0.92)[..., None]
    b[..., :3] = b[..., :3] * (1 - a) + fill * a
    b = over(b, (0, 0, 0), top * 0.22)
    return Image.fromarray((np.clip(b, 0, 1) * 255 + 0.5).astype(np.uint8))


def png_bytes(img, optimize=True):
    buf = io.BytesIO()
    img.save(buf, "PNG", optimize=optimize)
    return buf.getvalue()


def main():
    preview = None
    if "--preview" in sys.argv:
        preview = sys.argv[sys.argv.index("--preview") + 1]
    entries = []   # (name, kind, data)  kind 0: RGBA PNG, 1: mask PNG (8-bit grey)
    bases, masks, objects, tiles, glyphs = {}, {}, {}, {}, {}
    with tempfile.TemporaryDirectory() as tmp:
        for key, front, _label in COLOURS:
            bases[key] = render(folder_svg(front), tmp, "base_" + key)
            entries.append(("base/" + key, 0, png_bytes(bases[key])))
        for key, _label, _cat, art in EMBLEMS:
            m = render(emblem_svg(art), tmp, "emb_" + key).getchannel("A")
            masks[key] = m
            entries.append(("emb/" + key, 1, png_bytes(m)))
        for key, front, _label in COLOURS:
            tiles[key] = render(tile_svg(front), tmp, "tile_" + key)
            entries.append(("tile/" + key, 0, png_bytes(tiles[key])))
        for key, _label, _cat, art in EMBLEMS:
            g = render(glyph_svg(art), tmp, "glyph_" + key).getchannel("A")
            glyphs[key] = g
            entries.append(("glyph/" + key, 1, png_bytes(g)))
        for key, fn in OBJECTS:
            objects[key] = render(fn(), tmp, "obj_" + key)
            entries.append(("obj/" + key, 0, png_bytes(objects[key])))

    # the pack: "CQIC", version, count, then for each: name (32 bytes), kind, offset, size; then the data
    head = 12 + 44 * len(entries)
    out = bytearray(struct.pack("<4sII", b"CQIC", 1, len(entries)))
    at = head
    for name, kind, data in entries:
        nb = name.encode("ascii")
        assert len(nb) < 32, name
        out += struct.pack("<32sIII", nb, kind, at, len(data))
        at += len(data)
    for _n, _k, data in entries:
        out += data
    path = os.path.join(ROOT, "res", "icons.pack")
    with open(path, "wb") as f:
        f.write(out)
    print(f"{path}: {len(entries)} pictures, {len(out) // 1024} KB")

    # the C table of names, labels and groups for the picker
    write_table()

    if preview:
        make_preview(preview, bases, masks, objects, tiles, glyphs)


def write_table():
    lines = ["/* icons_table.h: made by tools/make_folder_icons.py. Do not edit; run the script. */", ""]
    lines.append("static const IconColour icon_colours[] = {")
    for key, front, label in COLOURS:
        p = palette(front)
        glyph = glyph_colour(front)
        lines.append(f'    {{ "{key}", "{label}", 0x{front[1:]}, 0x{p["et"][1:]}, 0x{p["eb"][1:]}, 0x{glyph[1:]} }},')
    lines.append("};")
    lines.append("")
    lines.append("static const IconEmblem icon_emblems[] = {")
    for key, label, cat, _art in EMBLEMS:
        lines.append(f'    {{ "{key}", "{label}", "{cat}" }},')
    lines.append("};")
    lines.append("")
    lines.append("static const struct { const char *place, *colour; } icon_places[] = {")
    for place, colour in PLACES:
        lines.append(f'    {{ "{place}", "{colour}" }},')
    lines.append("};")
    lines.append("")
    lines.append(f"enum {{ ICON_EMBLEM_TOP = {EMB[1]}, ICON_EMBLEM_SIZE = {EMB[2]} }};")
    lines.append("")
    path = os.path.join(ROOT, "src", "icons_table.h")
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(lines))


def make_preview(path, bases, masks, objects, tiles, glyphs):
    from PIL import ImageDraw, ImageFont
    cell = 128
    rows = []
    # objects, then each colour plain, then every emblem in blue, then a mix
    rows.append([objects[k] for k, _ in OBJECTS])
    rows.append([bases[k] for k, _, _ in COLOURS])
    rows.append([tiles[k] for k, _, _ in COLOURS])
    names = [e[0] for e in EMBLEMS]
    fronts = dict((k, f) for k, f, _ in COLOURS)
    blue = fronts["blue"]
    em = [press(bases["blue"], masks[n], blue) for n in names]
    for i in range(0, len(em), 15):
        rows.append(em[i:i + 15])
    mix = []
    for i, (k, f, _) in enumerate(COLOURS):
        mix.append(press(bases[k], masks[names[(i * 7) % len(names)]], f))
    rows.append(mix)
    rows.append([on_tile(tiles[k], glyphs[names[(i * 7) % len(names)]], f) for i, (k, f, _) in enumerate(COLOURS)])
    cols = max(len(r) for r in rows)
    side_h = 9 * 32 + 16
    sheet = Image.new("RGBA", (cols * cell, len(rows) * cell + side_h), (236, 238, 242, 255))
    for y, r in enumerate(rows):
        for x, img in enumerate(r):
            sheet.alpha_composite(img.resize((cell, cell), Image.Resampling.LANCZOS), (x * cell, y * cell))
    # the sidebar at its real size (18 px icons in 32 px rows), each style on dark and on light
    try:
        font = ImageFont.truetype("C:/Windows/Fonts/segoeui.ttf", 14)
    except OSError:
        font = ImageFont.load_default()
    places = [("desktop", "Desktop"), ("downloads", "Downloads"), ("documents", "Documents"),
              ("pictures", "Pictures"), ("music", "Music"), ("videos", "Videos")]
    colour_of = dict(PLACES)
    y0 = len(rows) * cell
    panels = [("classic", (28, 28, 30)), ("colourful", (28, 28, 30)), ("classic", (246, 246, 248)),
              ("colourful", (246, 246, 248))]
    pw = cols * cell // len(panels)
    for n, (style, bg) in enumerate(panels):
        x0 = n * pw
        sheet.alpha_composite(Image.new("RGBA", (pw, side_h), bg + (255,)), (x0, y0))
        d = ImageDraw.Draw(sheet)
        ink = (235, 235, 240) if bg[0] < 128 else (30, 30, 34)
        d.text((x0 + 12, y0 + 6), style, fill=ink, font=font)
        items = [(objects["home"], "Home")]
        for key, label in places:
            if style == "classic":
                img = press(bases["blue"], masks[key], blue)
            else:
                c = colour_of[key]
                img = on_tile(tiles[c], glyphs[key], fronts[c])
            items.append((img, label))
        items.append((bases["blue"], "Projects"))
        items.append((objects["drive-system"], "Local Disk (C:)"))
        for k, (img, label) in enumerate(items):
            y = y0 + 30 + k * 32
            sheet.alpha_composite(img.resize((18, 18), Image.Resampling.LANCZOS), (x0 + 14, y + 7))
            d.text((x0 + 42, y + 6), label, fill=ink, font=font)
    sheet.save(path)
    print("preview:", path)


if __name__ == "__main__":
    main()
