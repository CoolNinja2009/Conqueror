#!/usr/bin/env python3
"""test_instant.py: the real helper of instant files (ConquerorInstant), killed at random times.

    python tools/test_instant.py <folder with ConquerorInstant and test_instant> [--rounds 12] [--seed 1] [--where <folder>]
    python tools/test_instant.py <folder> --speed                  the time until the files are there, and until the end
    unshare -Urm python3 tools/test_instant.py <folder> --drives   Linux: a full disk, and drives that go away and come back
    python tools/test_instant.py <folder> --drives                 Windows: a source that goes away (a drive letter of subst)

It works on Windows and Linux, in a new folder below --where (default: the temporary folder), and removes that folder at the
end. After each kill, each file in the target must be complete, or it must wait for its bytes. Nothing in between is right.
"""
import argparse, os, random, shlex, shutil, subprocess, sys, tempfile, threading, time

WINDOWS = os.name == "nt"
EXE = ".exe" if WINDOWS else ""
NO_BYTES = 0x1000 | 0x40000 | 0x400000          # offline, recall on open, recall on data access


def make_tree(root, rnd, files, largest):
    total = 0
    for i in range(files):
        folder = os.path.join(root, *[f"folder {rnd.randrange(4)}" for _ in range(rnd.randrange(4))])
        os.makedirs(folder, exist_ok=True)
        size = rnd.choice([0, 5, 700, 4096, rnd.randrange(300_000), rnd.randrange(largest)])
        path = os.path.join(folder, f"file {i} é.bin")
        with open(path, "wb") as f:
            f.write(rnd.randbytes(size))
        os.utime(path, (1_500_000_000 + i, 1_500_000_000 + i))
        total += size
    return total


def files_of(root):
    for folder, _, names in os.walk(root):
        for n in names:
            yield os.path.relpath(os.path.join(folder, n), root)


def waits(path):
    if WINDOWS:
        return bool(os.stat(path, follow_symlinks=False).st_file_attributes & NO_BYTES)
    try:
        return os.getxattr(path, "user.conqueror.waits") == b"1"
    except OSError:
        return False


def same(a, b):
    with open(a, "rb") as x, open(b, "rb") as y:
        while True:
            p, q = x.read(1 << 20), y.read(1 << 20)
            if p != q:
                return False
            if not p:
                return True


