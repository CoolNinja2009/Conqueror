#!/usr/bin/env python3
"""test_seeds.py: the real helper of seeds (ConquerorSeeds), killed at random times.

    python tools/test_seeds.py <folder with ConquerorSeeds and test_seeds> [--rounds 12] [--seed 1] [--where <folder>]
    python tools/test_seeds.py <folder> --state-in <folder>        the state is on another disk than the files
    unshare -Urm python3 tools/test_seeds.py <folder> --full       Linux: a disk that becomes full

It works on Windows and Linux, in a new folder below --where (default: the temporary folder), and removes that folder at the
end. The sources are copies, a ZIP archive and links to a small server in this program. The server also ends connections early,
answers with errors, and sends a whole file when a part was asked. After each kill, each file must be complete, or it must be a
seed. A program that reads can get an error while there is no helper, but it must never get wrong bytes.
"""
import argparse, hashlib, http.server, os, random, re, shutil, stat, subprocess, sys, tempfile, threading, time, zipfile

WINDOWS = os.name == "nt"
EXE = ".exe" if WINDOWS else ""
NO_BYTES = 0x1000 | 0x40000 | 0x400000          # offline, recall on open, recall on data access
ON, SHRINKING = 2, 1


def is_seed(path):
    s = os.lstat(path)
    return bool(s.st_file_attributes & NO_BYTES) if WINDOWS else stat.S_ISLNK(s.st_mode)


def on_disk(path):
    if WINDOWS:
        import ctypes
        high = ctypes.c_ulong()
        f = ctypes.windll.kernel32.GetCompressedFileSizeW
        f.restype = ctypes.c_ulong
        return f(path, ctypes.byref(high)) | high.value << 32
    return os.lstat(path).st_blocks * 512


