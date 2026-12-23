# Records real Conqueror footage for the launch video. Each take is a list of steps for one run of the app.
# The app runs on Bare's fixed clock (BARE_RECORD). BARE_EVENTS plays the mouse and the keys. The same mouse path
# goes to <take>.json, so the video can draw its own pointer at the correct place.
#
#   python promo\launch\capture.py --exe <Conqueror.exe> --out <folder> [--state <folder>] [take ...]
import argparse
import json
import math
import os
import pathlib
import random
import shutil
import sqlite3
import subprocess
import tempfile
import time

FPS = 60


class Take:
    """Makes the event script. Times are in seconds. The pointer moves as a hand does: it starts slowly, arrives
    a little past the target and then comes back."""

    def __init__(self, name, seconds, folder, look='liquid-light', size=(1280, 720), zoom=2, seed=1, settings=None,
                 env=None, clear=None, seeds=0, after=None):
        # Opaque glass: the desktop of the person who records is not in the video.
        self.settings = {'glass': 'opaque', **(settings or {})}
        self.name, self.seconds, self.folder, self.look = name, seconds, folder, look
        self.size, self.zoom = size, zoom
        self.env, self.clear = env or {}, clear   # clear: the target folder of a copy. The take leaves it empty
        self.seeds = seeds                        # how many seeds the take makes. All their bytes come back after it
        self.after = after                        # the take that continues with this state when all seeds are ready
        self.ev, self.path, self.clicks, self.keys = [], [], [], []
        self.t, self.x, self.y = 0.0, size[0] * .62, size[1] * .7
        self.rnd = random.Random(seed)

    def f(self, t=None):
        return max(2, int(round((self.t if t is None else t) * FPS)) + 1)

    def wait(self, s):
        self.t += s
        return self

    def at(self, t):
        self.t = max(self.t, t)
        return self

    def move(self, x, y, dur=.55, over=True):
        x0, y0, t0 = self.x, self.y, self.t
        n = max(2, int(dur * FPS))
        dx, dy = x - x0, y - y0
        dist = math.hypot(dx, dy) or 1
        bow = self.rnd.uniform(-.09, .09) * dist
        past = self.rnd.uniform(.02, .05) if over and dist > 120 else 0
        for i in range(1, n + 1):
            u = i / n
            s = u * u * u * (10 - 15 * u + 6 * u * u)
            s += past * math.sin(math.pi * min(1, max(0, (u - .55) / .45))) * 1.4
            b = math.sin(math.pi * u) * bow
            px, py = x0 + dx * s - dy / dist * b, y0 + dy * s + dx / dist * b
            t = t0 + i / FPS
            if i % 2 == 0 or i == n:
                self.ev.append(f'{self.f(t)}:move:{px:.1f}:{py:.1f}')
            self.path.append([round(t, 4), round(px, 2), round(py, 2)])
        self.t, self.x, self.y = t0 + dur, x, y
        return self

    def click(self, x=None, y=None, dur=.55, right=False, twice=False):
        if x is not None:
            self.move(x, y, dur)
        self.t += .07
        k = 'r' if right else ''
        for _ in range(2 if twice else 1):
            f = self.f()
            self.ev += [f'{f}:{k}down:{self.x:.1f}:{self.y:.1f}', f'{f + 4}:{k}up:{self.x:.1f}:{self.y:.1f}']
            self.clicks.append(round(self.t, 4))
            self.t += .13
        return self

    def drag(self, x, y, dur=.8):
        f = self.f()
        self.ev.append(f'{f}:down:{self.x:.1f}:{self.y:.1f}')
        self.clicks.append(round(self.t, 4))
        self.t += .08
        self.move(x, y, dur, over=False)
        self.t += .05
        self.ev.append(f'{self.f()}:up:{x:.1f}:{y:.1f}')
        return self

    def key(self, chord, n=1, gap=.12):
        for _ in range(n):
            self.ev.append(f'{self.f()}:key:{chord}')
            self.keys.append([round(self.t, 4), chord])
            self.t += gap
        return self

    def type(self, text, cps=14):
        for c in text:
            self.ev.append(f'{self.f()}:text:' + ('\\;' if c == ';' else c))
            self.keys.append([round(self.t, 4), c])
            self.t += (1 / cps) * self.rnd.uniform(.55, 1.5) * (1.7 if c == ' ' else 1)
        return self

    def wheel(self, total, dur=.6):
        n = max(1, int(dur * FPS))
        for i in range(n):
            u = (i + .5) / n
            v = total / n * (math.pi / 2) * math.sin(math.pi * u)
            self.ev.append(f'{self.f(self.t + i / FPS)}:wheel:{v:.2f}')
        self.t += dur
        return self


