"""Memory of Conqueror at rest, for each look (docs/notes/memory.md).

    python tools/measure_memory.py <Conqueror.exe> [look ...] [--folder <folder>] [--home] [--runs N] [--window 1280x800]
                                   [--wait 10] [--jobs 4] [--events "<BARE_EVENTS>"] [--set NAME=VALUE] [--map]

A look is a value of CONQUEROR_APPEARANCE, for example "liquid dark" or "theme-ink". Each run uses its own state folder and its own
hidden desktop. The values are in MB:
  private   memory that only this process can use (commit)
  set       the part of it that is in RAM (private working set)
  gpu       dedicated memory of the graphics card, and shared: memory of the PC that the card uses
--map also shows what the private memory is: heaps and blocks, stacks, changed pages of programs.
"""
import argparse, collections, ctypes, os, shutil, subprocess, tempfile, time
from concurrent.futures import ThreadPoolExecutor
from ctypes import wintypes as w

import test_stale_list as h

MB = 1 << 20
psapi = ctypes.WinDLL('psapi')


class COUNTERS(ctypes.Structure):
    _fields_ = [('cb', w.DWORD), ('faults', w.DWORD)] + [(n, ctypes.c_size_t) for n in (
        'peak_set', 'set', 'a', 'b', 'c', 'd', 'pagefile', 'peak_pagefile', 'private', 'private_set', 'shared_commit')] + [('e', ctypes.c_size_t)]


class REGION(ctypes.Structure):
    _fields_ = [('base', ctypes.c_void_p), ('alloc', ctypes.c_void_p), ('alloc_protect', w.DWORD), ('part', w.WORD),
                ('size', ctypes.c_size_t), ('state', w.DWORD), ('protect', w.DWORD), ('type', w.DWORD)]


h.k32.VirtualQueryEx.argtypes = [w.HANDLE, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t]
h.k32.VirtualQueryEx.restype = ctypes.c_size_t
psapi.GetProcessMemoryInfo.argtypes = [w.HANDLE, ctypes.c_void_p, w.DWORD]
psapi.GetMappedFileNameW.argtypes = [w.HANDLE, ctypes.c_void_p, w.LPWSTR, w.DWORD]


def gpu(pid):
    """Dedicated and shared memory of the graphics card for a process."""
    r = subprocess.run(['powershell', '-NoProfile', '-Command',
                        f"(Get-Counter '\\GPU Process Memory(pid_{pid}_*)\\Dedicated Usage','\\GPU Process Memory(pid_{pid}_*)\\Shared Usage' "
                        "-ErrorAction SilentlyContinue).CounterSamples | % { $_.Path + ' ' + $_.CookedValue }"], capture_output=True, text=True)
    sums = {'dedicated': 0, 'shared': 0}
    for line in r.stdout.splitlines():
        for k in sums:
            if f'{k} usage' in line:
                sums[k] += float(line.split()[-1])
    return sums['dedicated'] / MB, sums['shared'] / MB


def counters(process):
    c = COUNTERS(cb=ctypes.sizeof(COUNTERS))
    if not psapi.GetProcessMemoryInfo(process, ctypes.byref(c), c.cb):
        raise ctypes.WinError()
    return c


def regions(process):
    """The committed private memory by kind, and the largest blocks."""
    at, kinds, blocks, images = 0, collections.Counter(), collections.Counter(), collections.Counter()
    r = REGION()
    while h.k32.VirtualQueryEx(process, at, ctypes.byref(r), ctypes.sizeof(r)):
        if r.state == 0x1000:
            kind = {0x20000: 'private', 0x40000: 'mapped', 0x1000000: 'image'}.get(r.type, '?')
            if kind == 'private':
                blocks[r.alloc or 0] += r.size
            elif kind == 'image' and r.protect in (4, 8, 0x40, 0x80):
                kind = 'image, writable'
            if kind.startswith('image'):
                name = ctypes.create_unicode_buffer(300)
                psapi.GetMappedFileNameW(process, r.base, name, 300)
                images[os.path.basename(name.value)] += r.size
            kinds[kind] += r.size
        at = (r.base or 0) + r.size
    return kinds, blocks, images