def digest(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        while True:
            b = f.read(1 << 18)
            if not b:
                return h.hexdigest()
            h.update(b)


class Links(http.server.ThreadingHTTPServer):
    """Gives the files of a folder. faults: the part of the answers that are bad."""
    daemon_threads = True

    def __init__(self, folder):
        self.folder, self.faults, self.asked, self.rnd = folder, 0.0, 0, random.Random(7)
        super().__init__(("127.0.0.1", 0), Answer)
        threading.Thread(target=self.serve_forever, daemon=True).start()

    def handle_error(self, request, client_address):
        pass                                     # the helper was killed in the middle of an answer


class Answer(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *a):
        pass

    def do_GET(self):
        s = self.server
        s.asked += 1
        fault = s.rnd.choice(("error", "whole", "short")) if s.rnd.random() < s.faults else ""
        data = open(os.path.join(s.folder, os.path.basename(self.path)), "rb").read()
        tag = '"' + hashlib.md5(data).hexdigest() + '"'
        if fault == "error":
            self.send_response(503)
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        m = re.match(r"bytes=(\d+)-(\d*)$", self.headers.get("Range", ""))
        first, last = 0, len(data) - 1
        if m and fault != "whole" and self.headers.get("If-Range", tag) == tag:
            first = int(m[1])
            last = min(int(m[2]) if m[2] else last, last)
            self.send_response(206)
            self.send_header("Content-Range", f"bytes {first}-{last}/{len(data)}")
        else:
            self.send_response(200)
        part = data[first:last + 1]
        self.send_header("ETag", tag)
        self.send_header("Accept-Ranges", "bytes")
        self.send_header("Content-Length", str(len(part)))
        self.end_headers()
        if fault == "short":
            part = part[:len(part) // 2]
            self.close_connection = True
        self.wfile.write(part)


class Bench:
    def __init__(self, args, root=None):
        self.bin = os.path.abspath(args.bin)
        self.root = root or tempfile.mkdtemp(prefix="conqueror-seeds-", dir=args.where)
        self.at, self.src, self.state = (os.path.join(self.root, n) for n in ("files", "sources", "state"))
        if args.state_in:
            self.state = tempfile.mkdtemp(prefix="conqueror-seeds-state-", dir=args.state_in)
        for d in (self.at, self.src, self.state):
            os.makedirs(d, exist_ok=True)
        self.helper = None
        self.bad = 0
        self.sums, self.dates, self.jobs = {}, {}, {}
        os.environ["XDG_CONFIG_HOME"] = os.path.join(self.root, "config")       # the start at sign-in of the test, not of the user

    def run(self, exe, *words, text=None, seconds=120):
        return subprocess.run([os.path.join(self.bin, exe + EXE), *words], input=text, capture_output=True, encoding="utf-8", timeout=seconds)

    def add(self, lines):
        r = self.run("test_seeds", "--add", self.state, text="".join("\t".join(l) + "\n" for l in lines))
        if r.returncode:
            self.fail(f"the jobs were not added ({r.returncode})")

    def list(self):
        rows = [l.split("\t") for l in self.run("test_seeds", "--list", self.state).stdout.splitlines()]
        seeds = {os.path.basename(r[3]): int(r[1]) for r in rows if r[0] == "seed"}
        failed = [tuple(map(int, r[1:])) for r in rows if r[0] == "failed"]
        return next((int(r[1]) for r in rows if r[0] == "jobs"), -1), failed, seeds

    def idle(self, seconds=60):
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            if self.list()[0] == 0:
                return True
            time.sleep(0.1)
        self.fail("the jobs do not end")
        return False

    def start(self):
        self.helper = subprocess.Popen([os.path.join(self.bin, "ConquerorSeeds" + EXE), "--state", self.state])

    def kill(self):
        self.helper.kill()
        self.helper.wait()
        for _ in range(100):                     # Linux: fusermount takes the mount away a moment later
            if WINDOWS or self.state not in open("/proc/self/mountinfo").read():
                break
            time.sleep(0.02)

    def fail(self, text):
        self.bad += 1
        print("  FAIL", text)

    def path(self, name):
        return os.path.join(self.at, name)

    def make(self, name, data, date):
        with open(self.path(name), "wb") as f:
            f.write(data)
        os.utime(self.path(name), (date, date))
        self.sums[name], self.dates[name] = hashlib.sha256(data).hexdigest(), date

    def look(self, when):
        """Each file is complete or a seed. Gives the number of seeds."""
        seeds = 0
        for n in self.sums:
            p = self.path(n)
            if not os.path.lexists(p):
                self.fail(f"{when}: {n} is away")
            elif is_seed(p):
                seeds += 1
            elif digest(p) != self.sums[n]:
                self.fail(f"{when}: wrong bytes in {n}")
        extra = set(os.listdir(self.at)) - set(self.sums)
        if extra and WINDOWS:
            self.fail(f"{when}: other files: {sorted(extra)[:4]}")
        return seeds

    def bring_back_all(self):
        r = self.run("ConquerorSeeds", "--state", self.state, "--bring-back-all")
        if r.returncode:
            self.fail(f"bring back all gave {r.returncode}: {self.list()[1]}")
        for n, s in self.sums.items():
            p = self.path(n)
            if is_seed(p) or digest(p) != s or int(os.path.getmtime(p)) != self.dates[n]:
                self.fail(f"at the end: {n} (a seed: {is_seed(p)})")
        if set(os.listdir(self.at)) != set(self.sums):
            self.fail(f"at the end, other files: {sorted(set(os.listdir(self.at)) ^ set(self.sums))[:4]}")
        print(f"  end: {len(self.sums)} files compared")

    def end(self):
        if self.helper and self.helper.poll() is None:
            self.run("ConquerorSeeds", "--state", self.state, "--quit")
            try:
                self.helper.wait(timeout=30)
            except subprocess.TimeoutExpired:
                self.fail("the helper does not end")
                self.kill()
        left = [n for n in self.sums if os.path.lexists(self.path(n)) and is_seed(self.path(n))]
        if left:
            print("  seeds are still there, so this folder stays:", self.root)
            return
        shutil.rmtree(self.state, ignore_errors=True)
        if os.path.ismount(self.root):
            subprocess.run(["umount", "-l", self.root])
        shutil.rmtree(self.root, ignore_errors=True)
        if os.path.exists(self.root):
            print("  this folder is still there:", self.root)


def crash(b, args):
    rnd = random.Random(args.seed)
    links = Links(b.src)
    pack = zipfile.ZipFile(os.path.join(b.src, "pack.zip"), "w")
    for i in range(args.files):
        name, kind = f"file {i} \u00e9.bin", i % 4
        data = rnd.randbytes(rnd.choice([1 << 20, (4 << 20) + 1, rnd.randrange(1 << 20, 12 << 20)]))
        b.make(name, data, 1_500_000_000 + i)
        src = []
        if kind in (0, 3):
            shutil.copyfile(b.path(name), os.path.join(b.src, f"copy {i}.bin"))
            src += ["copy", os.path.join(b.src, f"copy {i}.bin")]
        if kind == 1:
            pack.writestr(f"in/{name}", data, zipfile.ZIP_DEFLATED if i % 8 == 1 else zipfile.ZIP_STORED)
            src += ["archive", os.path.join(b.src, "pack.zip"), f"in/{name}"]
        if kind in (2, 3):
            with open(os.path.join(b.src, f"link{i}.bin"), "wb") as f:
                f.write(data)
            src += ["link", f"http://127.0.0.1:{links.server_port}/link{i}.bin"]
        b.jobs[name] = ["shrink", b.path(name), *src]
    pack.close()
    names = list(b.sums)
    print(f"{len(names)} files, {sum(os.path.getsize(b.path(n)) for n in names) / 1e6:.0f} MB, seed {args.seed}")
    b.add(b.jobs.values())
    read = errors = 0
    for i in range(args.rounds):
        links.faults = 0.25 if i % 2 else 0.0
        b.start()
        stop = threading.Event()

        def reader(k):                           # a program that opens files
            nonlocal read, errors
            r = random.Random(i * 10 + k)
            while not stop.is_set():
                n = r.choice(names)
                try:
                    good = digest(b.path(n)) == b.sums[n]
                    read += 1
                    if not good:
                        b.fail(f"round {i}: a program read wrong bytes: {n}")
                except OSError:
                    errors += 1                  # the helper ended, or the server gave no answer
                time.sleep(0.05)

        threads = [threading.Thread(target=reader, args=(k,)) for k in range(2)]
        for t in threads:
            t.start()
        life = rnd.uniform(0.05, 2.5)
        time.sleep(life / 2)
        some = rnd.sample(names, 6)
        b.add([["back" if rnd.random() < 0.4 else "again", b.path(n)] for n in some])
        time.sleep(life / 2)
        b.kill()
        stop.set()
        for t in threads:
            t.join(60)
            if t.is_alive():
                b.fail(f"round {i}: a program hangs after the end of the helper")
        print(f"  round {i}: {life:.1f} s, {b.look(f'round {i}')} seeds, {read} good reads, {errors} errors, {links.asked} requests")
    # all works again after the last kill
    links.faults = 0.0
    b.start()
    b.idle()
    for n in names:
        if not is_seed(b.path(n)):
            b.jobs[n] and b.add([["again", b.path(n)], b.jobs[n]] if n in b.list()[2] else [b.jobs[n]])
    b.idle()
    seeds = b.look("after the kills")
    print(f"  after the kills: {seeds} seeds, {sum(on_disk(b.path(n)) for n in names) / 1e6:.1f} MB on the disk")
    if seeds < len(names):
        b.fail(f"{len(names) - seeds} files did not become seeds: {b.list()[1][-4:]}")
    b.bring_back_all()
    # the shrinks wait or work now: the end of "bring back all" is also their end
    b.add(b.jobs.values())
    b.bring_back_all()
    b.idle()
    late = b.look("after bring back all")
    if late:
        b.fail(f"{late} files became seeds after bring back all")


def full(b, args):
    """The files and the state are on a small drive in memory. It has no room for a seed that comes back."""
    keep = tempfile.mkdtemp(prefix="conqueror-seeds-keep-", dir=args.where)
    try:
        for i in range(3):
            data = random.Random(i).randbytes(12 << 20)
            b.make(f"file {i}.bin", data, 1_500_000_000 + i)
            with open(os.path.join(keep, f"copy {i}.bin"), "wb") as f:
                f.write(data)
            b.jobs[i] = ["shrink", b.path(f"file {i}.bin"), "copy", os.path.join(keep, f"copy {i}.bin")]
        b.start()
        b.add(b.jobs.values())
        b.idle()
        print(f"  {b.look('small drive')} seeds, failed jobs: {b.list()[1]}")
        ballast = os.path.join(b.root, "ballast")
        try:
            with open(ballast, "wb") as f:
                while True:
                    f.write(b"x" * 65536)
        except OSError:
            pass
        for i in range(3):
            try:
                good = digest(b.path(f"file {i}.bin")) == b.sums[f"file {i}.bin"]
                print(f"  a read on the full drive: {'right bytes' if good else 'WRONG'}")
                if not good:
                    b.fail("a program read wrong bytes from a full drive")
            except OSError as e:
                print("  a read on the full drive:", e.strerror)
        b.look("full drive")
        os.remove(ballast)
        b.bring_back_all()
    finally:
        shutil.rmtree(keep, ignore_errors=True)


def main():
    p = argparse.ArgumentParser()
    p.add_argument("bin")
    p.add_argument("--rounds", type=int, default=12)
    p.add_argument("--files", type=int, default=24)
    p.add_argument("--seed", type=int, default=1)
    p.add_argument("--where")
    p.add_argument("--state-in")
    p.add_argument("--full", action="store_true")
    args = p.parse_args()
    if WINDOWS:
        import ctypes
        ctypes.windll.kernel32.SetErrorMode(3)
    root = None
    if args.full:
        root = tempfile.mkdtemp(prefix="conqueror-seeds-disk-", dir=args.where)
        subprocess.run(["mount", "-t", "tmpfs", "-o", "size=60m", "tmpfs", root], check=True)
    b = Bench(args, root)
    try:
        (full if args.full else crash)(b, args)
    finally:
        b.end()
    print("bad:", b.bad)
    return 1 if b.bad else 0


if __name__ == "__main__":
    sys.exit(main())
