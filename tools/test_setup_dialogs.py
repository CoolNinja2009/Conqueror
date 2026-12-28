"""Tests the option "Conqueror for Open and Save dialogs" of the setup program.

    python tools/test_setup_dialogs.py <folder of ConquerorOpen.exe>

The script takes the parts for the dialogs from cmake/NSIS.template.in and makes a small setup program with only these
parts. So it can run on a PC with a real Conqueror, where tools/test_installer.ps1 refuses to run. The small setup makes no
shortcut and no uninstaller. It registers a copy of the dialog DLL for this user for some seconds. The script stops when
the setting is on, and it puts the key of the setting back at its end. A setup with a page runs on a hidden desktop.
"""
import os, shutil, subprocess, sys, tempfile, winreg

import test_stale_list as h

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
MAKENSIS = next((p for p in (os.path.expandvars(v + r'\NSIS\makensis.exe') for v in ('%ProgramFiles(x86)%', '%ProgramFiles%'))
                 if os.path.exists(p)), 'makensis')
KEY = r'Software\Conqueror\Dialogs'
SAVE = r'Software\Classes\CLSID\{C0B4E2F3-BA21-4773-8DBA-335EC946EB8B}\InprocServer32'
RUN = r'Software\Microsoft\Windows\CurrentVersion\Run'   # the option starts the helper at sign-in
USER = winreg.HKEY_CURRENT_USER


def exists(key):
    try:
        winreg.CloseKey(winreg.OpenKey(USER, key))
        return True
    except OSError:
        return False


def server():
    try:
        return winreg.QueryValue(USER, SAVE)
    except OSError:
        return None


def sign_in(value=None):
    """The start of the helper at sign-in: reads it, or puts it back."""
    with winreg.OpenKey(USER, RUN, 0, winreg.KEY_READ | winreg.KEY_WRITE) as k:
        try:
            if value is None:
                return winreg.QueryValueEx(k, 'ConquerorOpen')[0]
            winreg.SetValueEx(k, 'ConquerorOpen', 0, winreg.REG_SZ, value) if value else winreg.DeleteValue(k, 'ConquerorOpen')
        except OSError:
            return ''


def forget():
    for k in (KEY + r'\Apps', KEY):
        try:
            winreg.DeleteKey(USER, k)
        except OSError:
            pass


def part(text, start, end):
    i = text.index(start)
    return text[i:text.index(end, i) + len(end)]


def make(folder, app):
    with open(os.path.join(REPO, 'cmake', 'NSIS.template.in'), encoding='utf-8') as f:
        t = f.read()
    option = 'Section /o "Conqueror for Open' if 'Section /o "Conqueror for Open' in t else 'Section "Conqueror for Open'
    script = f'''Unicode true
!include LogicLib.nsh
!include Sections.nsh
!define APP "Conqueror"
!define UNINSTALLER "Uninstall Conqueror.exe"
Name "part"
OutFile "part.exe"
RequestExecutionLevel user
AutoCloseWindow true
InstallDir "{app}"
Page instfiles
Var DialogsWereOn
Var PickerWasOn
{part(t, 'Function DialogsAreOn', 'FunctionEnd')}
Section "app"
{part(t, '  Call DialogsAreOn', '  ClearErrors')}
  Delete "$INSTDIR\\picker.enabled"
SectionEnd
{part(t, option, 'Function PreselectDialogs')[:-len('Function PreselectDialogs')]}
{part(t, 'Function PreselectDialogs', 'FunctionEnd')}
Function .onInit
  Call PreselectDialogs
  ReadEnvStr $0 PICK        ; the test in the place of the user on the page of the options
  ${{If}} $0 == "tick"
    !insertmacro SelectSection ${{SecPicker}}
  ${{ElseIf}} $0 == "clear"
    !insertmacro UnselectSection ${{SecPicker}}
  ${{EndIf}}
FunctionEnd
'''
    with open(os.path.join(folder, 'part.nsi'), 'w', encoding='utf-8') as f:
        f.write(script)
    r = subprocess.run([MAKENSIS, '/V2', '/WX', 'part.nsi'], cwd=folder, capture_output=True, text=True)
    if r.returncode:
        sys.exit(r.stdout + r.stderr)
    return os.path.join(folder, 'part.exe')


