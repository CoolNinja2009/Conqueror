"""test_media.py <build folder> [folder with the two packages]: the download of ffmpeg and libmpv from end to end, with the real packages and
a server on this computer.

The build must have CONQUEROR_DEV_TOOLS=ON. The packages are the .7z files that cmake/media_packages.cmake names (default: <build
folder>/media). The test uses a copy of the programs without media tools, and its own state folder. It opens no window. It checks: no server,
a download, a second start without a request, the row in About, and a player that starts before its library is there."""
import glob, http.server, os, shutil, subprocess, sys, tempfile, threading, time

BUILD = os.path.abspath(sys.argv[1])
MEDIA = os.path.abspath(sys.argv[2] if len(sys.argv) > 2 else os.path.join(BUILD, 'media'))
BIN = os.path.join(BUILD, 'bin', 'Release')
asked, down, slow = [], False, 0         # slow: seconds for each MB


class Server(http.server.BaseHTTPRequestHandler):
    def log_message(self, *a):
        pass

    def do_GET(self):
        asked.append(self.path)
        path = os.path.join(MEDIA, os.path.basename(self.path))
        if down or not os.path.isfile(path):
            return self.send_error(503)
        with open(path, 'rb') as f:
            data = f.read()
        self.send_response(200)
        self.send_header('Content-Length', str(len(data)))
        self.end_headers()
        try:
            for i in range(0, len(data), 1 << 20):
                self.wfile.write(data[i:i + (1 << 20)])
                if slow:
                    time.sleep(slow)
        except OSError:
            pass


def check(ok, what):
    print(('ok      ' if ok else 'FAILED  ') + what, flush=True)
    failed.append(what) if not ok else None


failed = []
server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Server)
threading.Thread(target=server.serve_forever, daemon=True).start()

with tempfile.TemporaryDirectory(prefix='conqueror-media-', ignore_cleanup_errors=True) as root:
    app, files, state = (os.path.join(root, n) for n in ('app', 'files', 'state'))
    os.makedirs(files)
    os.makedirs(state)
    shutil.copytree(BIN, app, ignore=lambda d, names: [n for n in names if n in ('ffmpeg', 'mpv') or n.startswith(('test_', 'bench_')) or n.endswith(('.pdb', '.lib', '.exp'))])
    exe, player = os.path.join(app, 'Conqueror.exe'), os.path.join(app, 'ConquerorPlayer.exe')
    env = dict(os.environ, CONQUEROR_STATE_DIR=state, CONQUEROR_MEDIA_ROOT=f'http://127.0.0.1:{server.server_port}')

    def get():
        asked.clear()
        t = time.time()
        code = subprocess.run([exe, '--get-media'], env=env, timeout=60).returncode
        return code, time.time() - t

    def script(program, lines, *args):
        name = os.path.join(root, 'a.test')
        with open(name, 'w') as f:
            f.write('\n'.join(lines) + '\n')
        r = subprocess.run([os.path.join(BIN, 'bare.exe'), 'test', program, name, '--timeout', '60', '--', *args], cwd=root, env=env, capture_output=True, text=True,
                           encoding='utf-8', errors='replace')
        if r.returncode:
            print(r.stdout + r.stderr)
        return r.returncode == 0

    def tools():
        return all(os.path.isfile(os.path.join(app, *p)) for p in (('ffmpeg', 'ffmpeg.exe'), ('ffmpeg', 'ffprobe.exe'), ('ffmpeg', 'package.txt'), ('mpv', 'libmpv-2.dll'), ('mpv', 'package.txt')))

    down = True
    check(get()[0] == 1 and not tools(), 'without a server: the end code is 1')
    about = ['key shortcut+l', 'key shortcut+a', 'type ":about"', 'key enter']
    check(script(exe, about + ['wait 3', 'expect text "Couldn\'t get ffmpeg from GitHub. Check your internet connection."'], files), 'About tells that there is no server')
    down, slow = False, 0.2
    p = subprocess.Popen([exe, '--get-media'], env=env)
    while not asked and p.poll() is None:
        time.sleep(0.05)
    t = time.time()
    subprocess.run([exe, '--spare-quit'], env=env, timeout=20)
    check(p.wait(5) == 1 and time.time() - t < 4 and not tools(), 'setup can end the download')
    slow = 0.008
    check(script(player, ['expect button "Close"', 'shot "player-wait.png"', 'expect button "Close" #wait_close gone', 'shot "player-ready.png"']), 'the player shows the download, and then its own window')
    slow = 0
    dll = os.path.join(app, 'mpv', 'libmpv-2.dll')
    os.replace(dll, dll + '.good')
    with open(dll, 'wb') as f:
        f.write(b'damaged')
    check(script(player, ['expect text "The player can\'t use its video tools. In Conqueror, open Settings > About and choose Check again."', 'expect button "Close"']),
          'a damaged libmpv: the player tells what to do')
    os.replace(dll + '.good', dll)
    code, seconds = get()
    check(code == 0 and tools(), f'the download ({seconds:.1f} s)')
    check(get()[0] == 0 and not asked, 'a second run asks for nothing')
    check(script(exe, about + ['wait 3', 'expect text "Ready. They make thumbnails, play videos and export edits."', 'expect button "Check again"', 'shot "about.png"'], files), 'About tells that the tools are there')
    for name in ('player-wait.png', 'player-ready.png', 'about.png'):
        for at in glob.glob(os.path.join(root, '**', name), recursive=True):
            shutil.copy(at, BUILD)
    v = subprocess.run([os.path.join(app, 'ffmpeg', 'ffmpeg.exe'), '-version'], capture_output=True, text=True)
    check(v.returncode == 0 and v.stdout.startswith('ffmpeg version'), 'ffmpeg runs')
    left = [n for n in os.listdir(app) if n.endswith(('.new', '.old'))] + [n for n in os.listdir(os.path.join(state, 'media')) if n != 'media.lock']
    check(not left, 'nothing is left over ' + ' '.join(left))

print(f'{len(failed)} failed')
sys.exit(1 if failed else 0)
