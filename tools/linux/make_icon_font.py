"""Makes res/icons-linux.ttf from Fluent UI System Icons (MIT, github.com/microsoft/fluentui-system-icons).

    python tools/linux/make_icon_font.py <folder with FluentSystemIcons-Regular.ttf, -Filled.ttf and their .json files>

The app uses the code points of Segoe Fluent Icons. Windows has that font, but nobody may give it to other people. So
the Linux version has its own font: the free icons, at the same code points. To use a new icon in the app, add its code
and its name here and run the tool again. A code that is not here gives an empty place on Linux.

The icons fill 80% of their square, and those of Segoe fill all of it. So they get 1.25 times larger."""
import json, os, sys
from fontTools.fontBuilder import FontBuilder
from fontTools.pens.cu2quPen import Cu2QuPen
from fontTools.pens.reverseContourPen import ReverseContourPen
from fontTools.pens.transformPen import TransformPen
from fontTools.pens.ttGlyphPen import TTGlyphPen
from fontTools.ttLib import TTFont

UPEM, SCALE = 2048, 1.25
ICONS = {
    0xE700: "navigation", 0xE701: "wifi_1", 0xE708: "weather_moon", 0xE70D: "chevron_down", 0xE70E: "chevron_up", 0xE70F: "edit", 0xE710: "add",
    0xE711: "dismiss", 0xE712: "more_horizontal", 0xE713: "settings", 0xE714: "video", 0xE715: "mail", 0xE716: "people",
    0xE717: "call", 0xE718: "pin", 0xE719: "shopping_bag", 0xE71B: "link", 0xE71C: "filter", 0xE71D: "apps_list",
    0xE720: "mic", 0xE721: "search", 0xE722: "camera", 0xE723: "attach", 0xE724: "send", 0xE726: "cube",
    0xE72A: "arrow_right", 0xE72B: "arrow_left", 0xE72C: "arrow_clockwise", 0xE72D: "share", 0xE72E: "lock_closed",
    0xE734: "star", 0xE735: "star!", 0xE738: "subtract", 0xE73E: "checkmark", 0xE73F: "full_screen_minimize",
    0xE740: "full_screen_maximize", 0xE74A: "arrow_up", 0xE74B: "arrow_down", 0xE74C: "apps", 0xE74D: "delete",
    0xE74E: "save", 0xE74F: "speaker_mute", 0xE753: "cloud", 0xE756: "window_console", 0xE765: "keyboard",
    0xE767: "speaker_2", 0xE768: "play", 0xE769: "pause", 0xE76B: "chevron_left", 0xE76C: "chevron_right",
    0xE771: "color_background", 0xE774: "globe", 0xE77A: "pin_off", 0xE77B: "person", 0xE77F: "clipboard_paste",
    0xE785: "lock_open", 0xE787: "calendar_ltr", 0xE790: "color", 0xE799: "resize", 0xE7A7: "arrow_undo",
    0xE7A6: "arrow_redo", 0xE7AC: "open", 0xE7AD: "arrow_rotate_clockwise", 0xE7B3: "eye", 0xE7B8: "box",
    0xE7BA: "warning", 0xE7C3: "document", 0xE7C5: "tablet", 0xE7E8: "power", 0xE7F0: "closed_caption",
    0xE7F4: "desktop", 0xE7F6: "headphones", 0xE7F8: "laptop", 0xE7FC: "games", 0xE80A: "grid", 0xE80F: "home",
    0xE81C: "history", 0xE81D: "location", 0xE81E: "layer", 0xE823: "clock", 0xE82D: "book", 0xE838: "folder_open",
    0xE839: "plug_connected", 0xE83D: "shield", 0xE88E: "usb_stick", 0xE890: "eye", 0xE892: "previous", 0xE893: "next",
    0xE894: "eraser", 0xE895: "arrow_sync", 0xE896: "arrow_download", 0xE897: "question_circle", 0xE898: "arrow_upload",
    0xE8A0: "panel_right", 0xE8A5: "document_text", 0xE8A7: "open", 0xE8A9: "grid", 0xE8AB: "arrow_swap",
    0xE8AC: "rename", 0xE8B2: "movies_and_tv", 0xE8B3: "select_all_on", 0xE8B7: "folder", 0xE8B9: "image",
    0xE8BB: "dismiss", 0xE8BD: "chat", 0xE8C6: "cut", 0xE8C8: "copy", 0xE8CB: "arrow_sort", 0xE8D2: "text_font", 0xE8D7: "key",
    0xE8D4: "person_circle", 0xE8D6: "music_note_2", 0xE8DE: "folder_arrow_right", 0xE8E1: "thumb_like",
    0xE8E5: "folder_open", 0xE8EA: "phone", 0xE8EC: "tag", 0xE8EE: "arrow_repeat_all", 0xE8EF: "calculator",
    0xE8F1: "library", 0xE8F4: "folder_add", 0xE8FD: "text_bullet_list_ltr", 0xE909: "globe", 0xE90F: "wrench",
    0xE921: "subtract", 0xE922: "maximize", 0xE923: "square_multiple", 0xE928: "food", 0xE930: "checkmark_circle",
    0xE943: "code", 0xE945: "flash", 0xE946: "info", 0xE950: "developer_board", 0xE964: "server", 0xE968: "globe",
    0xE977: "desktop", 0xE9D9: "pulse", 0xE9F5: "options", 0xEA18: "shield", 0xEA37: "text_bullet_list_ltr",
    0xEA80: "lightbulb", 0xEA86: "puzzle_piece", 0xEA99: "broom", 0xEB51: "heart", 0xEB52: "heart!", 0xEBD2: "cloud_arrow_up",
    0xEBE8: "bug", 0xEC27: "tv", 0xEC4A: "top_speed", 0xEC4F: "music_note_2", 0xEC50: "folder_open", 0xEC61: "checkmark_circle!",
    0xECA5: "apps", 0xED25: "folder_open", 0xEDA2: "hard_drive", 0xEDE1: "arrow_export_ltr", 0xEE93: "arrow_import",
    0xEF58: "cube", 0xF012: "folder_zip", 0xF133: "archive", 0xF158: "cube", 0xF22C: "document_multiple", 0xF246: "lightbulb",
    0xF584: "braces", 0xF5B0: "play!",
}

