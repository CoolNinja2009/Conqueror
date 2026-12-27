#!/usr/bin/env python3
"""version.py: the version of Conqueror, <major>.<minor>.<bump>. The guide is docs/notes/ci.md.

The only source is the line project(Conqueror VERSION a.b.c ...) in CMakeLists.txt. All programs, the setup program
and the packages read it. The tag of a release is v<version>.

The bump number of the next release comes from the tags: the highest bump of the same major.minor plus 1, or 0 when
major.minor has no release. SKIPPED has the numbers that no release gets. So a new major or minor starts again at 0.

    python tools/version.py show                          the version in CMakeLists.txt
    python tools/version.py next                          the version that the next release must have
    python tools/version.py check                         fails when the two are different
    python tools/version.py set bump|minor|major          writes the next version into CMakeLists.txt

--tags-file <file> reads the tags from a file (the output of `git tag` or `git ls-remote --tags`), else Git gives them.
"""
import argparse
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
LINE = re.compile(r"^(project\(Conqueror VERSION )(\d+)\.(\d+)\.(\d+)(?= )", re.M)
TAG = re.compile(r"(?:^|\s|refs/tags/)v(\d+)\.(\d+)\.(\d+)(?:\^\{\})?$")
SKIPPED = {(1, 0, 1)}       # numbers that only test builds had: an update must be higher than them
LIMIT = 65535       # the version data of a Windows program has 16 bits for each number


class Fault(Exception):
    pass


def text(v):
    return ".".join(map(str, v))


def read(path):
    data = path.read_bytes().decode("utf-8")
    found = LINE.findall(data)
    if len(found) != 1:
        raise Fault(f"{path}: expected one line `project(Conqueror VERSION a.b.c ...`, found {len(found)}")
    v = tuple(int(n) for n in found[0][1:])
    if max(v) > LIMIT:
        raise Fault(f"{path}: {text(v)} has a number above {LIMIT}")
    return v


def write(path, v):
    data = path.read_bytes().decode("utf-8")
    path.write_bytes(LINE.sub(lambda m: m.group(1) + text(v), data).encode("utf-8"))


def parse_tags(lines):
    return {tuple(int(n) for n in m.groups()) for m in map(TAG.search, map(str.strip, lines)) if m}


def next_release(line, tags):
    """The next release of the major.minor `line`. A release that is lower than an older one is a fault."""
    same = [t[2] for t in tags if t[:2] == tuple(line)]
    v = (*line, max(same) + 1 if same else 0)
    while v in SKIPPED:
        v = (*line, v[2] + 1)
    if tags and max(tags) > v:
        raise Fault(f"{text(v)} is lower than the release {text(max(tags))}. Increase major or minor in CMakeLists.txt.")
    if max(v) > LIMIT:
        raise Fault(f"{text(v)} has a number above {LIMIT}")
    return v


def wanted(part, v, tags):
    if part == "major":
        return next_release((v[0] + 1, 0), tags)
    if part == "minor":
        return next_release((v[0], v[1] + 1), tags)
    return next_release(v[:2], tags)


def main(argv=None):
    p = argparse.ArgumentParser(description="The version of Conqueror")
    p.add_argument("--file", type=Path, default=ROOT / "CMakeLists.txt")
    p.add_argument("--tags-file", type=Path)
    sub = p.add_subparsers(dest="do", required=True)
    for name in ("show", "next", "check"):
        sub.add_parser(name)
    sub.add_parser("set").add_argument("part", choices=("bump", "minor", "major"))
    a = p.parse_args(argv)
    try:
        v = read(a.file)
        if a.do == "show":
            print(text(v))
            return 0
        if a.tags_file:
            lines = a.tags_file.read_text(encoding="utf-8").splitlines()
        else:
            lines = subprocess.run(["git", "-C", str(ROOT), "tag", "--list", "v*"], check=True, capture_output=True,
                                   text=True).stdout.splitlines()
        n = wanted(a.part if a.do == "set" else "bump", v, parse_tags(lines))
        if a.do == "check" and n != v:
            raise Fault(f"CMakeLists.txt has {text(v)}, but the next release is {text(n)}. "
                        "Run the workflow `Version bump`, or `python tools/version.py set bump`.")
        if a.do == "set" and n != v:
            write(a.file, n)
        print(text(n))
        return 0
    except (Fault, OSError, subprocess.CalledProcessError) as e:
        print(f"version.py: {e}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
