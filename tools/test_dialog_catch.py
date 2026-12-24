"""Tests how the helper gives Conqueror the Windows dialogs that the dialog DLL does not get (src/plat/win/apps/dialog_catch.c).

    python tools/test_dialog_catch.py <folder of Conqueror.exe> [case ...] [--keep]

The folder must also have dialog_host.exe (build target dialog_host). Each case has its own hidden desktop with one app and one
helper (ConquerorOpen.exe --catch-dialogs). Nothing is registered, so each app shows a Windows dialog. The helper must hide it,
and the real picker, with played keys, must give the answer. The result is what the app prints.
The cases "dll-..." run last, with the registration, so they test the DLL and the helper together. The script skips them when the
setting is on for this user, because it undoes the registration.
"""
import ctypes, msvcrt, os, shutil, subprocess, sys, tempfile, time, winreg
from concurrent.futures import ThreadPoolExecutor
from ctypes import wintypes as w

import test_setup_dialogs as setup
import test_stale_list as h

u32, k32 = h.u32, h.k32
EACH = ctypes.WINFUNCTYPE(ctypes.c_bool, w.HWND, w.LPARAM)
u32.EnumDesktopWindows.argtypes = [w.HANDLE, EACH, w.LPARAM]
for f in ('GetWindow', 'GetDlgItem'):
    getattr(u32, f).restype = w.HWND
u32.GetWindow.argtypes = [w.HWND, w.UINT]
u32.PostMessageW.argtypes = [w.HWND, w.UINT, w.WPARAM, w.LPARAM]
u32.GetWindowLongPtrW.argtypes, u32.GetWindowLongPtrW.restype = [w.HWND, ctypes.c_int], ctypes.c_ssize_t
u32.GetWindowThreadProcessId.argtypes = [w.HWND, ctypes.POINTER(w.DWORD)]
APPS = r'Software\Conqueror\Dialogs\Apps'
SHELL = os.path.expandvars(r'%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe')

OPEN = '$d = New-Object Windows.Forms.OpenFileDialog; $d.InitialDirectory = $dir; $d.Filter = "Text (*.txt)|*.txt|All|*.*"; '
SAVE = '$d = New-Object Windows.Forms.SaveFileDialog; $d.InitialDirectory = $dir; $d.Filter = "Text (*.txt)|*.txt|All|*.*"; '
OLD = '$d.AutoUpgradeEnabled = $false; '
END = '"$($d.ShowDialog()) $($d.FileNames -join \';\')"'
REFUSE = '$script:n = 0; $d.add_FileOk({ param($s, $e) $script:n++; $e.Cancel = $true }); $r = $d.ShowDialog(); "$r $script:n"'
BOX = '$d.add_FileOk({ param($s, $e) [void][Windows.Forms.MessageBox]::Show("not this one", "The app says"); $e.Cancel = $true }); $r = $d.ShowDialog(); "$r"'
FOLDER = '$d = New-Object Windows.Forms.FolderBrowserDialog; '


def typed(text, at=40):
    return f'{at}:key:alt+n; {at + 6}:text:{text}; {at + 16}:key:enter'