folder = sys.argv[1]
fonts = {k: (TTFont("%s/FluentSystemIcons-%s.ttf" % (folder, k)), json.load(open("%s/FluentSystemIcons-%s.json" % (folder, k))))
         for k in ("Regular", "Filled")}


def draw(code, name):
    kind = "Filled" if name.endswith("!") else "Regular"
    font, codes = fonts[kind]
    name = name.rstrip("!")
    for size in (20, 24, 16, 28):
        at = codes.get("ic_fluent_%s_%d_%s" % (name, size, kind.lower()))
        if at: break
    else:
        return print("missing: %04X %s" % (code, name))
    glyphs = font.getGlyphSet()
    k = UPEM / font["head"].unitsPerEm * SCALE
    pen = TTGlyphPen(None)
    glyphs[font.getBestCmap()[at]].draw(TransformPen(Cu2QuPen(pen, 1.0), (k, 0, 0, k, UPEM * (1 - SCALE) / 2, UPEM * (1 - SCALE) / 2)))
    return pen.glyph()


def leaf():
    """0xE8BE, the leaf of the seeds: our own drawing, because the free icons have none with this shape. Units of a 20 x 20 grid, y down."""
    def outline(pen, d):
        pen.moveTo((10, 2.1 + d * 1.35))
        pen.curveTo((13.6 - d * .8, 4.7 + d), (15.5 - d, 7.6), (15.5 - d, 10.2))
        pen.curveTo((15.5 - d, 13.1), (13.3 - d * .5, 15.2 - d), (10, 15.2 - d))
        pen.curveTo((6.7 + d * .5, 15.2 - d), (4.5 + d, 13.1), (4.5 + d, 10.2))
        pen.curveTo((4.5 + d, 7.6), (6.4 + d * .8, 4.7 + d), (10, 2.1 + d * 1.35))
        pen.closePath()
    k, pen = UPEM / 20 * SCALE, TTGlyphPen(None)
    off = UPEM * (1 - SCALE) / 2
    to = (k, 0, 0, -k, off, UPEM - off)
    outline(TransformPen(Cu2QuPen(pen, 1.0), to), 0)
    outline(TransformPen(ReverseContourPen(Cu2QuPen(pen, 1.0)), to), 1.0)
    stem = TransformPen(pen, to)
    stem.moveTo((9.5, 8.5)); stem.lineTo((10.5, 8.5)); stem.lineTo((10.5, 17.9)); stem.lineTo((9.5, 17.9)); stem.closePath()
    return pen.glyph()


glyphs = {".notdef": TTGlyphPen(None).glyph(), "space": TTGlyphPen(None).glyph()}
cmap = {32: "space"}
for code, name in sorted(ICONS.items()):
    g = draw(code, name)
    if g:
        glyphs["uni%04X" % code] = g
        cmap[code] = "uni%04X" % code
glyphs["uniE8BE"], cmap[0xE8BE] = leaf(), "uniE8BE"
fb = FontBuilder(UPEM, isTTF=True)
fb.setupGlyphOrder(list(glyphs))
fb.setupCharacterMap(cmap)
fb.setupGlyf(glyphs)
fb.setupHorizontalMetrics({n: (UPEM, fb.font["glyf"][n].xMin if hasattr(fb.font["glyf"][n], "xMin") else 0) for n in glyphs})
fb.setupHorizontalHeader(ascent=UPEM, descent=0)
fb.setupNameTable({"familyName": "Conqueror Icons", "styleName": "Regular", "copyright": "Copyright (c) 2020 Microsoft Corporation. MIT License.",
                   "licenseDescription": "Fluent UI System Icons, MIT License. See THIRD_PARTIES.md."})
fb.setupOS2(sTypoAscender=UPEM, sTypoDescender=0, usWinAscent=UPEM, usWinDescent=0)
fb.setupPost()
fb.font["head"].created = fb.font["head"].modified = 0
fb.font.recalcTimestamp = False
out = os.path.join(os.path.dirname(os.path.abspath(__file__)), "../../res/icons-linux.ttf")
fb.save(out)
print("%d icons, %d bytes" % (len(cmap) - 1, os.path.getsize(out)))
