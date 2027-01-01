"""The file dialog as another app opens it: through the pipe, with a window that belongs to a window of that app.

    python tools/test_dialog_owned.py <Conqueror.exe>

The scripts in tests/bare/ start "--picker" without an owner, so they can't see a fault that only an owned window has. This script is
the app: it has a window and speaks the protocol of docs/notes/dialog-protocol.md. All windows are on a hidden desktop.

- drag: the drag code finds the window (its log tells which one), and a folder goes into another folder.
- cancel, accept: the dialog closes while files are copied. The copy goes on to its end.

Played input has its own pointer. So no case here reads the real mouse: tests/test_main_window.c tests the search for the window.
"""
import ctypes, json, os, shutil, struct, sys, tempfile, threading, time
from ctypes import wintypes as w

import test_stale_list as h

u32, k32 = h.u32, h.k32
u32.CreateWindowExW.restype = w.HWND
u32.CreateWindowExW.argtypes = [w.DWORD, w.LPCWSTR, w.LPCWSTR, w.DWORD] + [ctypes.c_int] * 4 + [w.HWND, w.HANDLE, w.HANDLE, ctypes.c_void_p]
u32.SetThreadDesktop.argtypes = [w.HANDLE]
DESK = f'ConquerorOwned{os.getpid()}'
FILES = 3000


def owner_window(desk, out, ready, stop):
    """The window of the app, in its own thread with a message loop."""
    u32.SetThreadDesktop(desk)
    out.append(u32.CreateWindowExW(0, 'STATIC', 'The app', 0x10CF0000, 0, 0, 1200, 800, None, None, None, None))
    ready.set()
    m = w.MSG()
    while not stop.is_set():
        while u32.PeekMessageW(ctypes.byref(m), None, 0, 0, 1):
            u32.DispatchMessageW(ctypes.byref(m))
        time.sleep(0.01)
    u32.DestroyWindow(w.HWND(out[0]))


def typed(frame, text):
    return [f'{frame}:key:ctrl+l', f'{frame + 6}:text:{text}', f'{frame + 14}:key:enter']


def dialog(exe, root, name, owner, events):
    """One dialog. Returns the types of its events, its log and the paths of the answer."""
    files, state, log = (os.path.join(root, name, n) for n in ('files', 'state', 'drag.log'))
    os.makedirs(state)
    pipe = rf'\\.\pipe\ConquerorDialog-test-{os.getpid()}-{name}'
    env = {'CONQUEROR_STATE_DIR': state, 'CONQUEROR_DND_LOG': log, 'CONQUEROR_NET_SHEET': 'none', 'CONQUEROR_PROFILE_PANEL': 'none',
           'CONQUEROR_APPEARANCE': 'normal light', 'BARE_EVENTS': '; '.join(events)}
    end = []
    run = threading.Thread(target=lambda: end.append(h.run(exe, ['--picker', '--pipe', pipe], env, DESK, 90)))
    run.start()
    until, link, seen, paths = time.monotonic() + 15, None, [], []
    while not link:
        try:
            link = open(pipe, 'r+b', buffering=0)
        except OSError:
            assert time.monotonic() < until, 'no pipe'
            time.sleep(0.02)

    def say(**m):
        data = json.dumps(m).encode()
        link.write(struct.pack('<I', len(data)) + data)

    def take(n):
        data = b''
        while len(data) < n:
            more = link.read(n - len(data))
            if not more:
                raise EOFError
            data += more
        return data

    say(type='open', v=1, mode='open', options=0x1800, title='Open', name='', index=1, types=[], folder=files, owner=owner,
        app=r'C:\test\app.exe', client='', places=[], controls=[], name_rev=0, type_rev=0, folder_rev=0)
    try:
        while True:
            m = json.loads(take(struct.unpack('<I', take(4))[0]))
            seen.append(m['type'])
            if m['type'] == 'accept':
                paths = m['paths']
            if m['type'] not in ('ready', 'cancel', 'text'):
                say(type='answer', id=m['id'], r=1)
            if m['type'] in ('cancel', 'accept'):
                break
    except (EOFError, OSError):
        pass
    link.close()
    run.join()
    assert end[0][0] is not None, 'the dialog did not end'
    assert end[0][1] is None, f'a crash at +0x{end[0][1]:X}'
    return seen, open(log).read() if os.path.exists(log) else '', paths


def main():
    exe = os.path.abspath(sys.argv[1])
    desk = u32.CreateDesktopW(DESK, None, None, 0, 0x10000000, None)
    out, ready, stop = [], threading.Event(), threading.Event()
    thread = threading.Thread(target=owner_window, args=(desk, out, ready, stop))
    thread.start()
    ready.wait()
    root, bad = tempfile.mkdtemp(prefix='conqueror-owned-'), 0

    def drag(base):
        os.makedirs(os.path.join(base, 'Alpha')), os.makedirs(os.path.join(base, 'Empty'))
        a, b = PLACES
        move = [f'{126 + 2 * k}:move:{a[0]}:{a[1] + (b[1] - a[1]) * k // 10}' for k in range(1, 11)]
        seen, log, _ = dialog(exe, root, 'drag', out[0], [f'110:move:{a[0]}:{a[1]}', f'120:down:{a[0]}:{a[1]}', *move, f'160:up:{b[0]}:{b[1]}',
                                                       '300:key:esc', '360:key:esc'])
        assert 'class ' in log, 'the drag code did not find the window of the dialog'
        assert 'registered 1' in log, 'the window takes no drop'
        assert os.path.isdir(os.path.join(base, 'Alpha', 'Empty')), 'the folder did not move:\n' + log

    def closes(name, last, want):
        def case(base):
            os.makedirs(os.path.join(base, 'from')), os.makedirs(os.path.join(base, 'to'))
            for i in range(FILES):
                with open(os.path.join(base, 'from', f'{i}.bin'), 'wb') as f:
                    f.write(b'%d' % i * 3000)
            with open(os.path.join(base, 'pick.txt'), 'w') as f:
                f.write('x')
            seen, _, paths = dialog(exe, root, name, out[0], typed(110, ':copy to from') + last)
            assert want in seen, f'no {want}: {seen}'
            assert want != 'accept' or [os.path.basename(p) for p in paths] == ['pick.txt'], paths
            done = len(os.listdir(os.path.join(base, 'to', 'from'))) if os.path.isdir(os.path.join(base, 'to', 'from')) else 0
            assert done == FILES, f'the copy stopped: {done} of {FILES} files'
        return case

    cases = {'drag': drag,
             'cancel': closes('cancel', ['132:key:esc', '136:key:esc', '140:key:esc'], 'cancel'),
             'accept': closes('accept', ['130:key:alt+n', '134:text:pick.txt', '138:key:enter'], 'accept')}
    for name, case in cases.items():
        try:
            case(os.path.join(root, name, 'files'))
            print('passed ', name)
        except AssertionError as e:
            bad += 1
            print('FAILED ', name, '-', e)
    stop.set()
    thread.join()
    shutil.rmtree(root, ignore_errors=True)
    return 1 if bad else 0


PLACES = (300, 178), (300, 148)     # the names of the second and the first row, at 1000 x 660

if __name__ == '__main__':
    sys.exit(main())