# name: (the app: a mode of dialog_host or a script, the keys in the picker, the text of the app, what the test does)
# the picker ignores keys until the app answers, and a busy PC makes that late
ESC = '; '.join(f'{n}:key:esc' for n in range(200, 860, 60))
CASES = {
    'open': ('legacy', typed('two.txt'), r'OK {dir}\two.txt', None),
    'open-cancel': ('legacy', '40:key:esc', 'Cancel', None),
    'open-missing': ('legacy', typed('nothing.txt') + '; 260:key:esc; 400:key:esc; 600:key:esc', 'Cancel', 'close box'),
    'save': ('legacy-save', '40:text:neu; 50:key:enter', r'OK {dir}\neu.txt', None),
    'save-replace': (SAVE + '$d.FileName = "one.txt"; ' + END, '50:key:enter; 80:key:enter', r'OK {dir}\one.txt', None),
    'save-keep': (SAVE + '$d.FileName = "one.txt"; ' + END, '50:key:enter; 80:key:esc; 100:key:esc; 160:key:esc; 240:key:esc', 'Cancel one.txt', None),
    'many': (OPEN + '$d.Multiselect = $true; ' + END, typed('"one.txt" "two.txt"'), r'OK {dir}\one.txt;{dir}\two.txt', None),
    'one-only': (OPEN + END, typed('one.txt'), r'OK {dir}\one.txt', None),
    'folder': ('folder', typed('sub'), r'OK {dir}\sub', None),
    'folder-current': ('folder', '50:key:enter', r'OK {dir}', None),
    'controls': ('controls', '60:key:enter', r'OK {dir}\report.html 11 22 1', None),
    'old-open': (OPEN + OLD + END, typed(r'{dir}\two.txt'), r'OK {dir}\two.txt', None),
    'old-many': (OPEN + OLD + '$d.Multiselect = $true; ' + END, typed(r'"{dir}\one.txt" "{dir}\two.txt"'), r'OK {dir}\one.txt;{dir}\two.txt', None),
    'old-save': (SAVE + OLD + END, r'40:key:ctrl+a; 44:text:{dir}\alt; 60:key:enter', r'OK {dir}\alt.txt', None),
    'old-replace': (SAVE + OLD + '$d.FileName = "one.txt"; ' + END, r'40:key:ctrl+a; 44:text:{dir}\one.txt; 60:key:enter; 90:key:enter',
                    r'OK {dir}\one.txt', None),
    'app-refuses': (SAVE + '$d.FileName = "new"; ' + REFUSE, '50:key:enter; ' + ESC, 'Cancel 1', None),
    'app-refuses-twice': (SAVE + '$d.FileName = "new"; ' + REFUSE, '50:key:enter; 200:key:enter', 'visible', 'wait'),
    'app-message': (SAVE + '$d.FileName = "new"; ' + BOX, '50:key:enter; ' + ESC, 'Cancel', 'close box'),
    'app-closes': ('legacy', '', 'Cancel', 'cancel dialog'),
    'helper-ends': ('legacy', '', 'visible', 'end helper'),
    # with the registration
    'dll-open': (OPEN + END, typed('two.txt'), r'OK {dir}\two.txt', 'only dll'),
    'dll-foreign': ('foreign', typed('two.txt'), r'OK {dir}\two.txt', None),
    'dll-picker-ends': (OPEN + END, '', 'visible', 'end picker'),   # the DLL shows the Windows dialog, and the helper leaves it alone
    'dll-background': ('legacy', typed('two.txt'), r'OK {dir}\two.txt', None),   # the helper as sign-in starts it
    'dll-quit': ('legacy', '', 'visible', 'quit helper'),   # as an update of Conqueror ends it
    'picker-ends': ('legacy', '', 'visible', 'end picker'),
}


def windows(desk, dialogs=True):
    """The dialogs of Windows on the desktop: (window, title, owner, seen by the user). dialogs=False: the other windows."""
    out = []

    def one(wnd, _):
        name, title = ctypes.create_unicode_buffer(40), ctypes.create_unicode_buffer(200)
        u32.GetClassNameW(w.HWND(wnd), name, 40)
        if u32.IsWindowVisible(w.HWND(wnd)) and (name.value == '#32770') == dialogs:
            u32.GetWindowTextW(w.HWND(wnd), title, 200)
            clear = bool(u32.GetWindowLongPtrW(wnd, -20) & 0x80000)
            out.append((wnd, title.value, u32.GetWindow(wnd, 4), not clear and bool(u32.IsWindowEnabled(w.HWND(wnd)))))
        return True
    u32.EnumDesktopWindows(desk, EACH(one), 0)
    return out


def start(line, desk_name, env, out=None):
    si = h.STARTUPINFO(cb=ctypes.sizeof(h.STARTUPINFO), desktop=desk_name)
    if out:
        si.flags, si.o, si.e = 0x100, msvcrt.get_osfhandle(out.fileno()), msvcrt.get_osfhandle(out.fileno())
        os.set_handle_inheritable(si.o, True)
    pi = h.PROCESS_INFORMATION()
    block = ''.join(f'{k}={v}\0' for k, v in sorted({**os.environ, **env}.items())) + '\0'
    if not k32.CreateProcessW(None, ctypes.create_unicode_buffer(subprocess.list2cmdline(line)), None, None, bool(out), 0x08000400,
                              ctypes.create_unicode_buffer(block), None, ctypes.byref(si), ctypes.byref(pi)):
        raise ctypes.WinError(ctypes.get_last_error())
    k32.CloseHandle(pi.thread)
    return pi


def picker_window(desk, not_pids):
    for wnd, *_ in windows(desk, dialogs=False):
        pid = w.DWORD()
        u32.GetWindowThreadProcessId(wnd, ctypes.byref(pid))
        if pid.value not in not_pids and u32.GetWindowLongPtrW(wnd, -16) & 0x40000:   # a frame that the user can size
            return pid.value
    return 0


def end_process(pid):
    p = k32.OpenProcess(1, False, pid)
    k32.TerminateProcess(w.HANDLE(p), 1)
    k32.CloseHandle(w.HANDLE(p))