class Bench:
    def __init__(self, args):
        self.bin = os.path.abspath(args.bin)
        self.root = tempfile.mkdtemp(prefix="conqueror-instant-", dir=args.where)
        self.src, self.out, self.state = (os.path.join(self.root, n) for n in ("src", "out", "state"))
        for d in (self.src, self.out, self.state):
            os.mkdir(d)
        self.helper = None
        self.bad = 0
        os.environ["XDG_CONFIG_HOME"] = os.path.join(self.root, "config")       # the start at sign-in of the test, not of the user

    def tool(self, *words):
        r = subprocess.run([os.path.join(self.bin, "test_instant" + EXE), *words], capture_output=True, text=True)
        return r.returncode, r.stdout.strip()

    def submit(self, *names):
        code, text = self.tool("--submit", self.state, self.out, *[os.path.join(self.src, n) for n in names])
        if code:
            sys.exit(f"the job was refused: {text}")
        return text

    def status(self, job):
        for line in self.tool("--status", self.state)[1].splitlines():
            w = line.split()
            if w[0] == job:
                return {"state": int(w[2]), "error": int(w[4]), "bytes": w[6], "files": w[8], "failed": int(w[10])}
        return {"state": 0, "error": 0, "bytes": "", "files": "", "failed": 0}

    def start(self, limit=0):
        env = dict(os.environ)
        if limit:
            env["CONQUEROR_INSTANT_LIMIT"] = str(limit)
        self.helper = subprocess.Popen([os.path.join(self.bin, "ConquerorInstant" + EXE), "--state", self.state], env=env)

    def sign_in(self):
        """The command that starts the helper at the next sign-in, or None."""
        if WINDOWS:
            import winreg
            with winreg.OpenKey(winreg.HKEY_CURRENT_USER, r"Software\Microsoft\Windows\CurrentVersion\Run") as k:
                for i in range(winreg.QueryInfoKey(k)[1]):
                    name, text, _ = winreg.EnumValue(k, i)
                    if self.state in str(text):
                        return text
            return None
        folder = os.path.join(self.root, "config", "autostart")
        for n in os.listdir(folder) if os.path.isdir(folder) else []:
            for line in open(os.path.join(folder, n)):
                if line.startswith("Exec=") and self.state in line:
                    return line[5:].strip()
        return None

    def kill(self):
        self.helper.kill()
        self.helper.wait()
        for _ in range(100):                     # Linux: fusermount takes the mount away a moment later
            if WINDOWS or self.root not in open("/proc/self/mountinfo").read():
                break
            time.sleep(0.02)

    def until(self, job, states, seconds):
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            s = self.status(job)
            if s["state"] in states:
                return s
            time.sleep(0.02)
        return self.status(job)

    def fail(self, text):
        self.bad += 1
        print("  FAIL", text)

    def end(self):
        if self.helper and self.helper.poll() is None:
            self.kill()
        for d in ("usb", "disk", "keep", "seen"):
            if os.path.ismount(os.path.join(self.root, d)):
                subprocess.run(["umount", "-l", os.path.join(self.root, d)])
        shutil.rmtree(self.root, ignore_errors=True)
        if os.path.exists(self.root):
            print("  this folder is still there:", self.root)


COPYING, DONE, REFUSED = 2, 7, 9


