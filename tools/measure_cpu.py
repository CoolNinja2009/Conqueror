"""Processor time of Conqueror while a user browses folders and then rests, by thread.

    python tools/measure_cpu.py <Conqueror.exe> <folder> [<folder> ...] [--stay 3] [--rest 30] [--look "normal light"]
                                [--off sizes.auto] [--off storage.show] [--state <folder>]

The app opens each folder in turn with the address bar, stays there, and then rests in the last one. It runs on its own hidden desktop
with its own state folder (--state keeps one, for a second run with saved sizes). --off sets a setting to off before the start.
Each line is one thread: its first function in the app, and its processor time in each phase. 100% is one processor core.
The names need Conqueror.pdb next to the program: configure with -DCMAKE_EXE_LINKER_FLAGS_RELEASE="/DEBUG /OPT:REF /OPT:ICF".
Played input draws all frames until the last event, so the UI thread is only true in the rest phase.
"""
import argparse, collections, ctypes, os, shutil, sqlite3, tempfile, time
from ctypes import wintypes as w

import test_stale_list as h

k32, HZ = h.k32, 165
dbg = ctypes.WinDLL('dbghelp', use_last_error=True)
P, U64 = ctypes.c_void_p, ctypes.c_uint64


class THREADENTRY(ctypes.Structure):
    _fields_ = [('size', w.DWORD), ('usage', w.DWORD), ('tid', w.DWORD), ('pid', w.DWORD), ('a', w.LONG), ('b', w.LONG), ('c', w.DWORD)]


class ADDRESS(ctypes.Structure):
    _fields_ = [('offset', U64), ('segment', w.WORD), ('mode', w.DWORD)]


class FRAME(ctypes.Structure):
    _fields_ = [(n, ADDRESS) for n in ('pc', 'ret', 'frame', 'stack', 'bstore')] + [('rest', U64 * 40)]


class SYMBOL(ctypes.Structure):
    _fields_ = [('size', w.ULONG), ('type', w.ULONG), ('r', U64 * 2), ('index', w.ULONG), ('bytes', w.ULONG), ('base', U64), ('flags', w.ULONG),
                ('value', U64), ('address', U64), ('reg', w.ULONG), ('scope', w.ULONG), ('tag', w.ULONG), ('len', w.ULONG), ('max', w.ULONG),
                ('name', ctypes.c_char * 512)]


k32.OpenThread.restype = k32.CreateToolhelp32Snapshot.restype = P
k32.GetThreadTimes.argtypes = [P] + [ctypes.POINTER(U64)] * 4
k32.Thread32First.argtypes = k32.Thread32Next.argtypes = [P, ctypes.POINTER(THREADENTRY)]
k32.GetThreadContext.argtypes = [P, P]
k32.SuspendThread.argtypes = k32.ResumeThread.argtypes = [P]
k32.GetProcessTimes.argtypes = [P] + [ctypes.POINTER(U64)] * 4
dbg.SymInitializeW.argtypes = [P, w.LPCWSTR, w.BOOL]
dbg.SymFromAddr.argtypes = [P, U64, P, ctypes.POINTER(SYMBOL)]
dbg.SymRefreshModuleList.argtypes = [P]
dbg.StackWalk64.argtypes = [w.DWORD, P, P, ctypes.POINTER(FRAME), P, P, P, P, P]
k32.CreateJobObjectW.restype = P
k32.AssignProcessToJobObject.argtypes = [P, P]
k32.TerminateJobObject.argtypes = [P, w.UINT]
SKIP = {'trampoline', 'BaseThreadInitThunk', 'RtlUserThreadStart', 'thread_start<unsigned int (__cdecl*)(void *),1>'}


def stack(process, thread):
    """The function names of a thread, the innermost first."""
    raw = ctypes.create_string_buffer(1232 + 16)
    ctx = (ctypes.addressof(raw) + 15) & ~15                       # CONTEXT of x64 needs 16-byte alignment
    ctypes.c_uint32.from_address(ctx + 0x30).value = 0x10000B       # control, integer, floating point
    names = []
    if k32.SuspendThread(thread) == 0xFFFFFFFF:
        return names
    try:
        if not k32.GetThreadContext(thread, ctx):
            return names
        f = FRAME()
        f.pc.offset, f.stack.offset, f.frame.offset = (U64.from_address(ctx + o).value for o in (0xF8, 0x98, 0xA0))
        f.pc.mode = f.stack.mode = f.frame.mode = 3
        for _ in range(64):
            if not dbg.StackWalk64(0x8664, process, thread, ctypes.byref(f), ctx, None, dbg.SymFunctionTableAccess64, dbg.SymGetModuleBase64, None):
                break
            s = SYMBOL(size=88, max=500)
            if f.pc.offset and dbg.SymFromAddr(process, f.pc.offset, None, ctypes.byref(s)):
                names.append(s.name.decode(errors='replace'))
    finally:
        k32.ResumeThread(thread)
    return names


def threads(pid):
    snap, e, out = k32.CreateToolhelp32Snapshot(4, 0), THREADENTRY(size=ctypes.sizeof(THREADENTRY)), []
    more = k32.Thread32First(snap, ctypes.byref(e))
    while more:
        if e.pid == pid:
            out.append(e.tid)
        more = k32.Thread32Next(snap, ctypes.byref(e))
    k32.CloseHandle(snap)
    return out


