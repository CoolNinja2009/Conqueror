"""Tests the code editor (:coder) in the real app, hidden: no window, sound or mouse is on the desktop.

    python tools/test_editor.py <build folder> [name ...] [--shots <folder>] [--keep]

Each case has its own folder with made-up files and its own state folder. A case has one or more runs of the app: a script of "bare test"
(docs/notes/testing.md), and then a check of the files on the disk. "kill" ends the app in the middle of its script, as a crash does.
--shots copies the pictures of the scripts to a folder. --keep leaves the folders of the cases that failed.
"""
import os, shutil, subprocess, sys, tempfile, time
from concurrent.futures import ThreadPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
CASES = {}


def program(build, name):
    for folder in ('bin/Release', 'bin', 'bin/Debug'):
        for end in ('.exe', ''):
            p = os.path.join(build, folder, name + end)
            if os.path.isfile(p):
                return os.path.abspath(p)
    sys.exit(f'{name} is not in {build}. Build the target Conqueror first.')


class Case:
    """The folder of one case, and the runs of the app in it."""

    def __init__(self, name, build, shots):
        self.name, self.build, self.shots = name, build, shots
        self.root = tempfile.mkdtemp(prefix='conqueror-editor-')
        self.dir = os.path.join(self.root, 'files')
        self.state = os.path.join(self.root, 'state')
        self.env = {}
        os.makedirs(self.dir)
        os.makedirs(self.state)
        self.log = []

    def path(self, name):
        return os.path.join(self.dir, *name.split('/'))

    def write(self, name, data):
        p = self.path(name)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, 'wb') as f:
            f.write(data if isinstance(data, bytes) else data.encode('utf-8'))

    def read(self, name):
        with open(self.path(name), 'rb') as f:
            return f.read()

    def same(self, name, data):
        data = data if isinstance(data, bytes) else data.encode('utf-8')
        got = self.read(name) if os.path.exists(self.path(name)) else None
        if got != data:
            raise AssertionError(f'{name} has {got!r}, not {data!r}')

    def run(self, script, kill=None):
        """Runs a script. kill: a function that tells when the app gets killed; the script must wait at that time."""
        p = os.path.join(self.root, f'run{len(self.log)}.test')
        with open(p, 'w', encoding='utf-8', newline='\n') as f:
            f.write(script)
        env = {k: v for k, v in os.environ.items() if not k.startswith('CONQUEROR_STATE')}
        env.update(CONQUEROR_STATE_DIR=self.state, **self.env)
        cmd = [program(self.build, 'bare'), 'test', program(self.build, 'Conqueror'), p, '--timeout', '55', '--size', '1200x800', '--', self.dir]
        r = subprocess.Popen(cmd, cwd=self.root, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        if kill:
            end = time.time() + 40
            while time.time() < end and r.poll() is None and not kill():
                time.sleep(0.02)
            if r.poll() is not None:
                raise AssertionError('the app ended before the kill:\n' + r.stdout.read().decode('utf-8', 'replace'))
            if os.name == 'nt':
                subprocess.run(['taskkill', '/F', '/T', '/PID', str(r.pid)], capture_output=True)
            r.kill()
        text = r.communicate()[0].decode('utf-8', 'replace')
        self.log.append(text)
        if self.shots:
            for f in os.listdir(self.root):
                if f.endswith('.png'):
                    shutil.move(os.path.join(self.root, f), os.path.join(self.shots, f'{self.name}-{f}'))
        if not kill and r.returncode:
            raise AssertionError(text.strip())
        return text

    def copies(self):
        d = os.path.join(self.state, 'recover')
        return [f for f in os.listdir(d) if f.endswith('.cqr')] if os.path.isdir(d) else []


def case(f):
    CASES[f.__name__.replace('_', '-')] = f
    return f


# In the editor, Ctrl+L selects a line: the address bar needs the tab of the folder first.
LINE = 'click tab "files"\nkey shortcut+l\n'
OPEN = LINE + 'type ":coder {0}"\nkey enter\nexpect tab "{0}"\n'


# ---- crash recovery ----

@case
def recover_after_a_kill(c):
    """Two documents with changes and a new document come back after a kill. The files do not change before a save."""
    c.write('a.txt', 'one\r\ntwo\r\n')
    c.write('b.c', '\ufeffint b;\n')
    c.write('clean.txt', 'clean')
    c.run(OPEN.format('clean.txt') + OPEN.format('a.txt') + 'type "UNSAVED A "\n' + OPEN.format('b.c') + 'type "UNSAVED B "\n'
          'key shortcut+n\nexpect tab "Untitled 1"\ntype "new text"\nwait 3\nexpect tab "Untitled 1, has changes"\n' + 'wait 3600\n' * 5000,
          kill=lambda: len(c.copies()) == 3)
    c.same('a.txt', 'one\r\ntwo\r\n')
    c.same('b.c', '\ufeffint b;\n')
    assert len(c.copies()) == 3, c.copies()
    c.run('expect text "Unsaved text of 3 documents is back in the editor."\nkey shortcut+l\ntype ":coder"\nkey enter\n'
          'expect tab "a.txt, has changes"\nexpect tab "b.c, has changes"\nexpect tab "Untitled 1, has changes"\n'
          'expect tab "clean.txt" absent\nshot "back.png"\nwait 6\n'
          'click tab "a.txt, has changes"\nkey shortcut+s\nexpect tab "a.txt"\n'
          'click tab "b.c, has changes"\nkey shortcut+z\nexpect tab "b.c"\nwait 2\n')
    c.same('a.txt', 'UNSAVED A one\r\ntwo\r\n')
    c.same('b.c', '\ufeffint b;\n')
    assert len(c.copies()) == 1, c.copies()        # the new document, which nobody saved
    c.run('expect text "Unsaved text of 1 document is back in the editor."\n')


@case
def recover_changed_and_gone_files(c):
    """The file changed or went after the crash: the change bar and the deleted bar show, and no text is lost."""
    c.write('a.txt', 'one\n')
    c.write('gone.txt', 'here\n')
    c.write('bin.txt', 'text\n')
    c.run(OPEN.format('a.txt') + 'type "MINE "\n' + OPEN.format('gone.txt') + 'type "MINE "\n' + OPEN.format('bin.txt') + 'type "MINE "\nwait 3\n')
    assert len(c.copies()) == 3, c.copies()
    c.write('a.txt', 'other\n')
    c.write('bin.txt', b'\0\0\0\1binary')
    os.remove(c.path('gone.txt'))
    c.run('expect text "Unsaved text of 3 documents is back in the editor."\nkey shortcut+l\ntype ":coder"\nkey enter\nwait 6\n'
          'click tab "a.txt, has changes"\nexpect button "Keep my changes"\n'
          'click tab "gone.txt, has changes"\nexpect button "Save again"\nclick button "Save again"\nexpect tab "gone.txt"\n'
          'click tab "bin.txt, has changes"\nkey shortcut+s\nexpect dialog "Save \\"bin.txt\\" as"\nclick button "Cancel"\nwait 2\n')
    c.same('a.txt', 'other\n')
    c.same('bin.txt', b'\0\0\0\1binary')
    c.same('gone.txt', 'MINE here\n')


@case
def do_not_save(c):
    """"Don't save" removes the copy, for a document and for the window."""
    c.write('a.txt', 'one\n')
    c.write('b.txt', 'two\n')
    c.run(OPEN.format('a.txt') + 'type "x"\n' + OPEN.format('b.txt') + 'type "y"\nwait 3\nkey shortcut+w\n'
          'click button "Don\'t save"\nexpect tab "b.txt, has changes" gone\nwait 1\nclose\nclick button "Don\'t save"\nexpect exit\n')
    assert c.copies() == [], c.copies()
    c.same('a.txt', 'one\n')
    c.run('wait 1\nexpect tab "a.txt" absent\n')


# ---- new document, Save as, Save all ----

@case
def new_and_save_as(c):
    c.write('there.txt', 'old\n')
    c.write('sub/x.txt', '')
    c.run('key shortcut+l\ntype ":coder new"\nkey enter\nexpect tab "Untitled 1"\ntype "int main(void) { return 0; }"\nkey enter\nkey shortcut+s\n'
          'expect dialog "Save \\"Untitled 1\\" as"\nshot "save-as.png"\nkey shortcut+a\ntype "there.txt"\nkey enter\n'
          'expect text "\\"there.txt\\" is already in this folder. Replace it?"\nshot "replace.png"\n'
          'key shortcut+a\ntype "sub"\nkey enter\nexpect text "\\"sub\\" is a folder. Add a file name."\n'
          'key shortcut+a\ntype "none/x.c"\nkey enter\nexpect text "That folder doesn\'t exist."\n'
          'key shortcut+a\ntype "main.c"\nkey enter\nexpect tab "main.c"\nexpect text contains "C" absent\n'
          .replace('expect text contains "C" absent\n', '') +
          'key shortcut+shift+s\nkey shortcut+a\ntype "there.txt"\nkey enter\nclick button "Replace"\nexpect tab "there.txt"\n')
    eol = '\r\n' if os.name == 'nt' else '\n'
    c.same('main.c', 'int main(void) { return 0; }' + eol)
    c.same('there.txt', 'int main(void) { return 0; }' + eol)


@case
def save_as_keeps_the_format(c):
    """UTF-16 with a BOM and mixed line endings stay as they are in the new file, and the old file stays."""
    old = '\ufeffone\r\ntwo\nthree\r\n'.encode('utf-16-le')
    c.write('w.txt', old)
    c.run(OPEN.format('w.txt') + 'type "X"\n' + LINE + 'type ":coder save-as copy.txt"\nkey enter\nexpect tab "copy.txt"\n'
          'expect tab "w.txt, has changes" gone\n')
    c.same('w.txt', old)
    c.same('copy.txt', '\ufeffXone\r\ntwo\nthree\r\n'.encode('utf-16-le'))


@case
def save_all(c):
    c.write('a.txt', 'a')
    c.write('b.txt', 'b')
    c.run(OPEN.format('a.txt') + 'type "1"\n' + OPEN.format('b.txt') + 'type "2"\nkey shortcut+n\ntype "3"\n' + LINE + 'type ":coder save-all"\nkey enter\n'
          'expect dialog "Save \\"Untitled 1\\" as"\nkey shortcut+a\ntype "c.txt"\nkey enter\nexpect tab "c.txt"\nexpect tab "a.txt"\nexpect tab "b.txt"\n')
    c.same('a.txt', '1a')
    c.same('b.txt', '2b')
    c.same('c.txt', '3')


# ---- the completion list ----

@case
def complete_words(c):
    """The list opens while the user types and with Ctrl+Space. Tab takes a row, Enter stays a new line, Escape closes."""
    c.write('a.c', 'int counter_first;\nint counter_second;\nvoid helper_function(void) {}\n\n')
    c.write('b.txt', 'only_in_b\n')
    c.run(OPEN.format('b.txt') + OPEN.format('a.c') + 'key shortcut+end\n'
          'type "co"\nexpect list "Completions"\nshot "list.png"\nkey tab\nexpect list "Completions" gone\ntype ";"\nkey enter\n'
          'type "he"\nexpect list-item "helper_function"\nkey enter\nexpect list "Completions" gone\n'            # Enter: a new line
          'type "co"\nexpect list "Completions"\nkey down\nkey enter\nkey enter\n'                     # the arrows: Enter takes the row
          'type "// co"\nexpect list "Completions" absent\nkey enter\n'                                       # no list in a comment
          'type "hf"\nkey shortcut+space\nexpect list-item "helper_function"\nkey escape\nexpect list "Completions" gone\ntype "x"\nkey enter\n'
          'type "on"\nkey shortcut+space\nexpect list-item "only_in_b"\nkey enter\nkey shortcut+s\nexpect tab "a.c"\n')
    c.same('a.c', 'int counter_first;\nint counter_second;\nvoid helper_function(void) {}\n\ncounter_first;\nhe\ncounter_second\n// co\nhfx\nonly_in_b')


def main():
    args = sys.argv[1:]
    shots, keep = None, '--keep' in args
    if keep:
        args.remove('--keep')
    if '--shots' in args:
        i = args.index('--shots')
        shots = os.path.abspath(args[i + 1])
        os.makedirs(shots, exist_ok=True)
        del args[i:i + 2]
    if not args:
        sys.exit(__doc__)
    build, names = args[0], args[1:] or list(CASES)

    def one(name):
        c = Case(name, build, shots)
        try:
            CASES[name](c)
            bad = None
        except Exception as e:
            bad = f'{type(e).__name__}: {e}'
        if bad and keep:
            bad += f'\n  folder: {c.root}'
        else:
            shutil.rmtree(c.root, ignore_errors=True)
        return name, bad

    failed = 0
    with ThreadPoolExecutor(4) as pool:
        for name, bad in pool.map(one, names):
            print(('FAILED  ' if bad else 'passed  ') + name)
            if bad:
                print(bad)
                failed += 1
    print(f'{len(names) - failed} of {len(names)} passed')
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
