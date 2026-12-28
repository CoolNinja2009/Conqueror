"""Tests that an update keeps each option of the setup program.

    python tools/test_setup_update.py [NSIS template]

An update starts each option as the installed version has it. The script takes the functions that decide this from
cmake/NSIS.template.in and makes a small setup program with empty options. Its registry entries are below a test key and its
shortcuts are in a temporary folder, so it can run on a PC with a real Conqueror. It writes which options are on to a file.
It stops when the template has an option that it does not know.
"""
import os, re, shutil, subprocess, sys, tempfile, winreg
from concurrent.futures import ThreadPoolExecutor

import test_stale_list as h
from test_setup_dialogs import MAKENSIS, REPO, part

USER = winreg.HKEY_CURRENT_USER
ROOT = f'Software\\ConquerorSetupTest-{os.getpid()}'
FUNCTIONS = ('PreselectDialogs', 'PreselectFolders', 'PreselectGoz', 'PreselectFirewall', 'PreselectInstalled')
NEW = {'SecPicker', 'SecFolders', 'SecPlayer', 'SecAudio', 'SecStartMenu'}   # what a new install starts with


def template():
    with open(sys.argv[1] if len(sys.argv) > 1 else os.path.join(REPO, 'cmake', 'NSIS.template.in'), encoding='utf-8') as f:
        return f.read()


def make(root):
    t = template()
    sections = re.findall(r'^Section (/o )?"[^"]*" (Sec\w+)', t, re.M)
    names = [n for _, n in sections if n != 'SecApp']
    if set(names) != set(ALL):
        sys.exit(f'The options of the template changed. This test must know each one: {sorted(set(names) ^ set(ALL))}')
    code = '\n'.join(part(t, f'Function {n}\n', 'FunctionEnd') for n in ('DialogsAreOn',) + FUNCTIONS)
    calls = part(t, 'Function .onInit', 'FunctionEnd')
    for n in FUNCTIONS:
        if f'Call {n}' not in calls:
            sys.exit(f'.onInit does not call {n}')
    order = sorted(FUNCTIONS, key=lambda n: calls.index(f'Call {n}'))
    code = (code.replace('Software\\Classes', '${KEY}\\Classes').replace('Software\\Conqueror', '${KEY}\\Conqueror')
            .replace('$SMPROGRAMS', '$INSTDIR\\start').replace('$DESKTOP', '$INSTDIR\\desktop'))
    for start in ('Function PreselectGoz', 'Function PreselectFirewall'):   # they ask Windows: the test answers
        assert start in code
    lines = [f'Section {flag}"{n}" {n}\nSectionEnd' for flag, n in sections if n != 'SecApp']
    out = '\n'.join(f'  ${{If}} ${{SectionIsSelected}} ${{{n}}}\n    FileWrite $9 "{n} "\n  ${{EndIf}}' for n in names)
    variables = '\n'.join(sorted(set(re.findall(r'^Var \w+', t, re.M))))
    script = f'''Unicode true
!include LogicLib.nsh
!include Sections.nsh
!include FileFunc.nsh
!define KEY "$8"
!define APP "Conqueror"
!define UNINSTALLER "Uninstall Conqueror.exe"
!define PLAYER_EXE "ConquerorPlayer.exe"
!define ARC_PROGID "Conqueror.Archive"
!define AUD_PROGID "Conqueror.Audio"
!define CLASSES "${{KEY}}\\Classes"
!define SPLORER_PLAYER
Name "options"
OutFile "options.exe"
RequestExecutionLevel user
AutoCloseWindow true
InstallDir "$TEMP"
Page instfiles
{variables}
{chr(10).join(lines)}
Function GozServiceInstalled
  ReadEnvStr $R0 CQ_GOZ
FunctionEnd
Function FirewallRuleExists
  ReadEnvStr $R0 CQ_FIREWALL
FunctionEnd
{code}
Function .onInit
  ReadEnvStr $INSTDIR CQ_APP
  ReadEnvStr $8 CQ_KEY
{chr(10).join('  Call ' + n for n in order)}
FunctionEnd
Section
  FileOpen $9 "$INSTDIR\\result" w
{out}
  FileClose $9
SectionEnd
'''
    with open(os.path.join(root, 'options.nsi'), 'w', encoding='utf-8') as f:
        f.write(script)
    r = subprocess.run([MAKENSIS, '/V2', 'options.nsi'], cwd=root, capture_output=True, text=True)
    if r.returncode:
        sys.exit(r.stdout + r.stderr)
    return os.path.join(root, 'options.exe')