class Meter:
    def __init__(self, process, pid, exe):
        self.exe = exe
        self.process, self.pid, self.open, self.names, self.last = process, pid, {}, {}, {}
        self.sum, self.symbols = collections.defaultdict(float), False

    def look(self, phase):
        for tid in threads(self.pid):
            if tid not in self.open:
                self.open[tid] = k32.OpenThread(0x5A, False, tid)   # suspend, context, query
        for tid, t in self.open.items():
            a = [U64() for _ in range(4)]
            if not t or not k32.GetThreadTimes(t, *map(ctypes.byref, a)):
                continue
            total = (a[2].value + a[3].value) / 1e7
            if tid not in self.names and total > 0.03 and not a[1].value:
                self.symbols = self.symbols or bool(dbg.SymInitializeW(self.process, os.path.dirname(self.exe), True))
                dbg.SymRefreshModuleList(self.process)
                s = [n for n in stack(self.process, t) if n not in SKIP]
                if s:
                    self.names[tid] = s[-1]
            self.sum[tid, phase] += total - self.last.get(tid, 0)
            self.last[tid] = total


def launch(exe, folder, env, desktop):
    """Starts the app in a job, so the end of the job also stops the helpers that the app starts."""
    block = ''.join(f'{k}={v}\0' for k, v in sorted({**os.environ, **env}.items())) + '\0'
    si, pi = h.STARTUPINFO(cb=ctypes.sizeof(h.STARTUPINFO), desktop=desktop), h.PROCESS_INFORMATION()
    end = '\\' if folder.endswith('\\') else ''         # "C:\\": one backslash would keep the quote
    line = ctypes.create_unicode_buffer(f'"{exe}" "{folder}{end}"' if folder else f'"{exe}"')
    if not k32.CreateProcessW(None, line, None, None, False, 0x404, ctypes.create_unicode_buffer(block), None, ctypes.byref(si), ctypes.byref(pi)):
        raise ctypes.WinError(ctypes.get_last_error())
    job = k32.CreateJobObjectW(None, None)
    k32.AssignProcessToJobObject(job, pi.process)
    k32.ResumeThread(pi.thread)
    return pi, job


def settings(state, exe, desktop, env, off):
    """A first start makes the database, then the settings go into it."""
    if not os.path.exists(os.path.join(state, 'state.db')):
        pi, job = launch(exe, '', {**env, 'BARE_CAPTURE': os.path.join(state, 'x.bmp'), 'BARE_CAPTURE_FRAMES': '60', 'CONQUEROR_STATE_DIR': state}, desktop)
        k32.WaitForSingleObject(pi.process, 60000)
        k32.TerminateJobObject(job, 0)
    db = sqlite3.connect(os.path.join(state, 'state.db'))
    for key in off:
        db.execute('INSERT OR REPLACE INTO settings VALUES (?, ?, 0)', (key, '0'))
    db.commit()
    db.close()


def main():
    p = argparse.ArgumentParser()
    p.add_argument('exe'), p.add_argument('folders', nargs='+')
    p.add_argument('--stay', type=float, default=3), p.add_argument('--rest', type=float, default=30)
    p.add_argument('--look', default='normal light'), p.add_argument('--off', action='append', default=[]), p.add_argument('--state')
    a = p.parse_args()
    exe, desktop = os.path.abspath(a.exe), f'cq-cpu-{os.getpid()}'
    desk = h.u32.CreateDesktopW(desktop, None, None, 0, 0x10000000, None)
    if not desk:
        raise ctypes.WinError(ctypes.get_last_error())
    k32.SetErrorMode(3)
    state = os.path.abspath(a.state) if a.state else tempfile.mkdtemp(prefix='cq-cpu-')
    os.makedirs(state, exist_ok=True)
    env = {'CONQUEROR_NET_SHEET': 'none', 'CONQUEROR_PROFILE_PANEL': 'none', 'CONQUEROR_NO_SPARE': '1', 'CONQUEROR_APPEARANCE': a.look,
           'CONQUEROR_WINDOW': '1280x800'}
    settings(state, exe, desktop, env, a.off)
    events, frame = [], int(HZ * a.stay)
    for folder in a.folders[1:]:
        events += h.typed(frame, folder)
        frame += int(HZ * a.stay)
    env.update(CONQUEROR_STATE_DIR=state)
    if events:
        env['BARE_EVENTS'] = '; '.join(events)
    pi, job = launch(exe, a.folders[0], env, desktop)
    try:
        m, browse, start = Meter(pi.process, pi.pid, exe), a.stay * len(a.folders), time.monotonic()
        while (at := time.monotonic() - start) < browse + a.rest:
            m.look('browse' if at < browse else 'rest')
            time.sleep(0.1)
    finally:
        k32.TerminateJobObject(job, 0)           # only the programs that this script started
        k32.WaitForSingleObject(pi.process, 5000)
    rows = collections.defaultdict(lambda: [0.0, 0.0])
    for (tid, phase), v in m.sum.items():
        rows[m.names.get(tid, '(short)')][phase == 'rest'] += v
    print(f'{"thread":34}{"browse s":>10}{"%":>7}{"rest s":>10}{"%":>7}')
    rows['ALL'] = [sum(r[0] for r in rows.values()), sum(r[1] for r in rows.values())]
    for name, (b, r) in sorted(rows.items(), key=lambda x: -sum(x[1])):
        if b + r >= 0.05:
            print(f'{name[:33]:34}{b:10.2f}{100 * b / browse:7.1f}{r:10.2f}{100 * r / max(a.rest, 0.001):7.1f}')
    if not a.state:
        shutil.rmtree(state, ignore_errors=True)


if __name__ == '__main__':
    main()