def run_case(name, folder, root):
    app, keys, want, act = CASES[name]
    base = os.path.join(root, name)
    files, log = os.path.join(base, 'files'), os.path.join(base, 'log.txt')
    os.makedirs(os.path.join(files, 'sub'))
    for n in ('one.txt', 'two.txt'):
        with open(os.path.join(files, n), 'w') as f:
            f.write(n)
    desk_name = f'cq-catch-{os.getpid()}-{name}'
    desk = u32.CreateDesktopW(desk_name, None, None, 0, 0x10000000, None)
    env = {'CONQUEROR_FM_LOG': log, 'CONQUEROR_STATE_DIR': os.path.join(base, 'state'), 'CONQUEROR_NET_DIR': os.path.join(base, 'net'),
           'CONQUEROR_NET_SHEET': 'none', 'CONQUEROR_PROFILE_PANEL': 'none', 'BARE_EVENTS': keys.replace('{dir}', files) or '9000:key:esc',
           'BARE_CAPTURE': os.path.join(base, 'picker.bmp'), 'BARE_CAPTURE_FRAMES': '900',
           'CONQUEROR_DIALOG_TRACE': os.path.join(base, 'trace.txt')}
    tool = os.path.join(folder, 'ConquerorOpen.exe')
    whole = name in ('dll-background', 'dll-quit')
    helper = start([tool, '--background' if whole else '--catch-dialogs'], desk_name, env)
    for _ in range(100):
        if os.path.exists(log) and 'dialogs: on' in open(log).read():
            break
        time.sleep(0.02)
    if whole:   # a second start must only tell the first one to read its options
        second = start([tool, '--background'], desk_name, env)
        ended = k32.WaitForSingleObject(second.process, 5000) == 0
        k32.CloseHandle(second.process)
        if not ended or not k32.WaitForSingleObject(helper.process, 0):
            return name, False, 'two helpers, or none', 'one helper', 0, open(log).read()
    out_path = os.path.join(base, 'out.txt')
    if app.startswith('$'):
        line = [SHELL, '-NoProfile', '-Sta', '-Command', f"$dir = '{files}'; Add-Type -AssemblyName System.Windows.Forms; {app}"]
    else:
        line = [os.path.join(folder, 'dialog_host.exe'), app, files]
    seen, boxes, done, got = 0, 0, False, None
    with open(out_path, 'w') as out:
        pi = start(line, desk_name, env, out)   # the DLL starts the picker from the app
        end = time.monotonic() + 30
        while time.monotonic() < end and k32.WaitForSingleObject(pi.process, 15):
            for wnd, title, owner, user in windows(desk):
                box = title in ('The app says', 'Confirm Save As') or any(o[0] == owner for o in windows(desk))
                seen += user and not box and not done
                if act == 'close box' and box and boxes < 3:
                    time.sleep(0.3)
                    u32.PostMessageW(wnd, 0x10, 0, 0)
                    boxes += 1
                elif box and title == 'Confirm Save As':
                    boxes += 1
                if act == 'wait' and user and not done:
                    done, got = True, 'visible'
                    u32.PostMessageW(wnd, 0x111, 2, 0)
                if act in ('cancel dialog', 'end helper', 'end picker', 'quit helper') and not done and name != 'dll-picker-ends':
                    pid = picker_window(desk, (pi.pid, helper.pid))
                    if not pid or not user and 'picker ready' not in open(log).read():
                        continue
                    done = True
                    if act == 'cancel dialog':
                        u32.PostMessageW(wnd, 0x111, 2, 0)
                    else:
                        if act == 'end helper':
                            k32.TerminateProcess(helper.process, 1)
                        elif act == 'quit helper':
                            k32.CloseHandle(start([tool, '--quit'], desk_name, env).process)
                        else:
                            end_process(pid)
                        limit = time.monotonic() + 5
                        while time.monotonic() < limit and not got:
                            time.sleep(0.02)
                            got = 'visible' if any(x[3] for x in windows(desk)) else None
                        if act == 'quit helper' and k32.WaitForSingleObject(helper.process, 5000):
                            got = 'the helper did not stop'
                        u32.PostMessageW(wnd, 0x111, 2, 0)
            if name == 'dll-picker-ends' and not done:
                trace = open(env['CONQUEROR_DIALOG_TRACE']).read() if os.path.exists(env['CONQUEROR_DIALOG_TRACE']) else ''
                pid = 'picker ready' in trace and picker_window(desk, (pi.pid, helper.pid))
                if pid:
                    done = True
                    end_process(pid)
                    limit = time.monotonic() + 12
                    while time.monotonic() < limit and not any(x[3] for x in windows(desk)):
                        time.sleep(0.05)
                    time.sleep(2)   # long enough for a second picker
                    here = windows(desk)
                    got = 'visible' if any(x[3] for x in here) and not picker_window(desk, (pi.pid, helper.pid)) else str(here)
                    for x in here:
                        u32.PostMessageW(x[0], 0x111, 2, 0)
        if k32.WaitForSingleObject(pi.process, 0):
            got = got or 'the app waits: ' + str(windows(desk))
            k32.TerminateProcess(pi.process, 1)
        k32.CloseHandle(pi.process)
    if got is None:
        got = open(out_path, encoding='utf-8', errors='replace').read().strip()
    k32.TerminateProcess(helper.process, 1)
    k32.WaitForSingleObject(helper.process, 2000)
    k32.CloseHandle(helper.process)
    want = want.replace('{dir}', files)
    good = got == want and not (seen and act not in ('end helper', 'end picker', 'quit helper', 'wait')) and (act != 'close box' or boxes)
    text = open(log).read()
    if not good and os.path.exists(env['CONQUEROR_DIALOG_TRACE']):
        text += open(env['CONQUEROR_DIALOG_TRACE']).read()
    if act == 'only dll' and 'hidden' in text:
        good, got = False, got + ' (but the helper had a Windows dialog)'
    return name, good, got, want, seen, text


