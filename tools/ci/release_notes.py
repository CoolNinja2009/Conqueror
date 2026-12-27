#!/usr/bin/env python3
"""release_notes.py: the text of a draft release, in Markdown on stdout. The owner edits it before the release is public.

    python tools/ci/release_notes.py --version 0.2.1 --files dist [--previous v0.2.0] [--unsigned] [--disks-look-only]

A version with a label, such as 1.0.0-beta, is a test release.
"""
import argparse
import subprocess
import sys
from pathlib import Path

KINDS = [      # the end of the file name, and what the file is
    ("-setup.exe", "Windows 10 and 11 (64-bit), setup program"),
    ("-portable.zip", "Windows 10 and 11 (64-bit), portable: extract it and start `Conqueror.exe`"),
    ("_amd64.deb", "Debian, Ubuntu and Mint (x86-64)"),
    ("_arm64.deb", "Debian and Ubuntu (ARM64)"),
    (".x86_64.rpm", "Fedora, openSUSE and Rocky Linux (x86-64)"),
    (".aarch64.rpm", "Fedora, openSUSE and Rocky Linux (ARM64)"),
    ("-x86_64.AppImage", "Other Linux systems (x86-64), one file"),
    ("-aarch64.AppImage", "Other Linux systems (ARM64), one file"),
    ("-x86_64-musl.tar.gz", "Alpine Linux (x86-64)"),
    ("-x86_64.tar.gz", "Linux (x86-64), archive"),
    ("-aarch64.tar.gz", "Linux (ARM64), archive"),
    (".dmg", "macOS 14 or later, preview"),
]
MOST = 100


def kind(name):
    return next((what for end, what in KINDS if name.endswith(end)), "")


def subjects(previous, folder):
    got = subprocess.run(["git", "-C", str(folder), "log", "--no-merges", "--format=%s", f"{previous}..HEAD"], check=True,
                         capture_output=True, encoding="utf-8").stdout.splitlines()
    return [s for s in got if s and not s.startswith("Version ")]


def notes(version, names, changes=None, unsigned=False, look_only=False):
    out = [f"## Conqueror {version}", "", "| File | For |", "|---|---|"]
    out += [f"| `{n}` | {kind(n)} |" for n in sorted(names) if n != "SHA256SUMS"]
    out += ["", "`SHA256SUMS` has the checksum of each file."]
    if "-" in version:
        out += ["", "This is a test release. Tests of this version continue, and it can have faults. Keep a backup of important files.",
                f"The next version replaces it. The Properties of the programs show {version.split('-')[0]}."]
    if unsigned:
        out += ["", "The setup program has no signature, so Windows can show a warning when you start it."]
    if look_only:
        out += ["", "In this version, the Disks view shows disks and does not change them."]
    if changes is None:
        out += ["", "This is the first release."]
    elif changes:
        out += ["", "### Changes", "", *[f"- {c}" for c in changes[:MOST]]]
        if len(changes) > MOST:
            out += [f"- and {len(changes) - MOST} more"]
    return "\n".join(out) + "\n"


def main():
    p = argparse.ArgumentParser(description="The text of a draft release")
    p.add_argument("--version", required=True)
    p.add_argument("--files", type=Path, required=True)
    p.add_argument("--previous", default="")
    p.add_argument("--unsigned", action="store_true")
    p.add_argument("--disks-look-only", action="store_true")
    a = p.parse_args()
    changes = subjects(a.previous, Path(__file__).resolve().parent) if a.previous else None
    sys.stdout.reconfigure(encoding="utf-8", newline="\n")
    sys.stdout.write(notes(a.version, [f.name for f in a.files.iterdir()], changes, a.unsigned, a.disks_look_only))


if __name__ == "__main__":
    main()
