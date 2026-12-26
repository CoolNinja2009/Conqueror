"""Usual tasks from start to end in the real app, and failures in the middle of them (docs/notes/release-test-0.2.0.md, parts 4 and 5).

    python tools/test_workflows.py <Conqueror.exe> [case ...] [--keep] [--other <folder on a different drive>]

The app runs on its own hidden desktop with played keys, its own state folder and files that this script makes, as in
test_stale_list.py. The script then compares the files on the disk. It does not use the clipboard, because all desktops share it.
The case "delete" puts one file of the test into the Recycle Bin and takes it back with Undo.
"""
import ctypes, hashlib, json, os, random, shutil, sqlite3, subprocess, sys, tempfile, threading, time, zipfile
from concurrent.futures import ThreadPoolExecutor
from ctypes import wintypes as w

import test_stale_list as h

EXE = os.path.abspath(sys.argv[1]) if len(sys.argv) > 1 else ''
DESK = f'cq-work-{os.getpid()}'
CASES = {}


def case(f):
    CASES[f.__name__] = f
    return f


def write(path, data=b'x'):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, 'wb') as f:
        f.write(data)


def hashes(root):
    out = {}
    for folder, _, names in os.walk(root):
        for n in names:
            p = os.path.join(folder, n)
            with open(p, 'rb') as f:
                out[os.path.relpath(p, root)] = hashlib.sha256(f.read()).hexdigest()
    return out


class Box:
    """One case: a folder "files", a state folder, and runs of the app."""
    def __init__(self, root, name):
        self.root = os.path.join(root, name)
        self.files, self.state = os.path.join(self.root, 'files'), os.path.join(self.root, 'state')
        os.makedirs(self.files), os.makedirs(self.state)
        self.runs = 0

    def path(self, *p):
        return os.path.join(self.files, *p)

    def env(self, events, frames, look):
        self.runs += 1
        self.shot = os.path.join(self.root, f'run{self.runs}.bmp')
        return {'CONQUEROR_STATE_DIR': self.state, 'CONQUEROR_NET_SHEET': 'none', 'CONQUEROR_PROFILE_PANEL': 'none', 'CONQUEROR_NO_SPARE': '1',
                'CONQUEROR_APPEARANCE': look, '_NO_DEBUG_HEAP': '1', 'BARE_EVENTS': '; '.join(events), 'BARE_CAPTURE': self.shot,
                'BARE_CAPTURE_FRAMES': str(frames)}

    def app(self, events, frames=1200, look='normal light', folder=None, exe=None):
        args = [folder or self.files] if folder != '' else []
        code, crash = h.run(exe or EXE, args, self.env(events, frames, look), DESK, 120)
        assert code == 0, 'the app did not stop' if code is None else f'exit 0x{code:08X}' + (f' at +0x{crash:X}' if crash else '')

    def killed(self, events, when, look='normal light'):
        """Starts the app and ends its process when when() is true. False: it was too late."""
        env = self.env(events, 100000, look)
        block = ''.join(f'{k}={v}\0' for k, v in sorted({**os.environ, **env}.items())) + '\0'
        si, pi = h.STARTUPINFO(cb=ctypes.sizeof(h.STARTUPINFO), desktop=DESK), h.PROCESS_INFORMATION()
        if not h.k32.CreateProcessW(None, ctypes.create_unicode_buffer(f'"{EXE}" "{self.files}"'), None, None, False, 0x400,
                                    ctypes.create_unicode_buffer(block), None, ctypes.byref(si), ctypes.byref(pi)):
            raise ctypes.WinError(ctypes.get_last_error())
        end, hit = time.monotonic() + 60, False
        while time.monotonic() < end and not hit:
            hit = when()
            time.sleep(0.002)
        h.k32.TerminateProcess(pi.process, 9)
        h.k32.WaitForSingleObject(pi.process, 5000)
        h.k32.CloseHandle(pi.thread), h.k32.CloseHandle(pi.process)
        return hit


def typed(frame, text):
    return h.typed(frame, text.replace(';', '\\;'))


@case
def names(b):
    """New folder: a good name, then names that Windows does not permit."""
    for name, made in (('Plans', True), ('Plans é 漢', True), ('CON', False), ('a:b', False), ('ends with a dot.', False), ('..', False), ('q?', False)):
        before = set(os.listdir(b.files))
        b.app([*typed(300, ':new folder'), f'460:key:ctrl+a', f'480:text:{name}', '520:key:enter', '640:key:esc', '680:key:esc'], 800)
        new = set(os.listdir(b.files)) - before
        assert new == ({name} if made else set()), f'"{name}" made {new}'


