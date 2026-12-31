"""Tests what the setup program and its uninstaller do with ffmpeg and libmpv (docs/plans/m33-small-setup.md, section 6).

    python tools/test_setup_media.py [NSIS template]

Setup has no media tools. It keeps the ones that are there, and the uninstaller removes them. The script takes the parts between
"; media: begin" and "; media: end" of cmake/NSIS.template.in, makes a small setup program from them, and runs it in temporary folders.
It changes no registry entry and no installed Conqueror.
"""
import os, re, shutil, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor

from test_setup_dialogs import MAKENSIS, REPO, part


def main():
    with open(sys.argv[1] if len(sys.argv) > 1 else os.path.join(REPO, 'cmake', 'NSIS.template.in'), encoding='utf-8') as f:
        t = f.read()
    code = part(t, '; media: begin', '; media: end')
    app = part(t, 'Section "${APP}" SecApp', 'SectionEnd')
    end = part(t, 'Section "Uninstall"', 'SectionEnd')
    faults = []

    def check(ok, what):
        print(('ok    ' if ok else 'FAIL  ') + what)
        faults.append(what) if not ok else None

    check(app.index('!insertmacro MEDIA_KEEP') < app.index('/UPDATE _?='), 'setup moves the old tools before the old uninstaller runs')
    guard = re.search(r'\$\{If\} \$R5 != 1[^\n]*\n(?:(?!\$\{EndIf\}).*\n)*?\s*!insertmacro MEDIA_REMOVE_ALL', end)
    check(bool(guard) and end.count('MEDIA_REMOVE_ALL') == 1, 'an update does not remove the tools')
    check('--get-media' in t[t.index('Section /o "Desktop shortcut"'):], 'setup starts the download after all options')

    root = tempfile.mkdtemp(prefix='cq-media-')
    with open(os.path.join(root, 'media.nsi'), 'w', encoding='utf-8') as f:
        f.write(f'''Unicode true
!include LogicLib.nsh
!define APP "Conqueror"
Name "media"
OutFile "media.exe"
RequestExecutionLevel user
SilentInstall silent
InstallDir "$TEMP"
{code.replace('$LOCALAPPDATA', r'$INSTDIR\..\local')}
Section
  ReadEnvStr $INSTDIR CQ_APP
  ReadEnvStr $9 CQ_DO
  ${{If}} $9 == "keep"
    !insertmacro MEDIA_KEEP
  ${{ElseIf}} $9 == "player"
    !insertmacro MEDIA_REMOVE mpv
  ${{Else}}
    !insertmacro MEDIA_REMOVE_ALL
  ${{EndIf}}
SectionEnd
''')
    r = subprocess.run([MAKENSIS, '/V2', '/WX', 'media.nsi'], cwd=root, capture_output=True, text=True)
    if r.returncode:
        sys.exit(r.stdout + r.stderr)
    NEW = {'app/ffmpeg/ffmpeg.exe': 'x', 'app/ffmpeg/avcodec-99.dll': 'x', 'app/ffmpeg/licenses/SOURCE.txt': 'x',
           'app/ffmpeg/package.txt': '0' * 64 + '\r\nffmpeg.exe\r\navcodec-99.dll\r\n', 'app/mpv/libmpv-2.dll': 'x', 'app/mpv/package.txt': '1' * 64 + '\r\nlibmpv-2.dll\r\n'}
    KEEP = {'app/Conqueror.exe': 'x', 'app/secret.txt': 'x', 'local/Conqueror/state.db': 'x'}
    cases = [
        ('1.0.5: the three files move', 'keep', {'app/ffmpeg.exe': 'a', 'app/ffprobe.exe': 'b', 'app/libmpv-2.dll': 'c', **KEEP},
         {'app/ffmpeg/ffmpeg.exe': 'a', 'app/ffmpeg/ffprobe.exe': 'b', 'app/mpv/libmpv-2.dll': 'c', **KEEP}),
        ('a new install: no empty folder', 'keep', KEEP, KEEP),
        ('a later update changes nothing', 'keep', {**NEW, **KEEP}, {**NEW, **KEEP}),
        ('tools in both places: the folder wins', 'keep', {**NEW, 'app/ffmpeg.exe': 'old', **KEEP}, {**NEW, 'app/ffmpeg.exe': 'old', **KEEP}),
        ('uninstall', 'all', {**NEW, 'app/ffmpeg.new/ffmpeg.exe': 'x', 'app/mpv.old/libmpv-2.dll': 'x', 'app/mpv.old/package.txt': '2' * 64 + '\r\nlibmpv-2.dll\r\n',
                             'local/Conqueror/media/ffmpeg-1.7z.part': 'x', 'local/Conqueror/media/media.lock': '', **KEEP}, KEEP),
        ('uninstall keeps the files of the user', 'all', {**NEW, 'app/mpv/mpv.exe': 'mine', 'app/ffmpeg/my.txt': 'mine', **KEEP}, {'app/mpv/mpv.exe': 'mine', 'app/ffmpeg/my.txt': 'mine', **KEEP}),
        ('uninstall after 1.0.5 without a download', 'all', {'app/ffmpeg/ffmpeg.exe': 'a', 'app/ffmpeg/ffprobe.exe': 'b', 'app/mpv/libmpv-2.dll': 'c', **KEEP}, KEEP),
        ('a list with a path removes nothing outside', 'all', {**NEW, 'app/ffmpeg/package.txt': '0' * 64 + '\r\n..\\secret.txt\r\nffmpeg.exe\r\navcodec-99.dll\r\n', **KEEP}, KEEP),
        ('without the player: libmpv goes, ffmpeg stays', 'player', {**NEW, **KEEP}, {**{k: v for k, v in NEW.items() if '/mpv/' not in k}, **KEEP}),
    ]

    def run(job):
        n, (title, do, before, after) = job
        base = os.path.join(root, str(n))
        for name, text in before.items():
            path = os.path.join(base, *name.split('/'))
            os.makedirs(os.path.dirname(path), exist_ok=True)
            with open(path, 'w', newline='') as f:
                f.write(text)
        code = subprocess.run([os.path.join(root, 'media.exe'), '/S'], env=dict(os.environ, CQ_APP=os.path.join(base, 'app'), CQ_DO=do), timeout=60).returncode
        got, folders = {}, set()
        for d, dirs, files in os.walk(base):
            if not dirs and not files:
                folders.add(os.path.relpath(d, base))
            for name in files:
                with open(os.path.join(d, name), newline='') as f:
                    got[os.path.relpath(os.path.join(d, name), base).replace('\\', '/')] = f.read()
        wrong = sorted(k for k in set(got) | set(after) if got.get(k) != after.get(k)) + sorted(folders)
        return code == 0 and not wrong, title + (f': exit {code}, different: {wrong}' if code or wrong else '')

    with ThreadPoolExecutor(4) as pool:
        for ok, line in pool.map(run, enumerate(cases)):
            check(ok, line)
    shutil.rmtree(root, ignore_errors=True)
    print(f'{len(faults)} failed')
    return 1 if faults else 0


if __name__ == '__main__':
    sys.exit(main())
