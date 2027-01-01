"""gen_tables.py: writes src/persona_table.h from spec.py. train.py calls it. It can also run alone."""
import os

import spec

CATEGORY_STARTS = [("programmer", "Code and technology"), ("artist", "Creative work"), ("student", "Study and work"),
                   ("bingewatcher", "Entertainment"), ("datahoarder", "Habits"), ("cryptobro", "Life")]
UPPER = {"fl", "obs", "vlc", "mpv", "ida", "dj", "ea", "gog", "wsl", "ai", "hxd", "msi", "ip", "3ds", "mpc-hc", "aimp",
         "ide", "spss", "mame", "rpg", "apo", "lm"}


def cstr(s):
    return '"' + s.replace("\\", "\\\\").replace('"', '\\"') + '"'


NAMES = {"github desktop": "GitHub Desktop", "vlc media player": "VLC media player", "node.js": "Node.js",
         "7-zip": "7-Zip", "winrar": "WinRAR", "winscp": "WinSCP", "putty": "PuTTY", "pycharm": "PyCharm",
         "clion": "CLion", "webstorm": "WebStorm", "intellij": "IntelliJ", "jetbrains": "JetBrains", "cmake": "CMake",
         "libreoffice": "LibreOffice", "onenote": "OneNote", "powerpoint": "PowerPoint", "qbittorrent": "qBittorrent",
         "utorrent": "uTorrent", "bittorrent": "BitTorrent", "jdownloader": "JDownloader", "foobar2000": "foobar2000",
         "musicbee": "MusicBee", "dbpoweramp": "dBpoweramp", "mp3tag": "Mp3tag", "potplayer": "PotPlayer",
         "obs studio": "OBS Studio", "davinci resolve": "DaVinci Resolve", "capcut": "CapCut", "handbrake": "HandBrake",
         "zbrush": "ZBrush", "coreldraw": "CorelDRAW", "sketchup": "SketchUp", "freecad": "FreeCAD", "autocad": "AutoCAD",
         "solidworks": "SolidWorks", "kicad": "KiCad", "prusaslicer": "PrusaSlicer", "orcaslicer": "OrcaSlicer",
         "platformio": "PlatformIO", "retroarch": "RetroArch", "pcsx2": "PCSX2", "rpcs3": "RPCS3", "ppsspp": "PPSSPP",
         "mgba": "mGBA", "duckstation": "DuckStation", "desmume": "DeSmuME", "curseforge": "CurseForge",
         "tlauncher": "TLauncher", "chatgpt": "ChatGPT", "lm studio": "LM Studio", "virtualbox": "VirtualBox",
         "vmware workstation": "VMware Workstation", "wireguard": "WireGuard", "balenaetcher": "balenaEtcher",
         "teamviewer": "TeamViewer", "anydesk": "AnyDesk", "mremoteng": "mRemoteNG", "quickbooks": "QuickBooks",
         "turbotax": "TurboTax", "gnucash": "GnuCash", "metatrader": "MetaTrader", "tradingview": "TradingView",
         "ninjatrader": "NinjaTrader", "nicehash": "NiceHash", "x64dbg": "x64dbg", "rstudio": "RStudio",
         "texstudio": "TeXstudio", "miktex": "MiKTeX", "matlab": "MATLAB", "comfyui": "ComfyUI", "invokeai": "InvokeAI",
         "chessbase": "ChessBase", "pixinsight": "PixInsight", "deepskystacker": "DeepSkyStacker", "sharpcap": "SharpCap",
         "goldencheetah": "GoldenCheetah", "powertoys": "PowerToys", "autohotkey": "AutoHotkey",
         "translucenttb": "TranslucentTB", "glazewm": "GlazeWM", "gamemaker": "GameMaker", "r2modman": "r2modman",
         "wemod": "WeMod", "firealpaca": "FireAlpaca", "medibang": "MediBang", "sumatrapdf": "SumatraPDF",
         "cdisplayex": "CDisplayEx", "virtualdj": "VirtualDJ", "asio4all": "ASIO4ALL", "musescore": "MuseScore",
         "rawtherapee": "RawTherapee", "streamlabs": "Streamlabs", "whatsapp": "WhatsApp", "notepad++": "Notepad++"}


def app_name(phrase):
    if phrase in NAMES:
        return NAMES[phrase]
    return " ".join(w.upper() if w in UPPER else w[:1].upper() + w[1:] for w in phrase.split())


