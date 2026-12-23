"""Regression test: the app must not read the old list or the old tab after the user leaves a folder or closes a tab.

    python tools/test_stale_list.py <Conqueror.exe> [--keep]

The view of a tab (its groups, filter or order) holds positions in the list of the folder. Home has no list.
Before the correction, the view stayed after the tab went to Home, and a right-click on a sidebar folder read an
item that was not there (access violation in first_selected, src/ui_context.c).

A command in the address bar of Liquid runs while the frame draws the tab. Before the correction, ":tab close" released
the tab at once, and the rest of the frame read it. The debug heap of Windows writes over released memory, so the fault
shows in about half of the runs. Thus this case runs many times.

The program runs on its own hidden desktop with its own state folder, so no window and no error dialog shows.
Each case is one run with played input. A case passes when the program ends with code 0 and the menu is open in its
capture. The program runs under a small debug loop, which gives the address of a crash.
"""
import ctypes, os, shutil, sys, tempfile, time
from concurrent.futures import ThreadPoolExecutor
from ctypes import wintypes as w

k32 = ctypes.WinDLL('kernel32', use_last_error=True)
u32 = ctypes.WinDLL('user32', use_last_error=True)


class STARTUPINFO(ctypes.Structure):
    _fields_ = [('cb', w.DWORD), ('r', w.LPWSTR), ('desktop', w.LPWSTR), ('title', w.LPWSTR)] + \
               [(n, w.DWORD) for n in ('x', 'y', 'cx', 'cy', 'ccx', 'ccy', 'fill', 'flags')] + \
               [('show', w.WORD), ('cb2', w.WORD), ('r2', ctypes.c_void_p), ('i', w.HANDLE), ('o', w.HANDLE), ('e', w.HANDLE)]


class PROCESS_INFORMATION(ctypes.Structure):
    _fields_ = [('process', w.HANDLE), ('thread', w.HANDLE), ('pid', w.DWORD), ('tid', w.DWORD)]


u32.CreateDesktopW.restype = w.HANDLE
u32.CreateDesktopW.argtypes = [w.LPCWSTR, w.LPCWSTR, ctypes.c_void_p, w.DWORD, w.DWORD, ctypes.c_void_p]
k32.CreateProcessW.argtypes = [w.LPCWSTR, w.LPWSTR, ctypes.c_void_p, ctypes.c_void_p, w.BOOL, w.DWORD, w.LPCWSTR,
                               w.LPCWSTR, ctypes.c_void_p, ctypes.c_void_p]
k32.WaitForSingleObject.argtypes = [w.HANDLE, w.DWORD]
k32.GetExitCodeProcess.argtypes = [w.HANDLE, ctypes.POINTER(w.DWORD)]
k32.TerminateProcess.argtypes = [w.HANDLE, w.UINT]
k32.CloseHandle.argtypes = [w.HANDLE]


class DEBUG_EVENT(ctypes.Structure):   # x64: the union starts at byte 16
    _fields_ = [('code', w.DWORD), ('pid', w.DWORD), ('tid', w.DWORD), ('pad', w.DWORD), ('u', ctypes.c_uint64 * 20)]


k32.WaitForDebugEvent.argtypes = [ctypes.POINTER(DEBUG_EVENT), w.DWORD]
k32.ContinueDebugEvent.argtypes = [w.DWORD, w.DWORD, w.DWORD]


def run(exe, args, env, desktop, seconds):
    """Starts one program on the desktop. Returns its exit code (None: it did not stop in time) and the crash address."""
    block = ''.join(f'{k}={v}\0' for k, v in sorted({**os.environ, **env}.items())) + '\0'
    si = STARTUPINFO(cb=ctypes.sizeof(STARTUPINFO), desktop=desktop)
    pi = PROCESS_INFORMATION()
    line = ctypes.create_unicode_buffer(' '.join(f'"{a}"' for a in [exe, *args]))
    # 0x400: the environment is Unicode. 2: debug this process only, not its helpers.
    if not k32.CreateProcessW(None, line, None, None, False, 0x402, ctypes.create_unicode_buffer(block), None,
                              ctypes.byref(si), ctypes.byref(pi)):
        raise ctypes.WinError(ctypes.get_last_error())
    end, base, crash, code, ev = time.monotonic() + seconds, 0, None, None, DEBUG_EVENT()
    while code is None and time.monotonic() < end:
        if not k32.WaitForDebugEvent(ctypes.byref(ev), 500):
            continue
        answer = 0x00010002                       # DBG_CONTINUE
        if ev.code == 1:                          # an exception: code and flags, record, address; then the first-chance flag
            kind, first = ev.u[0] & 0xFFFFFFFF, ev.u[19] & 0xFFFFFFFF
            if kind != 0x80000003:                # not the breakpoint at the start
                answer = 0x80010001               # DBG_EXCEPTION_NOT_HANDLED
                if not first:
                    crash = ev.u[2] - base
        elif ev.code == 3:                        # the process: file, process, thread, base
            base = ev.u[3]
            k32.CloseHandle(ev.u[0])
        elif ev.code == 6 and ev.u[0]:            # a DLL: its file
            k32.CloseHandle(ev.u[0])
        elif ev.code == 5:                        # the end
            code = ev.u[0] & 0xFFFFFFFF
        k32.ContinueDebugEvent(ev.pid, ev.tid, answer)
    if code is None:
        k32.TerminateProcess(pi.process, 1)       # this handle is the program that this test started
    k32.CloseHandle(pi.thread)
    k32.CloseHandle(pi.process)
    return code, crash