def one(exe, look, folder, a, desktop, root, n):
    state = os.path.join(root, f'state{n}')
    os.makedirs(state)
    env = {**os.environ, 'CONQUEROR_STATE_DIR': state, 'CONQUEROR_NET_SHEET': 'none', 'CONQUEROR_PROFILE_PANEL': 'none', 'CONQUEROR_NO_SPARE': '1',
           'CONQUEROR_APPEARANCE': look, 'CONQUEROR_WINDOW': a.window, **dict(s.split('=', 1) for s in a.set)}
    if a.events:
        env['BARE_EVENTS'] = a.events
    block = ''.join(f'{k}={v}\0' for k, v in sorted(env.items())) + '\0'
    si, pi = h.STARTUPINFO(cb=ctypes.sizeof(h.STARTUPINFO), desktop=desktop), h.PROCESS_INFORMATION()
    line = ctypes.create_unicode_buffer(f'"{exe}"' + (f' "{folder}"' if folder else ''))
    if not h.k32.CreateProcessW(None, line, None, None, False, 0x400, ctypes.create_unicode_buffer(block), None, ctypes.byref(si), ctypes.byref(pi)):
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        time.sleep(a.wait)
        c, g = counters(pi.process), gpu(pi.pid)
        text = []
        if a.map:
            kinds, blocks, images = regions(pi.process)
            text = [', '.join(f'{k} {v / MB:.1f}' for k, v in kinds.most_common()),
                    'blocks: ' + ' '.join(f'{v / MB:.1f}' for _, v in blocks.most_common(24)) + f' ({len(blocks)})',
                    'programs: ' + ', '.join(f'{k} {v / MB:.1f}' for k, v in images.most_common(10))]
        return (c.private / MB, c.private_set / MB, c.set / MB, *g), text
    finally:
        h.k32.TerminateProcess(pi.process, 0)      # this handle is the program that this script started
        h.k32.WaitForSingleObject(pi.process, 5000)
        h.k32.CloseHandle(pi.thread), h.k32.CloseHandle(pi.process)


def main():
    p = argparse.ArgumentParser()
    p.add_argument('exe'), p.add_argument('looks', nargs='*')
    p.add_argument('--folder'), p.add_argument('--home', action='store_true'), p.add_argument('--map', action='store_true')
    p.add_argument('--runs', type=int, default=3), p.add_argument('--wait', type=float, default=10), p.add_argument('--jobs', type=int, default=4)
    p.add_argument('--window', default='1280x800'), p.add_argument('--events'), p.add_argument('--set', action='append', default=[])
    a = p.parse_args()
    exe, desktop = os.path.abspath(a.exe), f'cq-mem-{os.getpid()}'
    desk = h.u32.CreateDesktopW(desktop, None, None, 0, 0x10000000, None)
    root = tempfile.mkdtemp(prefix='cq-mem-')
    print(f'{"":28}{"private":>9}{"priv. set":>10}{"set":>8}{"gpu":>8}{"shared":>8}   MB, the median of {a.runs}')
    folders = ([None] if a.home or not a.folder else []) + ([os.path.abspath(a.folder)] if a.folder else [])
    cases = [(folder, look) for folder in folders for look in a.looks or ['normal light', 'liquid light', 'nexus']]
    try:
        with ThreadPoolExecutor(a.jobs) as pool:      # private memory does not depend on the other runs
            runs = [[pool.submit(one, exe, look, folder, a, desktop, root, i * a.runs + k) for k in range(a.runs)] for i, (folder, look) in enumerate(cases)]
            for (folder, look), group in zip(cases, runs):
                got = [r.result() for r in group]
                mid = [sorted(v)[len(v) // 2] for v in zip(*(g[0] for g in got))]
                print(f'{look + (", folder" if folder else ", Home"):28}{mid[0]:9.1f}{mid[1]:10.1f}{mid[2]:8.1f}{mid[3]:8.1f}{mid[4]:8.1f}', flush=True)
                for t in got[0][1]:
                    print('    ' + t)
    finally:
        h.u32.CloseDesktop(desk)
        time.sleep(0.5)
        shutil.rmtree(root, ignore_errors=True)


if __name__ == '__main__':
    main()
