"""Regression test: a file drag that rests on a tab opens that tab, and one that rests on a part of the address bar, a row of
the sidebar or a tile of This PC goes there.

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


# The folders of the address cases. Five parts are in the address bar, so what comes before them does not change the places.
TRAIL = ['alpha folder', 'bravo folder', 'charlie folder', 'delta folder', 'echo folder']
NEXUS = 'nexus dark'
CRUMBS = {
    # name: (look, the place on the address bar, the third item of the list, frames of rest, the log tells this folder or None)
    'address, Normal': (NORMAL, (434, 64), (300, 303), 60, 'charlie folder'),
    'address, a long rest goes one time': (NORMAL, (434, 64), (300, 303), 160, 'charlie folder'),
    'address, a short rest': (NORMAL, (434, 64), (300, 303), 20, None),
    'address, the open folder': (NORMAL, (620, 64), (300, 303), 60, None),
    'address, the folders before': (NORMAL, (178, 64), (300, 303), 160, 'trail'),
    'address, Liquid': (LIQUID, (487, 111), (330, 327), 160, 'charlie folder'),
    'address, Nexus': (NEXUS, (542, 89), (330, 327), 160, 'charlie folder'),
}
WENT = 'a rest opens the folder '

# The rows of the sidebar and the tiles of This PC (the third pin, This PC, and the first tile). They open the real folders of
# the user, which the test only lists. The drag starts at the third item of the list, or at a different row.
LIST = {NORMAL: (300, 303), LIQUID: (330, 327), NEXUS: (330, 327)}
PIN, PC, CARD, TILE = (80, 354), (80, 518), (400, 326), (360, 400)
SIDES = {
    # name: (look, the start or None, [(a place, frames of rest)], how many places open)
    'sidebar, a pinned folder': (NORMAL, None, [(PIN, 90)], 1),
    'sidebar, a long rest goes one time': (NORMAL, None, [(PIN, 260)], 1),
    'sidebar, a short rest': (NORMAL, None, [(PIN, 35)], 0),
    'sidebar, a file at the edge of a pinned row': (NORMAL, None, [((80, 342), 90)], 1),
    'sidebar, a pin that the user moves': (NORMAL, (80, 289), [(PIN, 120)], 0),
    'sidebar, Liquid': (LIQUID, None, [((130, 304), 90)], 1),
    'sidebar, Home and then a tile, Liquid': (LIQUID, None, [((130, 80), 90), (TILE, 90)], 2),
    'sidebar, Home and then a drive, Liquid': (LIQUID, None, [((130, 80), 90), ((600, 690), 90)], 2),
    'sidebar, This PC and then a drive': (NORMAL, None, [(PC, 90), (CARD, 90)], 2),
}
PLACE = 'a rest opens the place '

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

    def crumb(item):
        i, (title, (look, at, row, rest, goes)) = item
        base = os.path.join(root, f'c{i}')
        folder = os.path.join(base, 'trail', *TRAIL)
        os.makedirs(folder)
        os.makedirs(os.path.join(base, 'state'))
        for n in range(6):
            open(os.path.join(folder, f'file {n}.txt'), 'w').close()
        log = os.path.join(base, 'drag.log')
        env = {'CONQUEROR_STATE_DIR': os.path.join(base, 'state'), 'CONQUEROR_NET_SHEET': 'none', 'CONQUEROR_APPEARANCE': look,
               'CONQUEROR_PROFILE_PANEL': 'none', 'CONQUEROR_DND_LOG': log, 'BARE_FIXED_DT': '0.016667',
               'BARE_EVENTS': '; '.join(drag(90, row, at, rest)), 'BARE_CAPTURE': os.path.join(base, 'end.bmp'),
               'BARE_CAPTURE_FRAMES': str(180 + rest)}
        code, crash = h.run(exe, [folder], env, desk, 50)
        text = open(log, encoding='utf-8', errors='replace').read() if os.path.exists(log) else ''
        if code != 0:
            return title, False, 'did not stop' if code is None else f'exit 0x{code:08X}' + (f' at +0x{crash:X}' if crash else '')
        if 'start 1 items' not in text:
            return title, False, 'the drag did not start'
        if 'escape' not in text or 'release at' in text:
            return title, False, 'the drag did not stop at Esc'
        went = [os.path.basename(x.split(WENT, 1)[1].strip()) for x in text.splitlines() if WENT in x]
        return title, went == ([goes] if goes else []), f'went to {went}'

    def side(item):
        i, (title, (look, start, stops, opens)) = item
        base = os.path.join(root, f's{i}')
        folder = os.path.join(base, 'one')
        os.makedirs(folder)
        os.makedirs(os.path.join(base, 'state'))
        for n in range(6):
            open(os.path.join(folder, f'file {n}.txt'), 'w').close()
        at, frame = start or LIST[look], 90
        events = [f'{frame}:move:{at[0]}:{at[1]}', f'{frame + 6}:down:{at[0]}:{at[1]}']
        frame += 10
        for to, rest in stops:
            events += [f'{frame + 2 * k}:move:{at[0] + (to[0] - at[0]) * k // 10}:{at[1] + (to[1] - at[1]) * k // 10}' for k in range(1, 11)]
            at, frame = to, frame + 20 + rest
        events += [f'{frame}:key:escape', f'{frame + 6}:up:{at[0]}:{at[1]}']
        log = os.path.join(base, 'drag.log')
        env = {'CONQUEROR_STATE_DIR': os.path.join(base, 'state'), 'CONQUEROR_NET_SHEET': 'none', 'CONQUEROR_APPEARANCE': look,
               'CONQUEROR_PROFILE_PANEL': 'none', 'CONQUEROR_DND_LOG': log, 'BARE_FIXED_DT': '0.016667',
               'BARE_EVENTS': '; '.join(events), 'BARE_CAPTURE': os.path.join(base, 'end.bmp'), 'BARE_CAPTURE_FRAMES': str(frame + 40)}
        code, crash = h.run(exe, [folder], env, desk, 50)
        text = open(log, encoding='utf-8', errors='replace').read() if os.path.exists(log) else ''
        if code != 0:
            return title, False, 'did not stop' if code is None else f'exit 0x{code:08X}' + (f' at +0x{crash:X}' if crash else '')
        if ('start path' if start else 'start 1 items') not in text:
            return title, False, 'the drag did not start'
        if 'escape' not in text or 'release at' in text:
            return title, False, 'the drag did not stop at Esc'
        went = text.count(PLACE)
        return title, went == opens, f'{went} places opened'

    with ThreadPoolExecutor(4) as pool:
        tabs = pool.map(case, enumerate(CASES.items()))
        results = list(tabs) + list(pool.map(crumb, enumerate(CRUMBS.items()))) + list(pool.map(side, enumerate(SIDES.items())))
    for title, ok, why in results:
        print(f'{"ok  " if ok else "FAIL"} {title}: {why}')
    if '--keep' in sys.argv:
        print('kept:', root)
    else:
        shutil.rmtree(root, ignore_errors=True)
    return 0 if all(ok for _, ok, _ in results) else 1


if __name__ == '__main__':
    sys.exit(main())
