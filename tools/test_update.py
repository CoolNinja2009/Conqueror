"""test_update.py <Conqueror.exe>: the updates from end to end, with a server on this computer and a made-up setup program.

The program must be a build with CONQUEROR_DEV_TOOLS=ON. The test uses its own state folder and starts no real setup: the made-up file
is never run, because this copy of Conqueror was not installed by setup. It checks what arrives in the folder "updates".
Cases: a new version, a download that continues, a wrong checksum, no answer, and a server without releases."""
import hashlib, http.server, json, os, shutil, subprocess, sys, tempfile, threading, time

EXE = os.path.abspath(sys.argv[1])
DATA = os.urandom(3 << 20)
NAME = "Conqueror-99.0.0-setup.exe"
mode, ranges = "good", []


class Server(http.server.BaseHTTPRequestHandler):
    def log_message(self, *a):
        pass

    def reply(self, code, body, head=()):
        self.send_response(code)
        for k, v in head:
            self.send_header(k, v)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        root = f"http://127.0.0.1:{self.server.server_port}/"
        files = root + "releases/download/v99.0.0/"
        if self.path.startswith("/repos/"):
            if mode == "none":
                return self.reply(404, b"{}")
            if mode == "down":
                return self.reply(500, b"")
            rel = [{"tag_name": "v99.0.0", "html_url": root + "releases/tag/v99.0.0", "draft": False, "prerelease": False,
                    "assets": [{"name": n, "browser_download_url": files + n} for n in (NAME, "SHA256SUMS")]}]
            return self.reply(200, json.dumps(rel).encode())
        if self.path.endswith("SHA256SUMS"):
            h = hashlib.sha256(b"other" if mode == "wrong" else DATA).hexdigest()
            return self.reply(200, f"{h}  {NAME}\n".encode())
        if self.path.endswith(NAME):
            r = self.headers.get("Range")
            ranges.append(r)
            if r:
                at = int(r.split("=")[1].split("-")[0])
                if at >= len(DATA):
                    return self.reply(416, b"")
                return self.reply(206, DATA[at:], [("Content-Range", f"bytes {at}-{len(DATA) - 1}/{len(DATA)}")])
            return self.reply(200, DATA)
        self.reply(404, b"")


def run(port, state, wait):
    env = dict(os.environ, CONQUEROR_STATE_DIR=state, CONQUEROR_NET_SHEET="none", CONQUEROR_PROFILE_PANEL="none", CONQUEROR_NO_SPARE="1",
               CONQUEROR_UPDATE_API=f"http://127.0.0.1:{port}/", CONQUEROR_UPDATE_ROOT=f"http://127.0.0.1:{port}/", CONQUEROR_UPDATE_TEST="1",
               CONQUEROR_WINDOW="900x600")
    p = subprocess.Popen([EXE, state], env=env)
    try:
        end = time.time() + 6
        while time.time() < end and not wait():
            time.sleep(0.1)
        got = wait()
        time.sleep(0.5)
    finally:
        p.kill()                    # this process is the one that the test started
        p.wait()
    return got


def main():
    global mode
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Server)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    port, bad = server.server_port, 0

    def check(name, ok):
        nonlocal bad
        bad += not ok
        print(("ok    " if ok else "FAIL  ") + name, flush=True)

    root = tempfile.mkdtemp(prefix="cq-update-")
    try:
        def case(name):
            d = os.path.join(root, name)
            os.makedirs(os.path.join(d, "updates"))
            return d, os.path.join(d, "updates", NAME)

        def whole(f):
            return lambda: os.path.exists(f) and open(f, "rb").read() == DATA

        d, f = case("new")
        check("a new version arrives and is complete", run(port, d, whole(f)) and not os.path.exists(f + ".part"))
        n = len(ranges)
        check("the next start uses the file that is there", run(port, d, lambda: False) is False and len(ranges) == n and whole(f)())
        d, f = case("continue")
        with open(f + ".part", "wb") as o:
            o.write(DATA[:1 << 20])
        check("a download continues", run(port, d, whole(f)) and ranges[-1:] == [f"bytes={1 << 20}-"])
        d, f = case("all")
        with open(f + ".part", "wb") as o:
            o.write(DATA)
        check("a part with all bytes becomes the file", run(port, d, whole(f)))
        d, f = case("damaged")
        with open(f + ".part", "wb") as o:
            o.write(b"x" * 1000)
        check("a damaged part goes", run(port, d, lambda: ranges[-1:] == ["bytes=1000-"] and not os.path.exists(f + ".part")) and not os.path.exists(f))
        mode = "wrong"
        d, f = case("wrong")
        n = len(ranges)
        check("a file with a wrong checksum goes", run(port, d, lambda: len(ranges) > n and not os.path.exists(f + ".part")) and not os.path.exists(f))
        for mode in ("none", "down"):
            d, f = case(mode)
            run(port, d, lambda: False) if mode == "none" else None
            check(f"no file without a release ({mode})", os.listdir(os.path.join(d, "updates")) == [])
    finally:
        shutil.rmtree(root, ignore_errors=True)
    print("failed:", bad)
    return bad != 0


sys.exit(main())
