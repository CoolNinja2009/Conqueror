#!/usr/bin/env python3
"""Makes a media package (docs/plans/m33-small-setup.md): the .7z that Conqueror downloads for ffmpeg or libmpv.

    python tools/make_media_package.py <ffmpeg|mpv> <version> <folder> <output folder>

The folder has only the programs and the DLLs. The license files come from third_party/<name>. The script prints the text for
cmake/media_packages.cmake. The same files, with the same 7-Zip, always give the same package.
"""
import hashlib
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BASE = "https://github.com/CoolNinja2009/Conqueror/releases/download"
NEED = {"ffmpeg": ("ffmpeg.exe", "ffprobe.exe"), "mpv": ("libmpv-2.dll",)}
LICENSES = {"ffmpeg": ("COPYING.GPLv3", "NOTICES.md", "SOURCE.txt", "notices"), "mpv": ("LICENSE.GPL", "Copyright", "SOURCE.txt")}


def packer():
    """7-Zip: CONQUEROR_7Z, or one on PATH. The target sevenzip_console builds one."""
    own = os.environ.get("CONQUEROR_7Z")
    return own if own and os.path.isfile(own) else shutil.which("7z") or shutil.which("7zz")


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for piece in iter(lambda: f.read(1 << 20), b""):
            h.update(piece)
    return h.hexdigest()


def text_file(source, target):
    """A license text with one kind of line ending, so that each checkout gives the same bytes."""
    target.parent.mkdir(parents=True, exist_ok=True)
    target.write_bytes(source.read_bytes().replace(b"\r\n", b"\n"))


def make(name, version, folder, out):
    folder, out = Path(folder), Path(out).resolve()
    files = sorted(p.name for p in folder.iterdir())
    for file in files:
        if file == "ffplay.exe" or (file not in NEED[name] and not file.endswith(".dll")):
            sys.exit(f"{file} must not be in the package {name}")
    for file in NEED[name]:
        if file not in files:
            sys.exit(f"{file} is not in {folder}")
    seven = packer() or sys.exit("7-Zip is not on this computer. Build the target sevenzip_console and set CONQUEROR_7Z.")
    package = out / f"{name}-{version}.7z"
    out.mkdir(parents=True, exist_ok=True)
    package.unlink(missing_ok=True)
    with tempfile.TemporaryDirectory() as temp:
        for file in files:
            shutil.copyfile(folder / file, Path(temp, file))
        for item in LICENSES[name]:
            source = ROOT / "third_party" / name / item
            for text in sorted(source.rglob("*")) if source.is_dir() else [source]:
                text_file(text, Path(temp, "licenses", text.relative_to(source.parent)))
        # No times and one thread: the package is the same for each run
        command = [seven, "a", "-t7z", "-mx=9", "-m0=lzma2:d=64m", "-ms=on", "-mmt=1", "-mtm=off", "-mtc=off", "-mta=off", "-mtr=off", "-bso0", "-bsp0", str(package), "."]
        subprocess.run(command, cwd=temp, check=True)
    lines = [f"conqueror_media_package({name} {version}", f"    URL {BASE}/media-{name}-{version}/{package.name}", f"    SIZE {package.stat().st_size}", f"    SHA256 {sha256(package)}", "    FILES"]
    lines += [f"        {file} {sha256(folder / file)}" for file in files]
    return "\n".join(lines) + ")\n"


if __name__ == "__main__":
    if len(sys.argv) != 5 or sys.argv[1] not in NEED:
        sys.exit(__doc__)
    print(make(*sys.argv[1:]), end="")