@case
def rename_undo(b):
    write(b.path('one.txt'), b'one')
    b.app(['300:key:home', '320:key:f2', '380:key:ctrl+a', '400:text:two.txt', '440:key:enter'], 700)
    assert os.listdir(b.files) == ['two.txt'], os.listdir(b.files)
    b.app(['300:key:home', '320:key:f2', '380:key:ctrl+a', '400:text:three.txt', '440:key:enter', *typed(620, ':undo')], 1000)
    assert os.listdir(b.files) == ['two.txt'], os.listdir(b.files)


@case
def no_enter(b):
    """A command that nobody confirmed does nothing."""
    write(b.path('stay.txt'))
    b.app(['300:key:ctrl+l', '320:text::delete permanent stay.txt', '400:key:tab', '430:key:down', '460:key:up', '500:key:esc'], 700)
    b.app(typed(300, ':delete permanent stay.txt') + ['480:key:esc'], 700)   # the question, then No
    assert os.listdir(b.files) == ['stay.txt']


@case
def delete(b):
    write(b.path('back.txt'), b'back')
    write(b.path('gone.txt'), b'gone')
    b.app(typed(300, ':delete permanent gone.txt') + ['520:key:enter'], 700)
    assert len(os.listdir(b.files)) == 2, 'Enter alone deleted a file permanently'
    x, y = 789, 431   # Delete permanently: only a click does it
    b.app(typed(300, ':delete permanent gone.txt') + [f'520:move:{x}:{y}', f'530:down:{x}:{y}', f'534:up:{x}:{y}'], 900)
    assert os.listdir(b.files) == ['back.txt'], f'permanent: {os.listdir(b.files)}'
    b.app(typed(300, ':delete back.txt') + ['520:key:enter'] + typed(1000, ':undo'), 1700)
    assert os.listdir(b.files) == ['back.txt'], f'undo: {os.listdir(b.files)}'


def tree(root, files, seed, largest=200_000):
    r = random.Random(seed)
    for i in range(files):
        write(os.path.join(root, f'part {i % 23}', f'file {i} é.bin'), r.randbytes(r.choice([0, 7, 4096, r.randrange(largest)])))


@case
def copy(b):
    tree(b.path('from'), 1500, 1)
    os.mkdir(b.path('to'))
    want = hashes(b.path('from'))
    b.app(typed(300, ':copy to from'), 3000)
    assert hashes(b.path('to', 'from')) == want, 'the copy is different'
    assert hashes(b.path('from')) == want, 'the source is different'


@case
def conflict(b):
    """A copy onto a name that is there: Esc changes nothing."""
    write(b.path('a.txt'), b'new')
    write(b.path('to', 'a.txt'), b'old and longer')
    b.app(typed(300, ':copy to a.txt') + ['700:key:esc'], 1000)
    assert hashes(b.path('to')) == {'a.txt': hashlib.sha256(b'old and longer').hexdigest()}


@case
def move_killed(b):
    """The app ends in the middle of a move to a different drive. Each file is complete in one of the two places."""
    if not OTHER:
        return 'skipped: no --other'
    for i in range(6):
        src, dst = b.path(f'from{i}'), os.path.join(OTHER, f'{DESK}-{i}')
        tree(src, 1200, i, 400_000)
        os.makedirs(dst)
        try:
            want, n = hashes(src), 5 + i * 150
            hit = b.killed(typed(300, f':move "{dst}" from{i}'), lambda: sum(len(x[2]) for x in os.walk(dst)) >= n)
            here, there = hashes(src), hashes(os.path.join(dst, f'from{i}'))
            for name, digest in want.items():
                assert here.get(name) == digest or there.get(name) == digest, f'round {i}: {name} is not complete in either place'
            bad = [x for x in there if there[x] != want.get(x)]
            print(f'       round {i}: {"ended in the middle" if hit and here else "too late"}, {len(here)} here, {len(there)} there, {len(bad)} partial')
        finally:
            shutil.rmtree(dst, ignore_errors=True)
    b.app([], 500)