def main():
    source = os.path.abspath(sys.argv[1])
    if exists(KEY + r'\Saved') or server():
        sys.exit('The setting is on for this user. Turn it off first.')
    try:
        with winreg.OpenKey(USER, KEY + r'\Apps') as k:
            if winreg.QueryInfoKey(k)[1]:
                sys.exit('This user has a list of apps that keep the Windows dialogs. This test would remove it.')
    except OSError:
        pass
    had_key, had_run = exists(KEY), sign_in()
    root = tempfile.mkdtemp(prefix='cq-setup-')
    app = os.path.join(root, 'app')
    os.mkdir(app)
    for name in os.listdir(source):
        if name == 'ConquerorOpen.exe' or name.startswith('ConquerorDialog') and name.endswith('.dll'):
            shutil.copy(os.path.join(source, name), app)
    desk = f'cq-setup-{os.getpid()}'
    if not h.u32.CreateDesktopW(desk, None, None, 0, 0x10000000, None):
        raise OSError('no desktop')
    helper, bad = os.path.join(app, 'ConquerorOpen.exe'), 0

    def undo():
        subprocess.run([helper, '--undo-dialogs'])

    # what the user does; before the run: '' or 'new' (no Conqueror yet) or 'off' (the switch in Settings goes off); the page; the result
    cases = [('new install, the user changes nothing', 'new', 'page', '', True),
             ('silent update keeps it', '', 'silent', '', True),
             ('the user turns it off in Settings, then updates', 'off', 'page', '', False),
             ('silent update stays off', '', 'silent', '', False),
             ('the user ticks the option', '', 'page', 'tick', True),
             ('the user clears the option', '', 'page', 'clear', False),
             ('the next update remembers that', '', 'page', '', False),
             ('new install, the user clears the option', 'new', 'page', 'clear', False),
             ('the next update remembers that too', '', 'page', '', False),
             ('silent new install: nobody saw the option', 'new', 'silent', '', False),
             ('a later update with the page stays off', '', 'page', '', False),
             ('the user ticks the option again', '', 'page', 'tick', True)]
    try:
        setup = make(root, app)
        for title, before, how, pick, want in cases:
            if before:
                undo()
            installed = os.path.join(app, 'Uninstall Conqueror.exe')   # setup knows an update by this file
            own = os.path.join(app, 'picker.enabled')
            if before == 'new':
                forget()
                for f in (installed, own):
                    if os.path.exists(f):
                        os.remove(f)
            had_own, had_on = os.path.exists(own), exists(KEY + r'\Saved')
            if how == 'silent':
                code = subprocess.run([setup, '/S'], env={**os.environ, 'PICK': pick}, timeout=30).returncode
            else:
                code, _ = h.run(setup, [], {'PICK': pick}, desk, 30)
            dll, marker = server(), os.path.exists(os.path.join(app, 'picker.enabled'))
            open(installed, 'w').close()
            keeps = had_own and not had_on   # only the other apps were off: the picker of Conqueror itself stays
            on = bool(dll) and dll.lower().startswith(app.lower()) and exists(KEY + r'\Saved') and marker
            off = not dll and not exists(KEY + r'\Saved') and marker == keeps
            started = app.lower() in sign_in().lower()   # the user has no other option of the helper here, or the value stays
            ok = code == 0 and (on and started if want else off and (had_run or not started))
            bad += not ok
            print('ok  ' if ok else 'FAIL', title, '' if ok else f': exit {code}, server {dll}, picker.enabled {marker}')
    finally:
        undo()
        forget()
        sign_in(had_run)
        if had_key:
            winreg.CloseKey(winreg.CreateKey(USER, KEY))
        shutil.rmtree(root, ignore_errors=True)
    if exists(KEY + r'\Saved') or server():
        bad += 1
        print('FAIL the setting stays on')
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
