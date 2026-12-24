"""Regression test: a file drag that rests on a tab opens that tab.

    python tools/test_tab_drag.py <Conqueror.exe> [--keep]

Each case is one run with played input on a hidden desktop (see test_stale_list.py), so the real mouse is not used. The
script drags a file to a tab and lets it rest there. A case passes when the program ends with code 0 and the drag log
(CONQUEROR_DND_LOG) tells that the tab opened. A short rest must not open the tab.

This test does not go through the drag loop of Windows: a drag that leaves the window needs a real mouse.
"""
import os, shutil, sys, tempfile
from concurrent.futures import ThreadPoolExecutor

import test_stale_list as h

NORMAL, LIQUID = 'normal light', 'liquid dark'
# the middle of the first tab, the second tab and the third row of the list, at 1280 x 800
PLACES = {NORMAL: ((120, 22), (370, 22), (300, 303)), LIQUID: ((380, 28), (620, 28), (330, 327))}
OPENED = 'a rest opens the tab'


def click(frame, at):
    return [f'{frame}:move:{at[0]}:{at[1]}', f'{frame + 2}:down:{at[0]}:{at[1]}', f'{frame + 4}:up:{at[0]}:{at[1]}']


def drag(frame, a, b, rest):
    """Moves from a to b in 20 frames and rests there. Esc stops the drag before the button goes up: a release could drop
    the file on a folder of the tab, and Home and This PC show the real drives of the user."""
    steps = [f'{frame}:move:{a[0]}:{a[1]}', f'{frame + 6}:down:{a[0]}:{a[1]}']
    steps += [f'{frame + 10 + 2 * k}:move:{a[0] + (b[0] - a[0]) * k // 10}:{a[1] + (b[1] - a[1]) * k // 10}' for k in range(1, 11)]
    end = frame + 30 + rest
    return steps + [f'{end}:key:escape', f'{end + 6}:up:{b[0]}:{b[1]}']


CASES = {
    # name: (look, the command that fills the second tab, frames of rest at 60 a second, the tab opens)
    'folder, Normal': (NORMAL, None, 60, True),
    'folder, Liquid': (LIQUID, None, 60, True),
    'folder, a short rest': (NORMAL, None, 20, False),
    'Home, Normal': (NORMAL, ':go home', 60, True),
    'Home, Liquid': (LIQUID, ':go home', 60, True),
    'This PC': (NORMAL, ':go pc', 60, True),
}


def main():
    exe = os.path.abspath(sys.argv[1])
    root = tempfile.mkdtemp(prefix='cq-tabdrag-')
    desk = f'cq-tabdrag-{os.getpid()}'
    if not h.u32.CreateDesktopW(desk, None, None, 0, 0x10000000, None):
        raise OSError('no desktop')
    h.k32.SetErrorMode(0x0001 | 0x0002)   # no error dialog; the programs that this test starts inherit it

    def case(item):
        i, (title, (look, fill, rest, opens)) = item
        base = os.path.join(root, str(i))
        for d in ('one', 'two', 'state'):
            os.makedirs(os.path.join(base, d))
        for d in ('one', 'two'):
            for n in range(6):
                open(os.path.join(base, d, f'{d} {n}.txt'), 'w').close()
        first, second, row = PLACES[look]
        events = h.typed(60, ':tab new') + h.typed(200, fill or os.path.join(base, 'two')) + click(340, first)
        events += drag(400, row, second, rest)
        log = os.path.join(base, 'drag.log')
        env = {'CONQUEROR_STATE_DIR': os.path.join(base, 'state'), 'CONQUEROR_NET_SHEET': 'none', 'CONQUEROR_APPEARANCE': look,
               'CONQUEROR_PROFILE_PANEL': 'none', 'CONQUEROR_DND_LOG': log, 'BARE_FIXED_DT': '0.016667',
               'BARE_EVENTS': '; '.join(events), 'BARE_CAPTURE': os.path.join(base, 'end.bmp'), 'BARE_CAPTURE_FRAMES': '560'}
        code, crash = h.run(exe, [os.path.join(base, 'one')], env, desk, 50)
        text = open(log, encoding='utf-8', errors='replace').read() if os.path.exists(log) else ''
        if code != 0:
            return title, False, 'did not stop' if code is None else f'exit 0x{code:08X}' + (f' at +0x{crash:X}' if crash else '')
        if 'start 1 items' not in text:
            return title, False, 'the drag did not start'
        if 'escape' not in text or 'release at' in text:
            return title, False, 'the drag did not stop at Esc'
        return title, (OPENED in text) == opens, 'the tab opened' if OPENED in text else 'the tab did not open'

    with ThreadPoolExecutor(4) as pool:
        results = list(pool.map(case, enumerate(CASES.items())))
    for title, ok, why in results:
        print(f'{"ok  " if ok else "FAIL"} {title}: {why}')
    if '--keep' in sys.argv:
        print('kept:', root)
    else:
        shutil.rmtree(root, ignore_errors=True)
    return 0 if all(ok for _, ok, _ in results) else 1


if __name__ == '__main__':
    sys.exit(main())