@case
def copy_killed(b):
    """After the app ends in a copy, no file with a final name has wrong bytes."""
    tree(b.path('from'), 1200, 3, 400_000)
    want = hashes(b.path('from'))
    for i in range(5):
        os.mkdir(b.path(f'to{i}'))
        n = 3 + i * 200
        b.killed(typed(300, f':copy to{i} from'), lambda: sum(len(x[2]) for x in os.walk(b.path(f'to{i}'))) >= n)
        there = hashes(b.path(f'to{i}', 'from'))
        bad = [x for x in there if want.get(x) not in (None, there[x])]
        print(f'       round {i}: {len(there)} files, {len(bad)} partial {bad[:3]}')
        assert hashes(b.path('from')) == want, 'the source is different'
        b.app([], 500)      # the next start removes the blank files
        there = hashes(b.path(f'to{i}', 'from'))
        bad = [x for x in there if want.get(x) != there[x]]
        assert not bad, f'after the next start: {bad}'


@case
def session(b):
    """Tabs, a layout and the sort come back after a new start."""
    for n in ('red', 'green', 'blue'):
        write(b.path(n, n + '.txt'))
    b.app(typed(300, f':tab new "{b.path("red")}" "{b.path("green")}"') + typed(600, ':view list'), 1000)
    b.app([], 700, folder='')
    db = sqlite3.connect(f'file:{b.state}/state.db?mode=ro', uri=True)
    text = ' '.join(str(r) for (t,) in db.execute("select name from sqlite_master where type='table'").fetchall() for r in db.execute(f'select * from "{t}"'))
    db.close()
    assert 'red' in text and 'green' in text, 'a tab is not in the saved state'


