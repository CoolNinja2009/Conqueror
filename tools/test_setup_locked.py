"""Tests setup while another program has a dialog DLL loaded, and while ConquerorOpen.exe still runs.

    python tools/test_setup_locked.py [ConquerorDialog-<version>.dll]

The script takes FREE_DLL from cmake/NSIS.template.in and makes two small setup programs, one with FREE_DLL and one without it.
Each writes one DLL into a temporary folder while a different process has that DLL loaded. They write no registry value, so the
test can run on a PC with a real Conqueror. Without an argument, the script uses a DLL of Windows as the content of the file.
"""
import os, shutil, subprocess, sys, tempfile

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
MAKENSIS = next((p for p in (os.path.expandvars(v + r'\NSIS\makensis.exe') for v in ('%ProgramFiles(x86)%', '%ProgramFiles%'))
                 if os.path.exists(p)), 'makensis')
HOLD = '''import ctypes, sys
k = ctypes.WinDLL('kernel32', use_last_error=True)
k.LoadLibraryExW.restype = ctypes.c_void_p
print('loaded' if k.LoadLibraryExW(ctypes.c_wchar_p(sys.argv[1]), None, 1) else ctypes.get_last_error(), flush=True)
sys.stdin.read()'''
NAME = 'ConquerorDialog-9.9.9'


def make(root, app, macro, free):
    out = os.path.join(root, 'free.exe' if free else 'plain.exe')
    with open(os.path.join(root, 'part.nsi'), 'w', encoding='utf-8') as f:
        f.write(f'''Unicode true
!include LogicLib.nsh
Name "part"
OutFile "{out}"
RequestExecutionLevel user
InstallDir "{app}"
{macro}
Section
  SetOutPath "$INSTDIR"
  {'!insertmacro FREE_DLL "' + NAME + '"' if free else ''}
  File "{os.path.join(root, 'new', NAME + '.dll')}"
  FileOpen $0 "$INSTDIR\\end" w   ; setup came to its end. A silent setup skips a file that it can't write, and tells nothing
  FileClose $0
SectionEnd
''')
    r = subprocess.run([MAKENSIS, '/V2', '/WX', os.path.join(root, 'part.nsi')], capture_output=True, text=True)
    if r.returncode:
        sys.exit(r.stdout + r.stderr)
    return out


def make_open(root, app, macro, free):
    out = os.path.join(root, 'open-free.exe' if free else 'open-plain.exe')
    with open(os.path.join(root, 'open.nsi'), 'w', encoding='utf-8') as f:
        f.write(f'''Unicode true
!include LogicLib.nsh
Name "part"
OutFile "{out}"
RequestExecutionLevel user
InstallDir "{app}"
{macro}
Section
  SetOutPath "$INSTDIR"
  {'!insertmacro FREE_OPEN' if free else ''}
  File "{os.path.join(root, 'new', 'ConquerorOpen.exe')}"
SectionEnd
''')
    r = subprocess.run([MAKENSIS, '/V2', '/WX', os.path.join(root, 'open.nsi')], capture_output=True, text=True)
    if r.returncode:
        sys.exit(r.stdout + r.stderr)
    return out