def text():
    spec.check()
    gids = [g[0] for g in spec.GROUPS]
    words, cwords, apps = spec.name_words(), spec.commit_words(), spec.app_phrases()
    sids = [s[0] for s in spec.SCALARS]
    o = []
    o.append("/* persona_table.h: the titles, file groups, words and programs of the \"What you are\" classifier.")
    o.append(" * tools/persona/gen_tables.py wrote this file from tools/persona/spec.py. Do not edit it. Only persona.c")
    o.append(" * includes it. */")
    o.append("#ifndef CONQUEROR_PERSONA_TABLE_H")
    o.append("#define CONQUEROR_PERSONA_TABLE_H")
    o.append("")
    o.append("enum { " + ", ".join(f"PG_{g}" for g in gids) + ", PG_COUNT };")
    o.append("enum { " + ", ".join(f"PS_{s}" for s in sids) + ", PS_COUNT };")
    o.append("")
    o.append("static const char *const pt_group_labels[PG_COUNT] = {")
    for g in spec.GROUPS:
        o.append(f"    {cstr(g[1])},")
    o.append("};")
    o.append("static const char *const pt_scalar_labels[PS_COUNT] = {")
    for s in spec.SCALARS:
        o.append(f"    {cstr(s[1])},")
    o.append("};")
    o.append("")

    def pairs(name, items):
        items = sorted(items)
        o.append(f"static const struct {{ const char *name; short group; }} {name}[{len(items)}] = {{")
        for i in range(0, len(items), 5):
            o.append("    " + " ".join(f"{{ {cstr(n)}, PG_{g} }}," for n, g in items[i:i + 5]))
        o.append("};")

    o.append("/* sorted by name (strcmp), for a binary search */")
    pairs("pt_exts", [(e, g[0]) for g in spec.GROUPS for e in g[3].split()])
    pairs("pt_files", [(n, g) for g, names in spec.EXACT_FILES.items() for n in names.split()])
    pairs("pt_dirs", [(n, g) for g, names in spec.COUNTED_DIRS.items() for n in names.split()])
    o.append("")

    def strings(name, items):
        o.append(f"static const char *const {name}[{len(items)}] = {{")
        line = "   "
        for s in items:
            if len(line) + len(s) + 4 > 116:
                o.append(line)
                line = "   "
            line += " " + cstr(s) + ","
        o.append(line)
        o.append("};")

    strings("pt_words", words)
    strings("pt_cwords", cwords)
    strings("pt_apps", apps)
    strings("pt_app_names", [app_name(a) for a in apps])
    strings("pt_categories", [c[1] for c in CATEGORY_STARTS])
    o.append("")
    wi = {w: i for i, w in enumerate(words)}
    ai = {a: i for i, a in enumerate(apps)}
    cat = -1
    rows = []
    for t in spec.TITLES:
        if cat + 1 < len(CATEGORY_STARTS) and t["id"] == CATEGORY_STARTS[cat + 1][0]:
            cat += 1
        tw = sorted({wi[w] for lex in t["lex"] for w in spec.LEX[lex].split()})
        ta = sorted({ai[p.strip()] for lex in t["apps"] if lex != "base" for p in spec.APPS[lex].split("|") if p.strip()})
        o.append(f"static const short pt_w_{t['id']}[] = {{ {', '.join(map(str, tw + [-1]))} }};")
        o.append(f"static const short pt_a_{t['id']}[] = {{ {', '.join(map(str, ta + [-1]))} }};")
        groups = [g for g in t["groups"]][:6]
        if "games" in t["scal"] and "game_install" not in groups:
            groups = (["game_install"] + groups)[:6]
        scal = []
        g = t["git"]
        if g:
            scal += ["projects", "codedays"]
            if g["ai"] > 0.3: scal.append("ai")
            if g["conv"] > 0.3: scal.append("conv")
            if g["lazy"] > 0.4: scal.append("lazy")
            if g["night"] > 0.2: scal.append("night")
        for key in ("desktop", "downloads", "watched"):
            if key in t["scal"] and t["scal"][key] > 30:
                scal.append(key)
        if t["id"] in ("minimalist", "newhere"):
            scal = ["files", "desktop", "downloads", "apps"]
        scal = scal[:4]
        gs = ", ".join([f"PG_{x}" for x in groups] + ["-1"] * (6 - len(groups)))
        ss = ", ".join([f"PS_{x}" for x in scal] + ["-1"] * (4 - len(scal)))
        rows.append(f"    {{ {cstr(t['id'])}, {cstr(t['name'])}, {cstr(t['blurb'])}, {cat}, {'true' if t['rude'] else 'false'}, "
                    f"{{ {gs} }}, {{ {ss} }}, pt_w_{t['id']}, pt_a_{t['id']} }},")
    o.append("")
    o.append("typedef struct PtTitle {")
    o.append("    const char *id, *name, *blurb;")
    o.append("    int category;            /* an index of pt_categories */")
    o.append("    bool rude;               /* hidden when the setting for rude titles is off */")
    o.append("    short groups[6];         /* the file groups that are evidence for the title, -1 at the end */")
    o.append("    short scalars[4];        /* the scalars that are evidence for the title, -1 at the end */")
    o.append("    const short *words;      /* the name words of the title, -1 at the end */")
    o.append("    const short *apps;       /* the programs of the title, -1 at the end */")
    o.append("} PtTitle;")
    o.append(f"static const PtTitle pt_titles[{len(rows)}] = {{")
    o += rows
    o.append("};")
    o.append("")
    o.append("#endif")
    return "\n".join(o) + "\n"


def write(path):
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(text())


if __name__ == "__main__":
    root = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    write(os.path.join(root, "src", "persona_table.h"))
    print("wrote src/persona_table.h")