def crash(b, args):
    rnd = random.Random(args.seed)
    total = make_tree(os.path.join(b.src, "trip"), rnd, 160, 1_500_000)
    with open(os.path.join(b.src, "loose.bin"), "wb") as f:
        f.write(rnd.randbytes(5_000_000))
    names = list(files_of(b.src))
    print(f"{len(names)} files, {total / 1e6:.0f} MB, seed {args.seed}")
    job = b.submit("trip", "loose.bin")
    done = 0
    for i in range(args.rounds):
        b.start(limit=max(2000, total // 1024 // args.rounds))
        stop = threading.Event()

        def reader():                            # a program that opens files during the copy
            r = random.Random(i)
            while not stop.is_set():
                n = r.choice(names)
                try:
                    if not same(os.path.join(b.src, n), os.path.join(b.out, n)) and not stop.is_set():
                        b.fail(f"a program read wrong bytes: {n}")
                except OSError:
                    time.sleep(0.01)             # not there yet, or the helper ended

        t = threading.Thread(target=reader)
        t.start()
        time.sleep(rnd.uniform(0.02, 1.2))
        stop.set() if rnd.random() < 0.3 else None
        b.kill()
        stop.set()
        t.join()
        complete = 0
        for n in names:
            p = os.path.join(b.out, n)
            if os.path.exists(p) and not waits(p):
                if same(os.path.join(b.src, n), p):
                    complete += 1
                else:
                    b.fail(f"round {i}: only a part of {n} ({os.path.getsize(p)} bytes)")
            elif WINDOWS and done and not os.path.lexists(p):
                b.fail(f"round {i}: {n} is away")
        if complete < done:
            b.fail(f"round {i}: {done - complete} complete files are away")
        done = complete
        print(f"  round {i}: {complete} of {len(names)} files are complete")
    # the last start is the one of the sign-in after a restart of the computer
    line = b.sign_in()
    if not line:
        b.fail("no start at the next sign-in")
        b.start()
    else:
        b.helper = subprocess.Popen(line if WINDOWS else shlex.split(line))
    s = b.until(job, (DONE, 8, REFUSED), 60)
    if s["state"] != DONE or s["failed"]:
        b.fail(f"the job did not end well: {s}")
    b.helper.wait(timeout=30)
    if b.sign_in():
        b.fail("the start at the next sign-in is still there")
    if sorted(files_of(b.out)) != sorted(names):
        b.fail(f"other names: {sorted(set(files_of(b.out)) ^ set(names))[:5]}")
    for n in names:
        p, q = os.path.join(b.src, n), os.path.join(b.out, n)
        if waits(q) or os.path.islink(q) or not same(p, q) or int(os.path.getmtime(p)) != int(os.path.getmtime(q)):
            b.fail(f"at the end: {n}")
    print(f"  end: {len(names)} files compared")


def compare(b, src, out):
    names = sorted(files_of(src))
    if sorted(files_of(out)) != names:
        b.fail(f"other names: {sorted(set(files_of(out)) ^ set(names))[:5]}")
    for n in names:
        if waits(os.path.join(out, n)) or not same(os.path.join(src, n), os.path.join(out, n)):
            b.fail(f"at the end: {n}")
    print(f"  {len(names)} files compared")


def drive_letter(b, args):
    letter = next(c for c in "QRSTUVWXYZ" if not os.path.exists(c + ":\\")) + ":"
    total = make_tree(os.path.join(b.src, "trip"), random.Random(3), 60, 1_500_000)
    keep, b.src = b.src, letter + "\\"
    try:
        subprocess.run(["subst", letter, keep], check=True)
        job = b.submit("trip")
        b.start(limit=total // 1024 // 6)
        b.until(job, (COPYING, DONE, REFUSED), 10)
        time.sleep(1.0)
        subprocess.run(["subst", letter, "/D"], check=True)
        s = b.until(job, (3, DONE, REFUSED), 20)
        print("  the source is away:", s)
        time.sleep(1.5)
        if s["state"] != 3 or b.status(job)["failed"]:
            b.fail("the helper did not wait for the drive")
        subprocess.run(["subst", letter, keep], check=True)
        s = b.until(job, (DONE, REFUSED), 40)
        print("  the source is back:", s)
        if s["state"] != DONE or s["failed"]:
            b.fail("the job did not end well")
        b.helper.wait(timeout=30)
        compare(b, os.path.join(keep, "trip"), os.path.join(b.out, "trip"))
    finally:
        subprocess.run(["subst", letter, "/D"], capture_output=True)


def drives(b, args):
    """Two small drives in memory. A second mount of a drive is the drive that goes away and comes back."""
    def sh(*words):
        subprocess.run(words, check=True)

    keep, usb, disk, seen = (os.path.join(b.root, n) for n in ("keep", "usb", "disk", "seen"))
    for d in (keep, usb, disk, seen):
        os.mkdir(d)
    sh("mount", "-t", "tmpfs", "-o", "size=80m", "source", keep)
    sh("mount", "-t", "tmpfs", "-o", "size=300m", "target", seen)
    total = make_tree(os.path.join(keep, "trip"), random.Random(3), 60, 1_500_000)
    in_use = lambda s: (s["state"], s["error"], s["files"], s["failed"])
    b.src, b.out = usb, disk
    NO_SOURCE, NO_TARGET, FULL = 3, 4, 5

    print("a full disk")
    sh("mount", "--bind", keep, usb)
    sh("mount", "--bind", seen, disk)
    job = b.submit("trip")
    with open(os.path.join(disk, "other"), "wb") as f:
        free = os.statvfs(disk)
        f.write(bytes(free.f_bavail * free.f_frsize - 3_000_000))
    b.start()
    s = b.until(job, (FULL, DONE, REFUSED), 20)
    print("  state", in_use(s))
    if s["state"] != FULL:
        b.fail("the helper did not find the full disk")
    for n in files_of(os.path.join(disk, "trip")):
        p = os.path.join(disk, "trip", n)
        if not waits(p) and not same(os.path.join(keep, "trip", n), p):
            b.fail(f"only a part of {n}")
    os.remove(os.path.join(disk, "other"))
    s = b.until(job, (DONE, REFUSED), 30)
    print("  state", in_use(s))
    b.helper.wait(timeout=30)
    compare(b, os.path.join(keep, "trip"), os.path.join(disk, "trip"))
    shutil.rmtree(os.path.join(disk, "trip"))

    for what, mount, real, state in (("the source goes away", usb, keep, NO_SOURCE), ("the target goes away", disk, seen, NO_TARGET)):
        print(what)
        job = b.submit("trip")
        b.start(limit=total // 1024 // 6)
        b.until(job, (COPYING, DONE, REFUSED), 10)
        time.sleep(1.0)
        sh("umount", "-l", mount)
        s = b.until(job, (state, DONE, REFUSED), 20)
        print("  state", in_use(s))
        if s["state"] != state:
            b.fail("the helper did not find it")
        time.sleep(1.5)
        if b.status(job)["failed"]:
            b.fail("it counted files as failed")
        sh("mount", "--bind", real, mount)
        s = b.until(job, (COPYING, DONE), 20)
        print("  back: state", in_use(s))
        s = b.until(job, (DONE, REFUSED), 40)
        print("  state", in_use(s))
        if s["state"] != DONE or s["failed"]:
            b.fail("the job did not end well")
        b.helper.wait(timeout=30)
        compare(b, os.path.join(keep, "trip"), os.path.join(disk, "trip"))
        left = [n for n in os.listdir(disk) if n != "trip"]
        if left:
            b.fail(f"left in the target: {left}")
        shutil.rmtree(os.path.join(disk, "trip"))


def speed(b, args):
    for name, files, size in (("many", 5000, 20_000), ("large", 4, 250_000_000)):
        root = os.path.join(b.src, name)
        block = random.Random(5).randbytes(1 << 20)
        for i in range(files):
            d = os.path.join(root, str(i // 200))
            os.makedirs(d, exist_ok=True)
            with open(os.path.join(d, f"{i}.bin"), "wb") as f:
                for at in range(0, size, 1 << 20):
                    f.write(block[: min(size - at, 1 << 20)])
        t0 = time.monotonic()
        shutil.copytree(root, os.path.join(b.out, name + " plain"))
        plain = time.monotonic() - t0
        t0 = time.monotonic()
        job = b.submit(name)
        t1 = time.monotonic()
        b.start()
        b.until(job, (COPYING, 3, 4, 5, 6, DONE, 8, REFUSED), 60)
        t2 = time.monotonic()
        with open(os.path.join(b.out, name, str((files - 1) // 200), f"{files - 1}.bin"), "rb") as f:
            f.seek(size - 4096)
            ok = f.read() == block[(size - 4096) % (1 << 20):][:4096]
        t3 = time.monotonic()
        s = b.until(job, (DONE, 8, REFUSED), 100)
        t4 = time.monotonic()
        print(f"  {name}: {files} files, {files * size / 1e6:.0f} MB. Look at the sources {t1 - t0:.2f} s, all names there after {t2 - t0:.2f} s, "
              f"the last bytes of the last file {(t3 - t2) * 1000:.0f} ms, end {t4 - t0:.2f} s. A plain copy: {plain:.2f} s")
        if not ok or s["state"] != DONE:
            b.fail(f"{name}: {s}")
        b.helper.wait(timeout=30)


def main():
    a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    a.add_argument("bin")
    a.add_argument("--rounds", type=int, default=12)
    a.add_argument("--seed", type=int, default=1)
    a.add_argument("--where")
    a.add_argument("--speed", action="store_true")
    a.add_argument("--drives", action="store_true")
    args = a.parse_args()
    b = Bench(args)
    try:
        (speed if args.speed else (drive_letter if WINDOWS else drives) if args.drives else crash)(b, args)
    finally:
        b.end()
    print("failed" if b.bad else "passed")
    return 1 if b.bad else 0


if __name__ == "__main__":
    sys.exit(main())