def test_open(template):
    """The helper runs while setup replaces it. ping.exe is the helper here."""
    i = template.index('!macro FREE_OPEN')
    macro = template[i:template.index('!macroend', i) + len('!macroend')]
    use, copy = template.index('!insertmacro FREE_OPEN'), template.index('File /r /x player')
    root, bad, p = tempfile.mkdtemp(prefix='cq-open-'), 0, None
    app, new = os.path.join(root, 'app'), os.path.join(root, 'new')
    exe = os.path.join(app, 'ConquerorOpen.exe')
    os.mkdir(app), os.mkdir(new)
    with open(os.path.expandvars(r'%SystemRoot%\System32\ping.exe'), 'rb') as f:
        old = f.read()
    fresh = old + b'the new version'
    with open(exe, 'wb') as f:
        f.write(old)
    with open(os.path.join(new, 'ConquerorOpen.exe'), 'wb') as f:
        f.write(fresh)

    def read(path):
        with open(path, 'rb') as f:
            return f.read()

    def check(title, ok):
        nonlocal bad
        bad += not ok
        print('ok  ' if ok else 'FAIL', title, '' if ok else sorted(os.listdir(app)))

    try:
        check('setup frees the helper before it copies the files', use < copy)
        plain, free = make_open(root, app, macro, False), make_open(root, app, macro, True)
        p = subprocess.Popen([exe, '-n', '60', '127.0.0.1'], stdout=subprocess.DEVNULL)
        subprocess.run([plain, '/S'], timeout=30)
        check('without FREE_OPEN, the old helper stays (the fault is there)', read(exe) == old and p.poll() is None)
        subprocess.run([free, '/S'], timeout=30)
        check('with FREE_OPEN, the new helper is there', read(exe) == fresh and p.poll() is None)
        check('the helper that runs has a new name', read(os.path.join(app, 'ConquerorOpen.old1.exe')) == old)
        p.kill()
        p.wait(10)
        os.remove(os.path.join(app, 'ConquerorOpen.old1.exe'))
        subprocess.run([free, '/S'], timeout=30)
        check('an update when no helper runs', read(exe) == fresh and os.listdir(app) == ['ConquerorOpen.exe'])
    finally:
        if p:
            p.kill()
            p.wait(10)
        shutil.rmtree(root, ignore_errors=True)
    return bad


def main():
    source = sys.argv[1] if len(sys.argv) > 1 else os.path.expandvars(r'%SystemRoot%\System32\version.dll')
    with open(os.path.join(REPO, 'cmake', 'NSIS.template.in'), encoding='utf-8') as f:
        t = f.read()
    i = t.index('!macro FREE_DLL')
    macro = t[i:t.index('!macroend', i) + len('!macroend')]
    assert t.count('!insertmacro FREE_DLL "ConquerorDialog-') == 2 and t.count('!insertmacro FREE_DLL "ConquerorDialog32-') == 2
    root, held, bad = tempfile.mkdtemp(prefix='cq-locked-'), [], 0
    app, new = os.path.join(root, 'app'), os.path.join(root, 'new')
    dll = os.path.join(app, NAME + '.dll')
    os.mkdir(app), os.mkdir(new)
    with open(source, 'rb') as f:
        old = f.read()
    fresh = old + b'the new version'
    with open(os.path.join(new, NAME + '.dll'), 'wb') as f:
        f.write(fresh)

    def read(path):
        with open(path, 'rb') as f:
            return f.read()

    def hold():
        p = subprocess.Popen([sys.executable, '-c', HOLD, dll], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
        held.append(p)
        if p.stdout.readline().strip() != 'loaded':
            raise OSError('the DLL did not load')

    def run(setup):
        end = os.path.join(app, 'end')
        if os.path.exists(end):
            os.remove(end)
        subprocess.run([setup, '/S'], timeout=30)
        return os.path.exists(end)

    def check(title, ok):
        nonlocal bad
        bad += not ok
        print('ok  ' if ok else 'FAIL', title, '' if ok else sorted(os.listdir(app)))

    try:
        plain, free = make(root, app, macro, False), make(root, app, macro, True)
        with open(dll, 'wb') as f:
            f.write(old)
        hold()
        run(plain)
        check('without FREE_DLL, the old file stays (the fault is there)', read(dll) == old)
        done = run(free)
        first = os.path.join(app, NAME + '.old1.dll')
        check('with FREE_DLL, the new file is there', done and read(dll) == fresh)
        check('the program keeps its old file', os.path.exists(first) and read(first) == old and held[0].poll() is None)
        hold()
        check('a second update, with both files loaded', run(free) and read(dll) == fresh
              and os.path.exists(os.path.join(app, NAME + '.old2.dll')))
        for p in held:
            p.stdin.close()
            p.wait(10)
        for n in (1, 2):
            os.remove(os.path.join(app, f'{NAME}.old{n}.dll'))
        check('an update with no program', run(free) and read(dll) == fresh and sorted(os.listdir(app)) == [NAME + '.dll', 'end'])
    finally:
        for p in held:
            p.kill()
            p.wait(10)
        shutil.rmtree(root, ignore_errors=True)
    bad += test_open(t)
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
