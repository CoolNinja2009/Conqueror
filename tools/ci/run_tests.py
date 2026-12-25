#!/usr/bin/env python3
"""run_tests.py: runs ctest on a runner of GitHub, without the tests that can reach a disk (tools/ci/tests.json).

    python tools/ci/run_tests.py --build build --system windows [--config Release] [--jobs 2] [--known] [--allow apfs]
    python tools/ci/run_tests.py --check-list       compares tests.json with the names in the CMake files, and runs nothing

Tests that are known to fail on these runners do not stop the job. The summary names them. --known runs them after the others.
A test whose name tells of disks and that is not in tests.json stops the job before a test starts.
"""
import argparse
import json
import os
import re
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
ABOUT_DISKS = re.compile(r"disk|clone|wipe|erase|partition|volume|pool|iscsi|apfs|compress|luks|bitlocker", re.I)


def load():
    return json.loads((HERE / "tests.json").read_text(encoding="utf-8"))


def not_sorted_out(names, lists):
    """The tests about disks that nobody put into a list of tests.json."""
    return sorted(n for n in names if ABOUT_DISKS.search(n) and n not in lists["disk"] and n not in lists["no_disk"])


def select(names, lists, system, allow=()):
    """(tests to run, tests that are known to fail, tests that do not run)"""
    unknown = not_sorted_out(names, lists)
    if unknown:
        raise SystemExit(f"These tests are about disks and are not in tools/ci/tests.json: {', '.join(unknown)}. "
                         "Put each one into `disk` (it does not run here) or `no_disk`, with the reason.")
    out = [n for n in names if (n in lists["disk"] and n not in allow) or n in lists["other_workflow"]]
    known = [n for n in names if n in lists["known_failures"][system] and n not in out]
    return [n for n in names if n not in out and n not in known], known, out


def names_in_cmake():
    names = set()
    for path in [ROOT / "CMakeLists.txt", *sorted((ROOT / "cmake").glob("*.cmake"))]:
        text = re.sub(r"#.*", "", path.read_text(encoding="utf-8"))
        names.update(re.findall(r"add_test\(NAME ([A-Za-z0-9_]+)", text))
        names.update(re.findall(r"mac_test\(([a-z0-9_]+)", text))
        for m in re.finditer(r"foreach\((\w+) ([^)]*)\)(.*?)endforeach\(\)", text, re.S):
            for prefix, suffix in re.findall(r"add_test\(NAME ([A-Za-z0-9_]*)\$\{%s\}([A-Za-z0-9_]*)" % m.group(1), m.group(3)):
                names.update(prefix + n + suffix for n in m.group(2).split())
    return names


def check_list(lists):
    names = names_in_cmake()
    faults = [f"not in tests.json: {n}" for n in not_sorted_out(names, lists)]
    listed = [*lists["disk"], *lists["no_disk"], *lists["other_workflow"]]
    listed += [n for group in lists["known_failures"].values() for n in group]
    # Not a fault: a branch can name a test that comes with a different branch
    print("".join(f"note: tests.json has {n}, and no CMake file has it\n" for n in listed if n not in names), end="")
    faults += [f"in `disk` and in `no_disk`: {n}" for n in lists["disk"] if n in lists["no_disk"]]
    print("\n".join(faults) or f"tests.json agrees with the {len(names)} names in the CMake files")
    return 1 if faults else 0


def ctest_names(build, config):
    version = subprocess.run(["ctest", "--version"], check=True, capture_output=True, text=True).stdout
    number = tuple(int(n) for n in re.search(r"(\d+)\.(\d+)", version).groups())
    if number < (3, 29):        # --tests-from-file
        raise SystemExit("run_tests.py needs CTest 3.29 or later")
    got = subprocess.run(["ctest", "--test-dir", str(build), "-C", config, "--show-only=json-v1"], check=True,
                         capture_output=True, encoding="utf-8").stdout
    return [t["name"] for t in json.loads(got)["tests"]]


def run(build, config, jobs, names, label):
    listed = build / f"ci-{label}.txt"
    listed.write_text("\n".join(names) + "\n", encoding="utf-8")
    return subprocess.run(["ctest", "--test-dir", str(build), "-C", config, "--output-on-failure", "--timeout", "300",
                           "-j", str(jobs), "--no-tests=error", "--tests-from-file", str(listed),
                           "--output-junit", str(build / f"ci-{label}.xml")]).returncode


def main():
    p = argparse.ArgumentParser(description="Runs ctest without the tests that can reach a disk")
    p.add_argument("--check-list", action="store_true")
    p.add_argument("--build", type=Path)
    p.add_argument("--system", choices=("windows", "linux", "macos"))
    p.add_argument("--config", default="Release")
    p.add_argument("--jobs", type=int, default=2)
    p.add_argument("--known", action="store_true", help="also run the tests that are known to fail here")
    p.add_argument("--allow", action="append", default=[], help="a test of the list `disk` that a person permits")
    a = p.parse_args()
    lists = load()
    if a.check_list:
        return check_list(lists)
    if not a.build or not a.system:
        p.error("--build and --system are necessary")
    build = a.build.resolve()
    good, known, out = select(ctest_names(build, a.config), lists, a.system, a.allow)
    print(f"{len(good)} tests run, {len(known)} are known to fail here, {len(out)} do not run: {', '.join(out)}", flush=True)
    if not good:
        raise SystemExit("No test is left to run. Look at the build.")
    result = run(build, a.config, a.jobs, good, "tests")
    lines = [f"### Tests, {a.system}", "", f"- {len(good)} tests: {'passed' if result == 0 else '**failed**'}"]
    if known and not a.known:
        lines.append(f"- {len(known)} tests are known to fail here and did not run: {', '.join(known)}")
    elif known:
        now = run(build, a.config, 1, known, "known")
        lines.append(f"- {len(known)} tests that are known to fail here: "
                     + ("all pass now, so remove them from `known_failures`" if now == 0 else "still not all pass")
                     + f" ({', '.join(known)})")
    lines.append(f"- {len(out)} tests do not run here (`tools/ci/tests.json`)")
    summary = os.environ.get("GITHUB_STEP_SUMMARY")
    if summary:
        with open(summary, "a", encoding="utf-8") as f:
            f.write("\n".join(lines) + "\n\n")
    print("\n".join(lines))
    return result


if __name__ == "__main__":
    sys.exit(main())