def options_on():
    try:
        with winreg.OpenKey(winreg.HKEY_CURRENT_USER, r'Software\Conqueror\DefaultFM') as k:
            for name in ('Watch', 'Tray', 'Jump'):
                try:
                    if winreg.QueryValueEx(k, name)[0]:
                        return True
                except OSError:
                    pass
    except OSError:
        pass
    return False


def main():
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    folder = os.path.abspath(args[0])
    root = tempfile.mkdtemp(prefix='cq-catch-')
    names = args[1:] or list(CASES)
    bad = 0

    def run(names):
        nonlocal bad
        with ThreadPoolExecutor(4) as pool:
            for name, good, got, want, seen, log in pool.map(lambda n: run_case(n, folder, root), names):
                bad += not good
                print('ok  ' if good else 'FAIL', name, '(hidden early)' if 'hidden early' in log else '')
                if '--log' in sys.argv or not good:
                    print('     ' + log.replace('\n', '\n     '))
                if not good:
                    print(f'     got  {got!r}\n     want {want!r}\n     the user saw the Windows dialog {seen} times')
    try:
        run([n for n in names if not n.startswith('dll')])
        dll = [n for n in names if n.startswith('dll')]
        if options_on():   # the watch for the windows of Explorer must not run in a test
            dll = [n for n in dll if n not in ('dll-background', 'dll-quit')]
            print('skipped, because an option of the helper is on: dll-background dll-quit')
        if dll and (setup.exists(setup.KEY + r'\Saved') or setup.server()):
            print('skipped, because the setting is on:', *dll)
        elif dll:
            had_key, had_run, tool = setup.exists(setup.KEY), setup.sign_in(), os.path.join(folder, 'ConquerorOpen.exe')
            subprocess.run([tool, '--set-dialogs'])
            try:
                run(dll)
            finally:
                subprocess.run([tool, '--undo-dialogs'])
                if not options_on():   # with nothing on, the helper must stop by itself
                    name = f'cq-catch-{os.getpid()}-off'   # not the desktop of the user, where a real helper can run
                    desk = u32.CreateDesktopW(name, None, None, 0, 0x10000000, None)
                    pi = start([tool, '--background'], name, {})
                    ended = k32.WaitForSingleObject(pi.process, 10000) == 0
                    if not ended:
                        k32.TerminateProcess(pi.process, 1)
                    k32.CloseHandle(pi.process)
                    u32.CloseDesktop(w.HANDLE(desk))
                    bad += not ended
                    print('ok  ' if ended else 'FAIL', 'the helper stops when the setting is off')
                setup.sign_in(had_run)
                if not had_key:
                    setup.forget()
    finally:
        try:   # the cases that end the picker count as failures of the app
            with winreg.OpenKey(winreg.HKEY_CURRENT_USER, APPS, 0, winreg.KEY_SET_VALUE) as k:
                for exe in (SHELL, os.path.join(folder, 'dialog_host.exe')):
                    try:
                        winreg.DeleteValue(k, exe)
                    except OSError:
                        pass
        except OSError:
            pass
        if '--keep' in sys.argv:
            print('kept:', root)
        else:
            shutil.rmtree(root, ignore_errors=True)
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