def seed_settings(state, pairs):
    """Writes settings into the temporary state folder of a take. The app must have made state.db first."""
    db = sqlite3.connect(state / 'state.db')
    for k, v in pairs.items():
        db.execute('INSERT INTO settings (key, value, updated_at) VALUES (?, ?, 0) '
                   'ON CONFLICT(key) DO UPDATE SET value = excluded.value', (k, v))
    db.commit()
    db.close()


def run(take, exe, out, state=None):
    out.mkdir(parents=True, exist_ok=True)
    # Not below %TEMP%\\claude: Ravager refuses its rules when its data folder is there.
    base = pathlib.Path(os.environ['LOCALAPPDATA']) / 'Temp' / 'conq-launch'
    base.mkdir(parents=True, exist_ok=True)
    tmp = pathlib.Path(tempfile.mkdtemp(prefix='take-', dir=base))
    if state:
        shutil.copytree(state, tmp / 'state', dirs_exist_ok=True)
    record(take, exe, out, tmp)
    finish(take, exe, out, tmp)


def record(take, exe, out, tmp):
    env = dict(os.environ)
    env.update(CONQUEROR_STATE_DIR=str(tmp / 'state'), CONQUEROR_NET_DIR=str(tmp / 'net'), CONQUEROR_NET_SHEET='none',
               CONQUEROR_APPEARANCE=take.look, CONQUEROR_WINDOW='%dx%d' % take.size, CONQUEROR_ZOOM=str(take.zoom),
               BARE_RECORD=str(out / f'{take.name}.mp4'), BARE_RECORD_SECONDS=str(take.seconds),
               BARE_RECORD_FPS=str(FPS), GIT_CONFIG_COUNT='0', **take.env)
    (tmp / 'state').mkdir(exist_ok=True)
    ev = sorted(take.ev, key=lambda e: int(e.split(':', 1)[0]))
    script = '; '.join(ev)
    if script:
        env['BARE_EVENTS'] = script
    if len(script) > 32000:
        raise SystemExit(f'{take.name}: the event script is too long ({len(script)})')
    if take.settings and (tmp / 'state' / 'state.db').exists():
        seed_settings(tmp / 'state', take.settings)
    try:
        r = subprocess.run([str(exe), take.folder], env=env, capture_output=True, text=True, timeout=180)
        msg = [x for x in r.stderr.splitlines() if 'record' in x]
        print(take.name, r.returncode, msg[-1:] or r.stderr[-300:])
    except subprocess.TimeoutExpired:
        print(take.name, 'TIMEOUT')
    (out / f'{take.name}.json').write_text(json.dumps(dict(
        fps=FPS, size=take.size, zoom=take.zoom, seconds=take.seconds, path=take.path, clicks=take.clicks,
        keys=take.keys)))


def finish(take, exe, out, tmp):
    if take.clear:   # the copy goes on without the app, so stop it before its state folder goes away
        helper = pathlib.Path(exe).with_name('ConquerorInstant.exe')
        left = subprocess.run([str(helper), '--state', str(tmp / 'state'), '--stop-all']).returncode
        if left:
            raise SystemExit(f'{take.name}: {left} copies did not stop. Look at {tmp}')
        for f in pathlib.Path(take.clear).glob('GX*.MP4'):
            f.unlink()
    if take.seeds:   # never remove the state folder of a seed: it has the hashes and the sources
        helper = str(pathlib.Path(exe).with_name('ConquerorSeeds.exe'))
        end = time.time() + 600
        while take.after and time.time() < end and subprocess.run([helper, '--state', str(tmp / 'state'), '--count']).returncode != take.seeds:
            time.sleep(1)
        if take.after:
            time.sleep(3)
            record(take.after, exe, out, tmp)
        call = lambda *o: subprocess.run([helper, '--state', str(tmp / 'state'), *o]).returncode
        for _ in range(20):   # a shrink job that waits makes a new seed after --bring-back-all, so look again when the helper ended
            call('--bring-back-all')
            call('--quit')
            time.sleep(2)
            if call('--count') == 0:
                break
        else:
            raise SystemExit(f'{take.name}: some seeds did not come back. Look at {tmp}')
    if take.name == 'setup':
        shutil.copytree(tmp / 'state', out / 'setup-state', dirs_exist_ok=True)
    shutil.rmtree(tmp, ignore_errors=True)


if __name__ == '__main__':
    import takes
    ap = argparse.ArgumentParser()
    ap.add_argument('--exe', required=True)
    ap.add_argument('--out', required=True)
    ap.add_argument('--state', help='a state folder that each take gets a copy of')
    ap.add_argument('names', nargs='*')
    a = ap.parse_args()
    for t in takes.all_takes():
        if t.name in a.names or not a.names and t.name != 'setup':
            run(t, pathlib.Path(a.exe), pathlib.Path(a.out), a.state)
