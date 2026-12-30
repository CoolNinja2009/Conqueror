"""Writes the license notices of the Rust crates in ConquerorRemote to one text file, as tools/rust_notices.ps1 does on Windows.

    python3 tools/linux/rust_notices.py <remote/Cargo.toml> <target triple> <output file> [features]
"""
import json, os, re, subprocess, sys

manifest, target, out = sys.argv[1:4]
features = sys.argv[4] if len(sys.argv) > 4 else ""      # a feature can add crates (write of disk/ adds chacha20)
more = ["--features", features] if features else []
run = lambda *a: subprocess.run(["cargo", *a, "--manifest-path", manifest, "--locked"], check=True, capture_output=True, text=True).stdout
tree = run("tree", "-e", "normal", "--target", target, "--prefix", "none", "--format", "{p}", *more)
wanted = {m.groups() for m in (re.match(r"(\S+) v(\S+)", line) for line in tree.splitlines()) if m}
packages = [p for p in json.loads(run("metadata", "--format-version", "1", *more))["packages"] if p["source"] and (p["name"], p["version"]) in wanted]
with open(out, "w", encoding="utf-8") as f:
    f.write("ConquerorRemote: the Rust crates that it contains, and their licenses.\nEach crate is used under one of the licenses that it offers.\n\n")
    for p in sorted(packages, key=lambda p: (p["name"], p["version"])):
        f.write("%s\n%s %s: %s\n%s\n%s\n" % ("=" * 78, p["name"], p["version"], p["license"], p.get("repository") or "", "=" * 78))
        folder = os.path.dirname(p["manifest_path"])
        # also one folder deeper: a library of another project inside the crate (zstd)
        names = os.listdir(folder)
        names += [os.path.join(d, n) for d in names if os.path.isdir(os.path.join(folder, d)) for n in os.listdir(os.path.join(folder, d))]
        files = sorted(n for n in names if re.match(r"(LICEN[CS]E|COPYING|NOTICE|UNLICENSE)", os.path.basename(n), re.I) and os.path.isfile(os.path.join(folder, n)))
        for n in files:
            with open(os.path.join(folder, n), encoding="utf-8", errors="replace") as t:
                f.write("--- %s\n%s\n\n" % (n, t.read().rstrip()))
        if not files:
            f.write("(The crate has no license file. Its license is %s.)\n" % p["license"])
        f.write("\n")
print("%d crates in %s" % (len(packages), out))
