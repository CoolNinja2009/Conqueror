"""Tests of the terminal pane in the real app, with played input on a hidden desktop (see test_stale_list.py).

    python tools/test_terminal.py <Conqueror.exe> [--keep]

The shell of the pane is this script (--shell). It writes its size and each input that it gets to a log, so the test
knows what a program in the terminal sees:

- a drag of the top edge makes the pane higher and lower, in each look,
- the wheel goes to a program that asks for the mouse, as arrow keys to a program on the second screen that does not,
- the wheel moves the view through the scrollback while the program still writes.
"""
import os, re, shutil, sys, tempfile, threading, time
from concurrent.futures import ThreadPoolExecutor

LOOKS = {'Normal': 'normal dark', 'Liquid': 'liquid dark', 'Nexus': 'nexus'}


def shell(mode, log):
    """The program in the terminal."""
    import ctypes
    k = ctypes.windll.kernel32
    k.GetStdHandle.restype = ctypes.c_void_p
    k.SetConsoleMode(ctypes.c_void_p(k.GetStdHandle(-10)), 0x0200)       # VT input, no lines, no echo
    k.SetConsoleMode(ctypes.c_void_p(k.GetStdHandle(-11)), 0x0001 | 0x0004)
    out = open(log, 'a', buffering=1)

    def read():
        while True:
            b = os.read(0, 256)
            if not b:
                return
            out.write(f'in {b!r}\n')

    threading.Thread(target=read, daemon=True).start()
    if mode in ('mouse', 'alt'):
        sys.stdout.write('\x1b[?1049h' + ('\x1b[?1000h\x1b[?1006h' if mode == 'mouse' else '') + 'second screen')
    else:
        for i in range(200):
            sys.stdout.write(f'line {i}\r\n')
    sys.stdout.flush()
    n = 0
    while True:
        s = os.get_terminal_size()
        out.write(f'size {s.columns} {s.lines}\n')
        if mode == 'busy':
            sys.stdout.write(f'busy {n}\r\n')
            sys.stdout.flush()
        n += 1
        time.sleep(0.1)


def drag(frame, x, a, b):
    return [f'{frame}:move:{x}:{a}', f'{frame + 20}:down:{x}:{a}'] + \
           [f'{frame + 30 + 10 * k}:move:{x}:{a + (b - a) * k // 10}' for k in range(1, 11)] + [f'{frame + 160}:up:{x}:{b}']


def sizes(text):
    return [int(m) for m in re.findall(r'^size \d+ (\d+)$', text, re.M)]


def main():
    import test_stale_list as h
    exe = os.path.abspath(sys.argv[1])
    root = tempfile.mkdtemp(prefix='cq-term-')
    desk = f'cq-term-{os.getpid()}'
    if not h.u32.CreateDesktopW(desk, None, None, 0, 0x10000000, None):
        raise OSError('no desktop')
    h.k32.SetErrorMode(0x0001 | 0x0002)

    # the y of the top edge in a window of 1280 x 800 (the default height is 260)
    edge = {'Normal': 515, 'Liquid': 533, 'Nexus': 508}
    wheel = [f'{2000 + 20 * k}:wheel:-100' for k in range(3)]
    over = ['1900:move:700:680']
    up = lambda t: 'in' in t and (t.count('[<64;') == 3)
    cases = {f'{look}: a drag makes the pane higher': (look, 'idle', drag(1500, 700, edge[look], edge[look] - 150),
             lambda t: max(sizes(t)) >= sizes(t)[0] + 6) for look in LOOKS}
    cases.update({f'{look}: a drag of the title bar does the same': (look, 'idle', drag(1500, 560, edge[look] + 20, edge[look] - 130),
                  lambda t: max(sizes(t)) >= sizes(t)[0] + 6) for look in LOOKS})
    cases['the wheel goes to a program with the mouse'] = ('Normal', 'mouse', over + wheel, up)
    cases['the wheel sends arrows on the second screen'] = ('Normal', 'alt', over + wheel, lambda t: t.count('[A') + t.count('OA') == 9)
    cases['the view stays while a program writes'] = ('Normal', 'busy', over + wheel, lambda t: True)

    def case(item):
        i, (title, (look, mode, events, good)) = item
        base = os.path.join(root, str(i))
        os.makedirs(os.path.join(base, 'state'))
        os.makedirs(os.path.join(base, 'folder'))
        log = os.path.join(base, 'shell.log')
        env = {'CONQUEROR_STATE_DIR': os.path.join(base, 'state'), 'CONQUEROR_NET_SHEET': 'none', 'CONQUEROR_PROFILE_PANEL': 'none',
               'CONQUEROR_APPEARANCE': LOOKS[look], '_NO_DEBUG_HEAP': '1',
               'CONQUEROR_TERM_SHELL': f'"{sys.executable}" "{os.path.abspath(__file__)}" --shell {mode} "{log}"',
               'BARE_EVENTS': '; '.join(h.typed(60, ':term open') + events),
               'BARE_CAPTURE': os.path.join(base, 'end.bmp'), 'BARE_CAPTURE_FRAMES': '2600'}
        code, crash = h.run(exe, [os.path.join(base, 'folder')], env, desk, 90)
        text = open(log).read() if os.path.exists(log) else ''
        if code != 0:
            return title, False, 'did not stop' if code is None else f'exit 0x{code:08X} at +0x{crash or 0:X}'
        if not sizes(text):
            return title, False, 'the shell did not start'
        if mode == 'busy':   # the label "lines up" is at the top right of the text
            with open(os.path.join(base, 'end.bmp'), 'rb') as f:
                b = f.read()
            at = int.from_bytes(b[10:14], 'little')
            flip = int.from_bytes(b[22:26], 'little', signed=True) > 0
            y = 571
            px = at + ((799 - y if flip else y) * 1280 + 1196) * (int.from_bytes(b[28:30], 'little') // 8)
            return title, max(b[px:px + 3]) > 40, f'the pixel of the label is {tuple(b[px:px + 3])}'
        return title, good(text), f'rows {sizes(text)[0]} to {sizes(text)[-1]}, input {re.findall(r"^in (.*)$", text, re.M)[-6:]}'

    with ThreadPoolExecutor(5) as pool:
        results = list(pool.map(case, enumerate(cases.items())))
    for title, ok, why in results:
        print(f'{"ok  " if ok else "FAIL"} {title}: {why}')
    if '--keep' in sys.argv:
        print('kept:', root)
    else:
        shutil.rmtree(root, ignore_errors=True)
    return 0 if all(ok for _, ok, _ in results) else 1


if __name__ == '__main__':
    if sys.argv[1] == '--shell':
        shell(sys.argv[2], sys.argv[3])
    else:
        sys.exit(main())