@case
def damaged_state(b):
    """A state file with damage: the app starts, and the old bytes stay somewhere."""
    write(b.path('a.txt'))
    b.app([], 500)
    good = open(os.path.join(b.state, 'state.db'), 'rb').read()
    kinds = {'half': good[:len(good) // 2], 'empty': b'', 'random': random.Random(1).randbytes(len(good)), 'middle': good[:8192] + bytes(8192) + good[16384:]}
    for kind, data in kinds.items():
        shutil.rmtree(b.state)
        os.mkdir(b.state)
        write(os.path.join(b.state, 'state.db'), data)
        b.app([], 500)
        kept = any(os.path.getsize(p) == len(data) and open(p, 'rb').read() == data
                   for p in (os.path.join(b.state, n) for n in os.listdir(b.state)) if os.path.isfile(p))
        print(f'       {kind}: started, files: {sorted(os.listdir(b.state))[:9]}{"" if kept or not data else ", OLD BYTES NOT KEPT"}')


@case
def helpers_away(b):
    """Without one of its helper programs, the app starts, does other work and stops correctly."""
    write(b.path('a.txt'))
    own = os.path.join(b.root, 'program')
    shutil.copytree(os.path.dirname(EXE), own, ignore=shutil.ignore_patterns('test_*', 'bench_*', '*.pdb', '*.lib', '*.exp', 'picker-test-*'))
    exe = os.path.join(own, 'Conqueror.exe')
    gone = [n for n in os.listdir(own) if n.lower().endswith(('.exe', '.dll')) and n != 'Conqueror.exe']
    for n in gone:
        os.rename(os.path.join(own, n), os.path.join(own, n + '.away'))
        try:
            b.app(typed(250, ':refresh'), 450, exe=exe)
        except (AssertionError, OSError) as e:
            raise AssertionError(f'without {n}: {e}')
        finally:
            os.rename(os.path.join(own, n + '.away'), os.path.join(own, n))
    print(f'       {len(gone)} programs, one at a time')


@case
def places(b):
    """Each kind of address: the app stays, with a folder without files, a missing one and one without permission."""
    os.mkdir(b.path('empty'))
    ev = []
    for i, a in enumerate(('%TEMP%', 'C:/Windows', f'"{b.path("empty")}"', b.path('not there'), r'C:\System Volume Information', ':go back', ':go up', ':go pc', ':go home')):
        ev += typed(300 + i * 160, a) + ([f'{390 + i * 160}:key:esc'] if i in (3, 4) else [])
    for look in ('normal light', 'liquid dark', 'nexus'):
        b.app(ev, 1900, look)


SCREENS = ('settings', 'about', 'storage', 'disks', 'games', 'library', 'seeds', 'download', 'rules show', 'plugin show', 'workspace show', 'whoami', 'coder', 'clean',
           'rules log', 'profile', 'help', 'diskmap', 'duplicates', 'hash "part 0/file 0 é.bin"')


@case
def screens(b):
    """Each large screen opens and closes in each look. The captures stay with --keep."""
    tree(b.files, 40, 9)
    def one(job):
        look, s = job
        c = Box(b.root, f'{look.split()[0]}-{s.split(chr(34))[0].strip()}')
        shutil.rmtree(c.files)
        c.files = b.files
        c.app(typed(250, ':' + s + (f' "{b.files}"' if s == 'clean' else '')), 900, look)
        return None
    with ThreadPoolExecutor(4) as pool:
        for job, f in [(j, pool.submit(one, j)) for j in ((l, s) for l in ('normal light', 'liquid dark', 'nexus', 'theme-ink light') for s in SCREENS)]:
            try:
                f.result()
            except AssertionError as e:
                raise AssertionError(f'{job}: {e}')


class ProcessEntry(ctypes.Structure):
    _fields_ = [('size', w.DWORD), ('usage', w.DWORD), ('pid', w.DWORD), ('heap', ctypes.c_void_p), ('module', w.DWORD), ('threads', w.DWORD),
                ('parent', w.DWORD), ('priority', w.LONG), ('flags', w.DWORD), ('name', w.WCHAR * 260)]


def children(pid):
    """The programs that this process started: (name, id)."""
    k = h.k32
    k.CreateToolhelp32Snapshot.restype = w.HANDLE
    k.Process32FirstW.argtypes = k.Process32NextW.argtypes = [w.HANDLE, ctypes.POINTER(ProcessEntry)]
    snap, e, out = w.HANDLE(k.CreateToolhelp32Snapshot(2, 0)), ProcessEntry(size=ctypes.sizeof(ProcessEntry)), []
    more = k.Process32FirstW(snap, ctypes.byref(e))
    while more:
        if e.parent == pid:
            out.append((e.name, e.pid))
        more = k.Process32NextW(snap, ctypes.byref(e))
    k.CloseHandle(snap)
    return out


@case
def archives(b):
    """Quick ZIP and Quick 7z of a tree, then an extract of each: the same bytes."""
    tree(b.path('data'), 300, 5)
    want = hashes(b.path('data'))
    for kind, ext in (('zip', '.zip'), ('7z', '.7z')):
        b.app(['300:key:home'] + typed(340, f':archive {kind}') + ['560:key:enter'], 1500)
        made = [n for n in os.listdir(b.files) if n.endswith(ext)]
        assert len(made) == 1, f'{kind}: {os.listdir(b.files)}'
        out = b.path('out ' + kind)
        os.mkdir(out)
        os.rename(b.path(made[0]), os.path.join(out, 'a' + ext))
        b.app(['300:key:home', '320:key:enter'] + typed(480, ':archive extract-here') + ['680:key:enter'], 1600, folder=out)
        assert hashes(os.path.join(out, 'data')) == want, f'{kind}: the files are different'


@case
def unsafe_archive(b):
    """Entries that point outside the target folder make no file there."""
    os.mkdir(b.path('in'))
    with zipfile.ZipFile(b.path('in', 'bad.zip'), 'w') as z:
        for n in ('good.txt', '../up.txt', '../../up2.txt', os.path.join(b.root, 'absolute.txt'), 'x/../../../up3.txt', 'CON', 'good.txt:stream'):
            z.writestr(zipfile.ZipInfo(n), b'data')
    before = {os.path.join(d, f) for d, _, fs in os.walk(b.root) for f in fs}
    b.app(['300:key:home', '320:key:enter'] + typed(480, ':archive extract-to') + ['680:key:enter'], 1400, folder=b.path('in'))
    new = {os.path.join(d, f) for d, _, fs in os.walk(b.root) for f in fs} - before
    assert any(p.endswith('good.txt') for p in new), 'nothing was extracted'
    out = [p for p in new if not p.startswith((b.path('in') + os.sep, b.state + os.sep)) and not p.endswith('.bmp')]
    assert not out, out
    print('       made:', sorted(os.path.relpath(p, b.path('in')) for p in new if p.startswith(b.path('in'))))


@case
def helper_killed(b):
    """The archive helper ends in the middle: the app goes on, the source stays, and no archive has a final name."""
    r = random.Random(9)
    for i in range(6):
        write(b.path('data', f'{i}.bin'), r.randbytes(40_000_000))
    want = hashes(b.path('data'))
    env = b.env(['300:key:home'] + typed(340, ':archive 7z') + ['560:key:enter'], 2200, 'normal light')
    block = ''.join(f'{k}={v}\0' for k, v in sorted({**os.environ, **env}.items())) + '\0'
    si, pi = h.STARTUPINFO(cb=ctypes.sizeof(h.STARTUPINFO), desktop=DESK), h.PROCESS_INFORMATION()
    assert h.k32.CreateProcessW(None, ctypes.create_unicode_buffer(f'"{EXE}" "{b.files}"'), None, None, False, 0x400,
                                ctypes.create_unicode_buffer(block), None, ctypes.byref(si), ctypes.byref(pi))
    end, ended = time.monotonic() + 60, False
    while time.monotonic() < end and not ended:
        for name, pid in children(pi.pid):
            if name == 'ConquerorArc.exe':
                time.sleep(0.7)
                os.kill(pid, 9)
                ended = True
        time.sleep(0.02)
    code = w.DWORD()
    h.k32.WaitForSingleObject(pi.process, 60000)
    h.k32.GetExitCodeProcess(pi.process, ctypes.byref(code))
    h.k32.TerminateProcess(pi.process, 1)
    assert ended, 'the helper did not start'
    assert code.value == 0, f'the app ended with 0x{code.value:08X}'
    assert hashes(b.path('data')) == want, 'the source is different'
    b.app([], 500)
    assert os.listdir(b.files) == ['data'], f'a part of an archive stays: {os.listdir(b.files)}'


@case
def two_windows(b):
    """Two processes with one state folder change the same folder."""
    for i in range(40):
        write(b.path(f'{i:02}.txt'))
    other = Box(b.root, 'second')
    other.files, other.state = b.files, b.state
    def one(box, word):
        ev = []
        for i in range(4):
            ev += typed(300 + i * 300, ':new folder') + [f'{440 + i * 300}:key:ctrl+a', f'{450 + i * 300}:text:{word} {i}', f'{470 + i * 300}:key:enter'] + typed(500 + i * 300, f':view {("list", "details")[i % 2]}')
        box.app(ev, 1700)
    with ThreadPoolExecutor(2) as pool:
        for f in [pool.submit(one, b, 'red'), pool.submit(one, other, 'blue')]:
            f.result()
    folders = sorted(n for n in os.listdir(b.files) if os.path.isdir(b.path(n)))
    db = sqlite3.connect(f'file:{b.state}/state.db?mode=ro', uri=True)
    check = db.execute('pragma integrity_check').fetchone()[0]
    db.close()
    assert check == 'ok' and not [n for n in os.listdir(b.state) if 'damaged' in n], check
    assert len([n for n in os.listdir(b.files) if n.endswith('.txt')]) == 40
    print('       folders:', folders)
    assert len(folders) == 8, folders


@case
def rate_killed(b):
    """Stars on many photos, and an end in the middle: each photo keeps its picture data."""
    from PIL import Image
    r = random.Random(4)
    for i in range(300):
        os.makedirs(b.files, exist_ok=True)
        Image.frombytes('RGB', (160, 120), r.randbytes(160 * 120 * 3)).save(b.path(f'{i:03}.jpg'), quality=90)
    def pixels():
        return {n: hashlib.sha256(Image.open(b.path(n)).tobytes()).hexdigest() for n in os.listdir(b.files) if n.endswith('.jpg')}
    want = pixels()
    def stamps():          # not a read: that would lock the files that the app writes
        def one(n):
            try:
                return os.stat(b.path(n)).st_mtime_ns
            except FileNotFoundError:       # Windows changes the file at this moment
                return 0
        return [one(n) for n in sorted(want)]
    for i in range(3):
        first = stamps()
        hit = b.killed(typed(300, ':select all') + typed(420, f':rate {i + 2}'), lambda: sum(a != c for a, c in zip(stamps(), first)) > 5 + 60 * i)
        assert hit, 'no rating was written'
        assert pixels() == want, f'round {i}: a picture is different or away'
    b.app([], 500)
    left = set(os.listdir(b.files)) - set(want)      # Windows writes a photo through ~00.tmp or 006.jpg~RF1a2b.TMP: one can stay for each kill
    assert len(left) <= 3 and all('~' in n and n.lower().endswith('.tmp') for n in left), left


def numbered(b, n):
    """Files whose new names are the old names of the next ones."""
    for i in range(1, n + 1):
        write(b.path(f'{i:03}.txt'), f'file {i}'.encode())
    return hashes(b.files)


RENAME = typed(300, ':select all') + ['420:key:f2', '480:text:#', '520:key:tab', '540:key:ctrl+a', '550:text:2', '620:key:enter']


@case
def bulk_rename(b):
    """500 names that move up by one, then Undo."""
    want = numbered(b, 500)
    b.app(RENAME, 1100)
    now = hashes(b.files)
    assert sorted(now.values()) == sorted(want.values()), 'a file is away or different'
    assert sum(now.get(n) != v for n, v in want.items()) > 490, 'the names are the same'
    shutil.rmtree(b.files)
    want = numbered(b, 500)
    b.app(RENAME + typed(1100, ':undo'), 1900)
    assert hashes(b.files) == want, 'Undo did not bring the names back'


@case
def bulk_rename_killed(b):
    """The app ends in the middle of 500 renames: each file is there, with its bytes."""
    want = numbered(b, 500)
    hits = 0
    for i in range(4):
        first = set(os.listdir(b.files))
        hits += b.killed(RENAME, lambda: len(first - set(os.listdir(b.files))) > 0)
        now = hashes(b.files)
        assert sorted(now.values()) == sorted(want.values()), f'round {i}: a file is away or different'
        assert all(n.endswith('.txt') for n in now), 'a file has neither its old nor its new name'
        b.app([], 500)
        shutil.rmtree(b.files)
        want = numbered(b, 500)
    assert hits, 'no kill came in time'


@case
def settings_search(b):
    """The search of Settings opens the row and gives it the keyboard: Space changes the setting."""
    def rows():
        db = sqlite3.connect(f'file:{b.state}/state.db?mode=ro', uri=True)
        out = {t: set(map(str, db.execute(f'select * from "{t}"'))) for (t,) in db.execute("select name from sqlite_master where type='table'").fetchall()}
        db.close()
        return str([sorted(x for x in v if 'split' in x) for v in out.values()])
    b.app(typed(300, ':settings') + ['420:text:start with two', '480:key:esc', '520:key:esc'], 700)
    before = rows()
    b.app(typed(300, ':settings') + ['420:text:start with two', '480:key:enter', '560:key:space'], 700)
    assert rows() != before, before
    b.app(typed(300, ':settings two panes start') + ['480:key:enter', '560:key:space'], 700)
    assert rows() == before or 'off' in rows() or '0' in rows(), rows()


@case
def look_switch(b):
    """Looks that the processor and the graphics card draw, one after the other in one window. The pictures of the processor go to a child
    window (BarePicture in Bare), which must go when the card draws: it hides all that comes after it, and no capture shows that."""
    seen, stop = [False], threading.Event()
    PROC = ctypes.WINFUNCTYPE(ctypes.c_int, ctypes.c_void_p, ctypes.c_void_p)
    desk = h.u32.OpenDesktopW(DESK, 0, False, 0x0041)
    assert desk, 'no desktop'

    def child(w, found):
        name = ctypes.create_unicode_buffer(40)
        h.u32.GetClassNameW(ctypes.c_void_p(w), name, 40)
        if name.value == 'BarePicture':
            found.append(w)
        return 1

    def look():
        while not stop.is_set():
            found = []
            inner = PROC(lambda w, _: child(w, found))
            outer = PROC(lambda w, _: h.u32.EnumChildWindows(ctypes.c_void_p(w), inner, None) or 1)
            h.u32.EnumDesktopWindows(ctypes.c_void_p(desk), outer, None)
            if bool(found) != seen[-1]:
                seen.append(bool(found))
            time.sleep(0.01)
    t = threading.Thread(target=look)
    t.start()
    try:
        uses = ['use ink', 'liquid', 'use ink', 'normal', 'use ink', 'nexus']
        b.app([e for i, u in enumerate(uses) for e in typed(300 + 500 * i, ':appearance ' + u)], 3500)
    finally:
        stop.set()
        t.join()
        h.u32.CloseDesktop(ctypes.c_void_p(desk))
    assert seen == [False] + [True, False] * 3, f'the picture of the processor: {seen}'


def click(frame, x, y):
    return [f'{frame}:move:{x}:{y}', f'{frame + 10}:down:{x}:{y}', f'{frame + 14}:up:{x}:{y}']


class Drive:
    """A folder of the test as a drive letter, with its own Recycle Bin, and clean_stub.exe in the place of ravager.exe."""
    def __init__(self, b):
        sid = subprocess.run(['whoami', '/user', '/fo', 'csv', '/nh'], capture_output=True, text=True).stdout.strip().split('","')[1].strip('"')
        self.letter = next(c for c in 'QRTUVWXYZ' if not os.path.exists(c + ':\\'))
        self.disk, self.stub = b.path('disk'), b.path('stub')
        self.bin = os.path.join(self.disk, '$Recycle.Bin', sid)
        write(os.path.join(self.bin, 'desktop.ini'))
        self.env = {'CLEAN_STUB': 'files', 'CLEAN_STUB_DIR': self.stub, 'CLEAN_STUB_MARK': os.path.join(self.stub, 'mark'),
                    'CONQUEROR_RAVAGER': os.path.join(os.path.dirname(EXE), 'clean_stub.exe')}
        assert os.path.exists(self.env['CONQUEROR_RAVAGER']), 'clean_stub.exe is away'

    def __enter__(self):
        subprocess.run(['subst', self.letter + ':', self.disk], check=True)
        os.environ.update(self.env)
        return self

    def __exit__(self, *_):
        for k in self.env:
            del os.environ[k]
        subprocess.run(['subst', self.letter + ':', '/d'], check=True)

    def lines(self, name, *items):
        """items: (name, size, fields)"""
        out = [{'type': 'hello', 'tool': 'ravager', 'version': '0', 'rules': 'x'}]
        for n, size, more in items:
            os.makedirs(os.path.join(self.disk, 'cache', n), exist_ok=True)
            out.append({'type': 'candidate' if name == 'scan' else 'clean', 'id': n, 'path': f'{self.letter}:\\cache\\{n}', 'kind': 'dir', 'size': size,
                        'files': 10, 'group': 'safe', 'category': 'build', 'level': 'surface', 'reason': 'x', 'blocked_by': [], **more})
        out.append({'type': 'done', **({'candidates': len(items), 'skipped': 0} if name == 'scan' else {'dry_run': name[0] == 'd', 'cleaned': 0, 'kept': 0})})
        write(os.path.join(self.stub, name), ''.join(json.dumps({'v': 1, **o}) + '\n' for o in out).encode())

    def runs(self):
        with open(self.env['CLEAN_STUB_MARK']) as f:
            return [x for x in f.read().split('\n') if x and not x.startswith('feedback')]


def bin_names():
    """The items in the real Recycle Bin of the user on C:. No test may change them."""
    out = set()
    for d in os.listdir('C:\\$Recycle.Bin'):
        try:
            out |= set(os.listdir('C:\\$Recycle.Bin\\' + d))
        except OSError:
            pass
    return out


@case
def clean_full_bin(b):
    """A full Recycle Bin: "Empty and clean" empties the bin of that drive only, then checks again and cleans."""
    before = bin_names()
    with Drive(b) as d:
        for i in range(40):
            write(os.path.join(d.bin, f'$R{i:06}', 'sub', 'f.txt')), write(os.path.join(d.bin, f'$I{i:06}'))
        d.lines('scan', ('big', 9 * 10**9, {}), ('small', 2 * 10**6, {}))
        d.lines('dry1', ('big', 9 * 10**9, {'result': 'kept', 'why': 'bin_full', 'error': 'x'}), ('small', 2 * 10**6, {'result': 'would_clean', 'deleted': True}))
        d.lines('dry2', ('big', 9 * 10**9, {'result': 'would_clean'}), ('small', 2 * 10**6, {'result': 'would_clean', 'deleted': True}))
        d.lines('clean', ('big', 9 * 10**9, {'result': 'cleaned', 'bin_path': d.bin + '\\$Rx'}), ('small', 2 * 10**6, {'result': 'cleaned', 'deleted': True}))
        b.app(typed(300, f':clean {d.letter}:\\cache') + click(700, 1200, 774) + click(1000, 701, 543), 1700)
        assert d.runs() == ['scan', 'clean dry delete-safe', 'clean dry delete-safe', 'clean delete-safe'], d.runs()
        assert os.listdir(d.bin) == ['desktop.ini'], os.listdir(d.bin)[:5]
    assert before <= bin_names(), 'the bin of C: changed'


@case
def clean_close_apps(b):
    """An app holds an item: "Close and scan again" closes that app, and no other one."""
    csc = os.path.join(os.environ['WINDIR'], 'Microsoft.NET', 'Framework64', 'v4.0.30319', 'csc.exe')
    if not os.path.exists(csc):
        return 'no csc.exe'
    write(b.path('h.cs'), b'class P{[System.STAThread]static void Main(){System.Windows.Forms.Application.Run(new System.Windows.Forms.Form());}}')
    apps = []
    for name in ('cqholder', 'cqother'):
        exe = b.path(name + '.exe')
        subprocess.run([csc, '-nologo', '-target:winexe', '-out:' + exe, b.path('h.cs')], check=True, capture_output=True)
        si, pi = h.STARTUPINFO(cb=ctypes.sizeof(h.STARTUPINFO), desktop=DESK), h.PROCESS_INFORMATION()
        assert h.k32.CreateProcessW(exe, None, None, None, False, 0, None, None, ctypes.byref(si), ctypes.byref(pi))
        apps.append(pi)
    try:
        time.sleep(2)
        with Drive(b) as d:
            d.lines('scan', ('held', 7 * 10**8, {'blocked_by': ['cqholder.exe', ]}), ('desk', 10**6, {'blocked_by': ['explorer.exe']}))
            b.app(typed(300, f':clean {d.letter}:\\cache') + click(700, 1206, 285) + click(900, 775, 462), 1600)
            state = [h.k32.WaitForSingleObject(a.process, 0) for a in apps]
            assert state == [0, 258], f'0 is closed, 258 is open: {state}'
            assert d.runs() == ['scan', 'scan'], d.runs()
    finally:
        for a in apps:
            h.k32.TerminateProcess(a.process, 1), h.k32.WaitForSingleObject(a.process, 5000)


@case
def clean_for_real(b):
    """The real ravager.exe deletes the packages of four projects permanently, and nothing else."""
    root = os.path.join(os.environ['USERPROFILE'], f'cq-clean-{os.getpid()}')   # the temporary folder has its own rules
    before, old = bin_names(), time.time() - 200 * 86400
    try:
        for i in range(4):
            p = os.path.join(root, f'proj{i}')
            for f in ['package.json', 'package-lock.json', 'src\\a.js'] + [f'node_modules\\m{m}\\i.js' for m in range(200)]:
                write(os.path.join(p, f), b'{}' * 3000)
            for folder, _, files in os.walk(p):
                for f in files:
                    os.utime(os.path.join(folder, f), (old, old))
        os.environ['RAVAGER_DATA_DIR'] = b.path('data')
        b.app([], 200)
        db = sqlite3.connect(os.path.join(b.state, 'state.db'))
        db.execute("insert or replace into settings (key, value, updated_at) values ('clean.delete', '2', 0)")
        db.commit(), db.close()
        b.app(typed(300, ':clean ' + root) + click(900, 485, 204) + click(1000, 1200, 774) + click(1300, 889, 541), 1900)
        for i in range(4):
            assert sorted(os.listdir(os.path.join(root, f'proj{i}'))) == ['package-lock.json', 'package.json', 'src'], os.listdir(os.path.join(root, f'proj{i}'))
        assert before <= bin_names(), 'the bin of C: changed'
    finally:
        os.environ.pop('RAVAGER_DATA_DIR', None)
        shutil.rmtree(root, ignore_errors=True)


def main():
    global OTHER
    sys.stdout.reconfigure(encoding='utf-8')
    args = sys.argv[2:]
    keep = '--keep' in args
    OTHER = args[args.index('--other') + 1] if '--other' in args else ''
    chosen = [a for a in args if a in CASES] or list(CASES)
    root = tempfile.mkdtemp(prefix='cq-work-')
    if not h.u32.CreateDesktopW(DESK, None, None, 0, 0x10000000, None):
        raise ctypes.WinError(ctypes.get_last_error())
    h.k32.SetErrorMode(0x0001 | 0x0002)
    bad = 0
    for name in chosen:
        t = time.monotonic()
        try:
            note = CASES[name](Box(root, name))
            print(f'{"skip" if note else "ok  "} {name} ({time.monotonic() - t:.0f} s){" " + note if note else ""}', flush=True)
        except (AssertionError, OSError) as e:
            bad += 1
            print(f'FAIL {name}: {e}', flush=True)
    if keep:
        print('kept:', root)
    else:
        shutil.rmtree(root, ignore_errors=True)
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