def differs(a, b):
    """The share of the pixels that are different in two captures of the same size."""
    with open(a, 'rb') as f, open(b, 'rb') as g:
        x, y = f.read(), g.read()
    if len(x) != len(y):
        return 1.0
    n = range(int.from_bytes(x[10:14], 'little'), len(x) - 4, 4 * 7)
    return sum(x[i:i + 3] != y[i:i + 3] for i in n) / len(n)


def typed(frame, text):
    return [f'{frame}:key:ctrl+l', f'{frame + 20}:text:{text}', f'{frame + 60}:key:enter']


SIDE = (90, 320)   # Desktop, the first pinned folder of the sidebar, in the Normal look
CASES = {
    # name: (the steps in the folder, right-click on Home). They run in the Normal look
    'Home without a menu': ([], False),
    'no groups, menu': ([], True),
    'groups by type, no menu': (typed(400, ':group type'), False),
    'groups by type, menu': (typed(400, ':group type'), True),
}


CLOSES = 12   # runs of ":tab close" in Liquid


def main():
    exe = os.path.abspath(sys.argv[1])
    root = tempfile.mkdtemp(prefix='cq-stale-')
    folder = os.path.join(root, 'folder')
    os.mkdir(folder)
    for i in range(12):
        open(os.path.join(folder, f'item {i:02}.{("txt", "log", "csv")[i % 3]}'), 'w').close()
    name = f'cq-stale-{os.getpid()}'
    desk = u32.CreateDesktopW(name, None, None, 0, 0x10000000, None)
    if not desk:
        raise ctypes.WinError(ctypes.get_last_error())
    k32.SetErrorMode(0x0001 | 0x0002)   # no error dialog; the programs that this test starts inherit it

    def case(item):
        i, (title, (steps, menu)) = item
        state = os.path.join(root, f'state{i}')
        os.mkdir(state)
        shot = os.path.join(root, f'case{i}.bmp')
        x, y = SIDE
        events = steps + typed(800, ':go home') + [f'1300:move:{x}:{y}']
        if menu:
            events += [f'1310:rdown:{x}:{y}', f'1312:rup:{x}:{y}']
        env = {'CONQUEROR_STATE_DIR': state, 'CONQUEROR_NET_SHEET': 'none', '_NO_DEBUG_HEAP': '1', 'CONQUEROR_APPEARANCE': 'normal light',
               'BARE_EVENTS': '; '.join(events), 'BARE_CAPTURE': shot, 'BARE_CAPTURE_FRAMES': '1700'}
        code, crash = run(exe, [folder], env, name, 90)
        return title, menu, code, crash, shot

    def close(i):
        state = os.path.join(root, f'close{i}')
        os.mkdir(state)
        env = {'CONQUEROR_STATE_DIR': state, 'CONQUEROR_NET_SHEET': 'none', 'CONQUEROR_APPEARANCE': 'liquid dark',
               'BARE_EVENTS': '; '.join(typed(400, ':tab new') + typed(800, ':tab close')),
               'BARE_CAPTURE': os.path.join(state, 'a.bmp'), 'BARE_CAPTURE_FRAMES': '1100'}
        return run(exe, [folder], env, name, 90)[0]

    with ThreadPoolExecutor(4) as pool:
        results = list(pool.map(case, enumerate(CASES.items())))
        closes = list(pool.map(close, range(CLOSES)))
    bad, plain = 0, results[0][4]
    for title, menu, code, crash, shot in results:
        why = 'did not stop' if code is None else f'exit 0x{code:08X}'
        if crash is not None:
            why += f', crash at +0x{crash:X}'
        ok = code == 0 and os.path.exists(shot)
        if ok and menu and os.path.exists(plain):   # the menu covers a part of Home
            part = differs(plain, shot)
            ok = part > 0.03
            why += f', menu {"open" if ok else "NOT open"} ({part:.1%} of the picture)'
        bad += not ok
        print(f'{"ok  " if ok else "FAIL"} {title}: {why}')
    good = closes.count(0)
    bad += good != CLOSES
    print(f'{"ok  " if good == CLOSES else "FAIL"} tab close in Liquid: {good} of {CLOSES} runs ended correctly')
    if '--keep' in sys.argv:
        print('kept:', root)
    else:
        shutil.rmtree(root, ignore_errors=True)
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