def touch(path):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    open(path, 'w').close()


def value(key, name, data, kind=winreg.REG_SZ):
    with winreg.CreateKey(USER, key) as k:
        winreg.SetValueEx(k, name, 0, kind, data)


# how the installed version shows that an option is on
ALL = {
    'SecPicker': lambda app, key, env: winreg.CloseKey(winreg.CreateKey(USER, key + r'\Conqueror\Dialogs\Saved')),
    'SecFolders': lambda app, key, env: value(key + r'\Classes\Folder\shell\open\command', '', f'"{app}\\ConquerorOpen.exe" "%1"'),
    'SecPlayer': lambda app, key, env: touch(app + r'\ConquerorPlayer.exe'),
    'SecAudio': lambda app, key, env: value(key + r'\Classes\Conqueror.Audio\shell\open\command', '', 'x'),
    'SecGoz': lambda app, key, env: env.update(CQ_GOZ='1'),
    'SecFirewall': lambda app, key, env: env.update(CQ_FIREWALL='1'),
    'SecArchives': lambda app, key, env: value(key + r'\Classes\Conqueror.Archive\shell\open\command', '', 'x'),
    'SecStartMenu': lambda app, key, env: touch(app + r'\start\Conqueror.lnk'),
    'SecDesktop': lambda app, key, env: touch(app + r'\desktop\Conqueror.lnk'),
}


def remove(key):
    try:
        with winreg.OpenKey(USER, key, 0, winreg.KEY_READ) as k:
            while True:
                try:
                    remove(key + '\\' + winreg.EnumKey(k, 0))
                except OSError:
                    break
        winreg.DeleteKey(USER, key)
    except OSError:
        pass


def main():
    root = tempfile.mkdtemp(prefix='cq-update-')
    desk = f'cq-update-{os.getpid()}'
    if not h.u32.CreateDesktopW(desk, None, None, 0, 0x10000000, None):
        raise OSError('no desktop')
    cases = [('new install', None, NEW, NEW - {'SecPicker'})]   # a silent new install does not take the dialogs: nobody saw the option
    cases += [('update, all on', set(ALL), None, None), ('update, all off', set(), None, None)]
    for name in ALL:
        cases += [(f'update, only {name} on', {name}, None, None), (f'update, only {name} off', set(ALL) - {name}, None, None)]
    jobs = [(i * 2 + s, title, on, bool(s), on if on is not None else silent if s else page)
            for i, (title, on, page, silent) in enumerate(cases) for s in (0, 1)]
    try:
        setup = make(root)

        def run(job):
            n, title, on, silent, want = job
            app, key = os.path.join(root, str(n)), f'{ROOT}\\{n}'
            os.mkdir(app)
            env = {'CQ_APP': app, 'CQ_KEY': key, 'CQ_GOZ': '0', 'CQ_FIREWALL': '0'}
            if on is not None:
                touch(app + r'\Uninstall Conqueror.exe')
                for name in on:
                    ALL[name](app, key, env)
            if silent:
                code = subprocess.run([setup, '/S'], env={**os.environ, **env}, timeout=60).returncode
            else:
                code, _ = h.run(setup, [], env, desk, 60)
            try:
                with open(app + r'\result') as f:
                    got = set(f.read().split())
            except OSError:
                got = {'no result'}
            ok = code == 0 and got == set(want)
            return ok, f"{'ok  ' if ok else 'FAIL'} {title}, {'silent' if silent else 'page'}" + ('' if ok else f': exit {code}, different: {sorted(got ^ set(want))}')
        with ThreadPoolExecutor(4) as pool:
            results = list(pool.map(run, jobs))
    finally:
        remove(ROOT)
        shutil.rmtree(root, ignore_errors=True)
    for ok, line in results:
        print(line)
    bad = sum(not ok for ok, _ in results)
    print(f'{len(results) - bad} of {len(results)} passed')
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
