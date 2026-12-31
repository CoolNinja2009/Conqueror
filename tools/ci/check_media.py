#!/usr/bin/env python3
"""Reads each media package of cmake/media_packages.cmake from its address and compares the size and the SHA-256.

    python tools/ci/check_media.py

The workflow Release runs it before the build. A setup program must never name a package that is not online.
"""
import hashlib
import re
import sys
import urllib.error
import urllib.request
from pathlib import Path

LIST = Path(__file__).resolve().parent.parent.parent / "cmake" / "media_packages.cmake"
ENTRY = re.compile(r"^conqueror_media_package\((\S+) (\S+)\s+URL (\S+)\s+SIZE (\d+)\s+SHA256 ([0-9a-f]{64})\s+FILES((?:\s+\S+ [0-9a-f]{64})+)\)", re.M)


def packages(text):
    found = []
    for name, version, url, size, sha256, files in ENTRY.findall(text):
        words = files.split()
        found.append({"name": name, "version": version, "url": url, "size": int(size), "sha256": sha256, "files": dict(zip(words[::2], words[1::2]))})
    return found


def fault(package):
    """None, or what is wrong."""
    h, size = hashlib.sha256(), 0
    try:
        with urllib.request.urlopen(package["url"], timeout=60) as answer:
            for piece in iter(lambda: answer.read(1 << 20), b""):
                h.update(piece)
                size += len(piece)
    except (urllib.error.URLError, OSError) as e:
        return f"{package['url']} is not online: {e}. Run the workflow Media and publish its draft."
    if size != package["size"]:
        return f"{package['url']} has {size} bytes, and the list says {package['size']}"
    if h.hexdigest() != package["sha256"]:
        return f"{package['url']} has the SHA-256 {h.hexdigest()}, and the list says {package['sha256']}"
    return None


def main():
    found = packages(LIST.read_text("utf-8"))
    faults = [f for f in map(fault, found) if f] if found else ["cmake/media_packages.cmake has no package"]
    for f in faults:
        print(f"::error::{f}")
    if not faults:
        print(f"{len(found)} media packages are online and correct: {', '.join(p['name'] + ' ' + p['version'] for p in found)}")
    return 1 if faults else 0


if __name__ == "__main__":
    sys.exit(main())
