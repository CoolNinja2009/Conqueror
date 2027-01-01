"""A file drag that goes to a different window while the pointer is still in the window of Conqueror.

    python tools/test_drag_switch.py <Conqueror.exe>

CAUTION: This test moves the real mouse and presses real keys for about 20 seconds. Ask the user first. The drag loop of Windows
reads only the real mouse, so a hidden desktop is not possible.

Two windows of Conqueror show two folders of a temporary folder. The script drags a file from the first window to the second one,
which covers a part of it. A case passes when the file is in the second folder, and is not in a folder of the first window.

- on top: the second window is above the first one.
- Windows key: the same, and the Start menu opens and closes during the drag.
- Alt+Tab: the second window has the same place as the first one, and comes to the front during the drag.

The button goes up only above the second window. Above a window of the user, Esc stops the drag first and the case fails.
"""
import ctypes, os, shutil, subprocess, sys, tempfile, time
from ctypes import wintypes as w

u32 = ctypes.WinDLL('user32', use_last_error=True)
ctypes.windll.kernel32.SetErrorMode(3)
u32.WindowFromPoint.argtypes, u32.WindowFromPoint.restype = [w.POINT], w.HWND
u32.GetAncestor.argtypes, u32.GetAncestor.restype = [w.HWND, w.UINT], w.HWND
u32.GetForegroundWindow.restype = w.HWND
u32.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))
WIN, ALT, TAB, ESC = 0x5B, 0x12, 0x09, 0x1B
AREA = (200, 120, 1300, 800)   # x, y, width, height of the first window


class MOUSE(ctypes.Structure):
    _fields_ = [('dx', w.LONG), ('dy', w.LONG), ('data', w.DWORD), ('flags', w.DWORD), ('time', w.DWORD), ('extra', ctypes.c_void_p)]


class KEY(ctypes.Structure):
    _fields_ = [('vk', w.WORD), ('scan', w.WORD), ('flags', w.DWORD), ('time', w.DWORD), ('extra', ctypes.c_void_p)]


class BOTH(ctypes.Union):
    _fields_ = [('mouse', MOUSE), ('key', KEY)]


class INPUT(ctypes.Structure):
    _fields_ = [('type', w.DWORD), ('u', BOTH)]


def send(i):
    if u32.SendInput(1, ctypes.byref(i), ctypes.sizeof(INPUT)) != 1:
        raise OSError('SendInput was refused')


def button(down):
    send(INPUT(0, BOTH(mouse=MOUSE(0, 0, 0, 2 if down else 4, 0, None))))


def key(vk, down):
    send(INPUT(1, BOTH(key=KEY(vk, 0, 0 if down else 2, 0, None))))


def glide(a, b, steps=20):
    """Moves with real move events: SetCursorPos makes none for the drag loop."""
    sw, sh = u32.GetSystemMetrics(0) - 1, u32.GetSystemMetrics(1) - 1
    for k in range(1, steps + 1):
        x, y = a[0] + (b[0] - a[0]) * k / steps, a[1] + (b[1] - a[1]) * k / steps
        send(INPUT(0, BOTH(mouse=MOUSE(int(x * 65535 / sw), int(y * 65535 / sh), 0, 0x8001, 0, None))))
        time.sleep(0.015)


def window_of(pid, until=15):
    found = []

    @ctypes.WINFUNCTYPE(w.BOOL, w.HWND, w.LPARAM)
    def one(h, _):
        p = w.DWORD()
        u32.GetWindowThreadProcessId(h, ctypes.byref(p))
        if p.value == pid and u32.IsWindowVisible(h) and not u32.GetWindow(h, 4):
            found.append(h)
        return True
    end = time.monotonic() + until
    while not found and time.monotonic() < end:
        u32.EnumWindows(one, 0)
        time.sleep(0.05)
    if not found:
        raise OSError('no window')
    return found[0]


def front(h):
    """Brings a window of this test to the front. A press of Alt lets this process do it."""
    for _ in range(5):
        if u32.GetForegroundWindow() == h:
            return
        key(ALT, True); key(ALT, False)
        u32.SetForegroundWindow(w.HWND(h))
        time.sleep(0.3)
    raise OSError('the window did not come to the front')


def at_pointer():
    p = w.POINT()
    u32.GetCursorPos(ctypes.byref(p))
    return u32.GetAncestor(w.HWND(u32.WindowFromPoint(p)), 2)


def read(path):
    return open(path, encoding='utf-8', errors='replace').read() if os.path.exists(path) else ''


def case(exe, root, name):
    base = os.path.join(root, name.replace(' ', '-').replace('+', '-'))
    one, two = os.path.join(base, 'one'), os.path.join(base, 'two')
    for d in (one, two, os.path.join(base, 's1'), os.path.join(base, 's2')):
        os.makedirs(d)
    for n in range(12):
        open(os.path.join(one, f'file {n:02}.txt'), 'w').close()
    log = os.path.join(base, 'drag.log')
    apps = []

    def start(folder, state, area, extra):
        env = {**os.environ, 'CONQUEROR_STATE_DIR': os.path.join(base, state), 'CONQUEROR_NET_SHEET': 'none',
               'CONQUEROR_PROFILE_PANEL': 'none', 'CONQUEROR_APPEARANCE': 'normal light', **extra}
        env.pop('BARE_EVENTS', None)
        p = subprocess.Popen([exe, folder], env=env)
        apps.append(p)
        h = window_of(p.pid)
        u32.SetWindowPos(w.HWND(h), None, *area, 0x0004)
        return h
    x, y, cx, cy = AREA
    held = []
    try:
        second = start(two, 's2', AREA if name == 'Alt+Tab' else (x + cx // 2, y, cx // 2, cy), {})
        time.sleep(0.8)
        first = start(one, 's1', AREA, {'CONQUEROR_DND_LOG': log})
        time.sleep(1.2)
        if name != 'Alt+Tab':      # above the first window, without the front
            u32.SetWindowPos(w.HWND(second), w.HWND(-1), 0, 0, 0, 0, 0x0013)
        front(second)      # so Alt+Tab goes from the first window to the second one
        front(first)
        k = u32.GetDpiForWindow(w.HWND(first)) / 96
        a = (x + int(300 * k), y + int(303 * k))
        b = (x + cx - cx // 6, y + cy - cy // 5)
        mid = (a[0] + 40, a[1] + 12)
        glide((a[0] - 30, a[1]), a, 6)
        button(True); held.append('button')
        time.sleep(0.1)
        glide(a, mid, 8)
        time.sleep(0.2)
        if 'start 1 items' not in read(log):
            return False, 'the drag did not start: ' + repr(read(log)[-200:])
        if name == 'Windows key':
            key(WIN, True); held.append(WIN); time.sleep(0.08); key(WIN, False); held.remove(WIN)
            time.sleep(0.7)
            start_open = u32.GetForegroundWindow() != first
            key(WIN, True); held.append(WIN); time.sleep(0.08); key(WIN, False); held.remove(WIN)
            time.sleep(0.7)
            if not start_open:
                return False, 'the Start menu did not open'
        elif name == 'Alt+Tab':
            key(ALT, True); held.append(ALT); time.sleep(0.05)
            key(TAB, True); held.append(TAB); time.sleep(0.08); key(TAB, False); held.remove(TAB)
            time.sleep(0.15); key(ALT, False); held.remove(ALT)
            time.sleep(0.6)
        glide(mid, b)
        time.sleep(0.4)
        if at_pointer() != second:
            return False, 'a different window is at the pointer, so the script did not drop the file'
        button(False); held.remove('button')
        end = time.monotonic() + 3
        while not os.listdir(two) and time.monotonic() < end:
            time.sleep(0.05)
        time.sleep(0.2)
        ok = len(os.listdir(two)) == 1 and os.listdir(two)[0].startswith('file ')
        ok = ok and len(os.listdir(one)) in (11, 12) and all(n.startswith('file ') for n in os.listdir(one))
        return ok, ' | '.join(l for l in read(log).splitlines() if any(t in l for t in ('elsewhere', 'out at', 'release', 'done')))
    finally:
        if 'button' in held:      # not a drop: Esc comes before the release
            key(ESC, True); key(ESC, False)
            time.sleep(0.3)
        for v in held:
            button(False) if v == 'button' else key(v, False)
        for p in apps:
            p.kill()      # only the two programs of this case
            p.wait()


def main():
    exe = os.path.abspath(sys.argv[1])
    root = tempfile.mkdtemp(prefix='cq-dragswitch-')
    at, bad = w.POINT(), 0
    u32.GetCursorPos(ctypes.byref(at))
    try:
        for name in ('on top', 'Windows key', 'Alt+Tab'):
            ok, why = case(exe, root, name)
            bad += not ok
            print('PASS' if ok else 'FAIL', name, '-', why, flush=True)
    finally:
        u32.SetCursorPos(at.x, at.y)
        shutil.rmtree(root, ignore_errors=True)
    sys.exit(bad != 0)


main()
