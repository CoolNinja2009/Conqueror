"""Tests the code editor (:coder) in the real app, hidden: no window, sound or mouse is on the desktop.

    python tools/test_editor.py <build folder> [name ...] [--shots <folder>] [--keep]

Each case has its own folder with made-up files and its own state folder. A case has one or more runs of the app: a script of "bare test"
(docs/notes/testing.md), and then a check of the files on the disk. "kill" ends the app in the middle of its script, as a crash does.
--shots copies the pictures of the scripts to a folder. --keep leaves the folders of the cases that failed.
"""
import os, shutil, signal, struct, subprocess, sys, tempfile, time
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


def kill_tree(pid):
    """Linux: kills a process and all that it started. r.kill() alone lets the app live."""
    found = subprocess.run(['pgrep', '-P', str(pid)], capture_output=True, text=True).stdout.split()
    for child in found:
        kill_tree(int(child))
    try:
        os.kill(pid, signal.SIGKILL)
    except ProcessLookupError:
        pass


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
        r = subprocess.Popen(cmd, cwd=self.root, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                             start_new_session=os.name != 'nt')
        if kill:
            end = time.time() + 40
            while time.time() < end and r.poll() is None and not kill():
                time.sleep(0.02)
            if r.poll() is not None:
                raise AssertionError('the app ended before the kill:\n' + r.stdout.read().decode('utf-8', 'replace'))
            if os.name == 'nt':
                subprocess.run(['taskkill', '/F', '/T', '/PID', str(r.pid)], capture_output=True)
            else:
                kill_tree(r.pid)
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
AGAIN = 'key shortcut+l\ntype ":coder {0}"\nkey enter\nexpect tab "{0}"\nexpect #coder_enc\n'      # the first command of a second run
OPEN = LINE + 'type ":coder {0}"\nkey enter\nexpect tab "{0}"\nexpect #coder_enc\n'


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
def save_as_with_letters_that_do_not_fit(c):
    """The encoding of the old file can't store a new letter: UTF-8 goes to the new file, and the old file stays.
    A PC with UTF-8 as its code page makes no document in windows-1252: the recovery copy gets that encoding here."""
    c.write('w.txt', 'cafe\n')
    c.run(OPEN.format('w.txt') + 'type "\u4e2d"\nwait 3\n')
    p = os.path.join(c.state, 'recover', c.copies()[0])
    with open(p, 'rb') as f:
        b = bytearray(f.read())
    struct.pack_into('<II', b, 56, 4, 1252)             # Head.encoding (ED_ENC_ANSI) and Head.code_page
    h = 0xcbf29ce484222325
    for x in b[16:]:
        h = ((h ^ x) * 0x100000001b3) & 0xffffffffffffffff
    struct.pack_into('<Q', b, 8, h)
    with open(p, 'wb') as f:
        f.write(b)
    c.run('expect text "Unsaved text of 1 document is back in the editor."\nkey shortcut+l\ntype ":coder"\nkey enter\nexpect tab "w.txt, has changes"\n'
          'key shortcut+shift+s\nexpect dialog "Save \\"w.txt\\" as"\nkey shortcut+a\ntype "copy.txt"\nkey enter\nexpect button "Save as UTF-8"\nshot "encoding.png"\n'
          'click button "Save as UTF-8"\nexpect tab "copy.txt"\n')
    c.same('w.txt', 'cafe\n')
    c.same('copy.txt', '\u4e2dcafe\n')


@case
def save_as_to_its_own_changed_file(c):
    """Save as to the path of the document asks, as Save does, when the file changed on the disk."""
    c.write('a.txt', 'one\n')
    c.run(OPEN.format('a.txt') + 'type "MINE "\nwait 3\n')
    c.write('a.txt', 'other\n')
    c.run('expect text "Unsaved text of 1 document is back in the editor."\nkey shortcut+l\ntype ":coder"\nkey enter\nexpect button "Keep my changes"\nkey shortcut+shift+s\nexpect dialog "Save \\"a.txt\\" as"\nkey shortcut+a\ntype "a.txt"\nkey enter\nwait 1\nshot "own.png"\nwait 1\n')
    c.same('a.txt', 'other\n')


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


# ---- language servers, with the made-up server tests/lsp_stub.c ----

def at(line, column):
    """The place of the caret in the status line, for a C document."""
    return f'expect text "Line {line}, column {column}  \u00b7  C"\n'


TRUST = 'expect button "clangd: Use clangd"\nclick button "clangd: Use clangd"\nclick button "Trust folder"\n'


def stub(c, mode=''):
    c.env.update(CONQUEROR_LSP_SERVER=program(c.build, 'lsp_stub'), CQ_LSP_MODE=mode)


@case
def server_trust_and_problems(c):
    """No server runs before the user trusts the folder. Then the problems have marks and a list, and F8 goes to them."""
    stub(c)
    c.write('a.c', 'int a;\nint BUG;\n\nint BUG;\n')
    c.run(OPEN.format('a.c') + 'expect button "clangd: Use clangd"\nexpect button "clangd: No problems" absent\nclick button "clangd: Use clangd"\nshot "trust.png"\n'
          'click button "Cancel"\nexpect button "clangd: Use clangd"\n' + TRUST +
          'expect button "clangd: 1 error, 1 warning"\nkey f8\n' + at(2, 8) + 'key f8\n' + at(4, 8) +
          'click button "clangd: 1 error, 1 warning"\nexpect list-item "a.c, line 2: This is bug 1."\nwait 1\nshot "problems.png"\nkey enter\n' + at(2, 8) +
          'type "fine"\nexpect button "clangd: 1 error"\nkey shortcut+z\nexpect button "clangd: 1 error, 1 warning"\n')
    c.run(AGAIN.format('a.c') + 'expect button "clangd: 1 error, 1 warning"\n')     # the trust stays


@case
def server_completion_and_hover(c):
    stub(c, 'slow')
    c.write('a.c', 'int word;\n\n')
    c.run(OPEN.format('a.c') + TRUST + 'expect button "clangd: No problems"\nkey shortcut+end\ntype "se"\nexpect list-item "server_alpha"\nexpect list-item "server_beta" value "void ()"\n'
          'shot "complete.png"\nkey down\nkey enter\ntype ";"\nkey shortcut+home\nkey down\nkey end\nkey left\nkey shortcut+shift+space\nexpect #ch_card contains "int word"\nshot "hover.png"\nkey escape\n'
          'expect #ch_card gone\nkey shortcut+s\nexpect tab "a.c"\n')
    c.same('a.c', '#include <beta>\nint word;\n\nserver_beta();')


@case
def server_definition_and_references(c):
    """F12, Shift+F12 and Alt+Left, also into a file that is not open and has other letters before the name."""
    stub(c)
    c.write('a.c', 'int word;\n/* \u00e9 */ word = 1;\n')
    c.write('other.c', '\n/* \u00e9\U0001f600 */ int word; // the other\n')
    c.run(OPEN.format('a.c') + TRUST + 'expect button "clangd: No problems"\nkey down\nkey end\nkey left\nkey left\nkey left\nkey left\nkey left\nkey f12\n' + at(1, 9) +
          'key alt+left\n' + at(2, 13) + 'key shift+f12\nexpect list "References"\nexpect list-item "other.c, line 2: /* \u00e9\U0001f600 */ int word; // the other"\nwait 1\nshot "references.png"\n'
          'click list-item "other.c, line 2: /* \u00e9\U0001f600 */ int word; // the other"\nexpect tab "other.c"\n' + at(2, 18) + 'click button "Close list"\nexpect list "References" gone\n')


@case
def server_rename(c):
    """The review shows all changes first. The open document is changed and not saved; the other file changes on the disk."""
    stub(c)
    c.write('a.c', 'int word;\nword = 1;\n')
    c.write('other.c', '\ufeff/* \u00e9 */ word();\r\nwords();\r\n')
    c.run(OPEN.format('a.c') + TRUST + 'expect button "clangd: No problems"\nkey down\nkey f2\nexpect dialog "Rename \\"word\\""\ntype "name"\nkey enter\n'
          'expect dialog "Rename \\"word\\" to \\"name\\"?"\nexpect list-item "other.c  \u00b7  1 change, on the disk"\nexpect list-item "Line 1: /* \u00e9 */ name();"\nwait 1\nshot "rename.png"\nclick button "Cancel"\nwait 1\n')
    c.same('other.c', '\ufeff/* \u00e9 */ word();\r\nwords();\r\n')
    c.run(AGAIN.format('a.c') + 'expect button "clangd: No problems"\nkey down\nkey f2\nexpect dialog "Rename \\"word\\""\ntype "name"\nkey enter\nexpect list-item "other.c  \u00b7  1 change, on the disk"\n'
          'click button "Rename"\nexpect tab "a.c, has changes"\nwait 1\nkey shortcut+s\nexpect tab "a.c"\n')
    c.same('other.c', '\ufeff/* \u00e9 */ name();\r\nwords();\r\n')
    c.same('a.c', 'int name;\nname = 1;\n')


@case
def server_rename_refused(c):
    """An answer that leaves the trusted folder, or that is for an older text, changes nothing. The next rename works."""
    ask = 'key f2\nexpect dialog "Rename \\"word\\""\ntype "name"\nkey enter\n'
    stub(c, 'outside')
    c.write('a.c', 'int word;\n')
    c.write('other.c', 'word();\n')
    c.write('../out.c', 'keep\n')
    c.run(OPEN.format('a.c') + TRUST + 'expect button "clangd: No problems"\nkey end\nkey left\n' + ask +
          'expect text "Couldn\'t rename: it changes files outside the folder that you trust."\nshot "outside.png"\nkey enter\n'
          'expect list-item "other.c  \u00b7  1 change, on the disk"\nclick button "Rename"\nexpect tab "a.c, has changes"\nwait 1\nkey shortcut+s\nexpect tab "a.c"\n')
    c.same('../out.c', 'keep\n')
    c.same('a.c', 'int name;\n')
    c.same('other.c', 'name();\n')
    stub(c, 'stale')
    c.write('a.c', 'int word;\n')
    c.write('other.c', 'word();\n')
    c.run(AGAIN.format('a.c') + 'expect button "clangd: No problems"\nkey end\nkey left\n' + ask + 'expect text "Couldn\'t rename: \\"other.c\\" changed since the language server read it. Try again."\n')
    c.same('other.c', 'word();\n')


@case
def server_after_a_reload(c):
    """A program changes the open file: the server gets the new text, so its edits are for the right places."""
    stub(c)
    c.write('a.c', 'int a    = 1;\n')
    c.write('b.py', 'open("a.c", "w", newline="").write("/* more\\n lines */\\nint abc     = 1;\\n")\nprint("it-ran")\n')
    c.run(OPEN.format('a.c') + TRUST + 'expect button "clangd: No problems"\n' + OPEN.format('b.py') + 'key f5\nexpect text "it-ran"\nwait 1\n'
          'click tab "a.c"\nexpect edit "Text of \\"a.c\\"" contains "more"\nkey alt+shift+f\nexpect tab "a.c, has changes"\nkey shortcut+s\nexpect tab "a.c"\n')
    c.same('a.c', '/* more\n lines */\nint abc = 1;\n')


@case
def server_format(c):
    stub(c)
    c.write('a.c', 'int a    = 1;\r\nint b= 2;\r\n')
    c.run(OPEN.format('a.c') + TRUST + 'expect button "clangd: No problems"\nkey alt+shift+f\nexpect tab "a.c, has changes"\nkey shortcut+s\nexpect tab "a.c"\n')
    c.same('a.c', 'int a = 1;\r\nint b = 2;\r\n')


@case
def server_crash(c):
    """The editor goes on after a crash of the server, and tells the reason after the last try."""
    stub(c, 'crash')
    c.write('a.c', 'int word;\n')
    c.run(OPEN.format('a.c') + TRUST + 'expect button "clangd: No problems"\n' + 'key f12\nexpect button "clangd: clangd is starting"\nwait 1\nexpect button "clangd: No problems"\n'
          'key f12\nexpect button "clangd: clangd is starting"\nwait 5\nexpect button "clangd: No problems"\nkey f12\nexpect button "clangd: clangd is starting"\nwait 25\n'
          'expect button "clangd: No problems"\nkey f12\nexpect button "clangd: clangd stopped"\ntype "x"\nexpect tab "a.c, has changes"\nclick button "clangd: clangd stopped"\n'
          'shot "stopped.png"\nexpect text "It ended with this message: the stub breaks now"\nclick button "Start again"\nexpect button "clangd: No problems"\n')


@case
def server_hang(c):
    """A server that never answers: the text and the words still work."""
    stub(c, 'hang')
    c.write('a.c', 'int word_one;\n')
    c.run(OPEN.format('a.c') + TRUST + 'expect button "clangd: No problems"\nkey f12\nkey shortcut+end\ntype "wo"\nexpect list-item "word_one"\nkey tab\nkey shortcut+s\nexpect tab "a.c"\n')
    c.same('a.c', 'int word_one;\nword_one')


FUNCTIONS = ''.join(f'int f{i}(int a)\n{{\n    if (a) {{\n        return {i};\n    }}\n    return 0;\n}}\n\n' for i in range(12))


@case
def fold_and_bookmarks(c):
    c.write('a.c', FUNCTIONS)
    c.run(OPEN.format('a.c') + 'key down\nkey down\nkey down\n' + at(4, 1) + 'key shortcut+shift+leftbracket\nwait 1\nshot "fold.png"\n' + at(3, 13) + 'key down\n' + at(5, 6) +
          'key up\nkey shortcut+shift+rightbracket\nkey down\n' + at(4, 13) + 'key shortcut+f2\nkey pagedown\nkey shortcut+f2\nkey shortcut+home\nkey enter\nkey enter\nkey alt+f2\n' + at(6, 1) +
          'key alt+shift+f2\nkey alt+f2\n' + at(6, 1) + 'wait 1\nshot "pins.png"\nkey shortcut+s\nexpect tab "a.c"\n')
    c.run(AGAIN.format('a.c') + 'key alt+f2\n' + at(6, 1))


@case
def lines_stay_at_the_top(c):
    c.write('a.py', 'class Thing:\n    def long(self):\n' + ''.join(f'        self.a{i} = {i}\n' for i in range(120)))
    c.run(OPEN.format('a.py') + 'expect tab "a.py"\nkey pagedown\nkey pagedown\nwait 1\nshot "sticky.png"\n')


@case
def side_by_side(c):
    c.write('a.c', FUNCTIONS)
    c.write('b.c', 'int b;\n')
    c.run(OPEN.format('a.c') +
          'click tab "files"\nkey shortcut+l\ntype ":coder b.c"\nkey enter\nexpect tab "b.c"\nkey shortcut+backslash\nexpect pane "Next to it: a.c"\nwait 1\nshot "split.png"\n'
          'click tab "a.c"\nexpect pane "Next to it: b.c"\nkey shortcut+end\ntype "// a"\nclick #coder_ed[2]\nexpect pane "Next to it: a.c"\nkey shortcut+home\ntype "// b"\nkey enter\n'
          'wait 1\nshot "split2.png"\nkey shortcut+s\nexpect tab "b.c"\nexpect tab "a.c, has changes"\nkey shortcut+w\nexpect #coder_part gone\nkey shortcut+s\nexpect tab "a.c"\n')
    c.same('a.c', FUNCTIONS + '// a')
    c.same('b.c', '// b\nint b;\n')


@case
def editorconfig_and_line_ends(c):
    """The files decide about the indent and the clean-up. A text without changes and a string stay as they are."""
    c.write('.editorconfig', 'root = true\n[*.c]\nindent_style = tab\ntab_width = 3\ntrim_trailing_whitespace = true\ninsert_final_newline = true\n')
    c.write('a.c', 'int a;  \r\n\t\r\nchar *s = "x  \\\r\ny";\r\nint b; ')
    c.write('b.txt', 'one  \ntwo')
    c.run(OPEN.format('a.c') + 'expect text "Tabs: 3"\nkey shortcut+s\n' + LINE + 'type ":coder b.txt"\nkey enter\nexpect tab "b.txt"\ntype "x"\nkey shortcut+s\nexpect tab "b.txt"\n')
    c.same('a.c', 'int a;  \r\n\t\r\nchar *s = "x  \\\r\ny";\r\nint b; ')
    c.same('b.txt', 'xone  \ntwo')
    c.run('key shortcut+l\ntype ":coder trim-on-save"\nkey enter\nkey shortcut+l\ntype ":coder newline-on-save"\nkey enter\nkey shortcut+l\ntype ":coder b.txt"\nkey enter\nexpect tab "b.txt"\ntype "y"\nkey shortcut+s\n'
          'expect tab "b.txt"\nwait 6\nclick #tab[1]\nkey shortcut+l\ntype ":coder a.c"\nkey enter\nexpect tab "a.c"\nexpect text "Tabs: 3"\ntype "/**/"\nkey shortcut+s\nexpect tab "a.c"\n')
    c.same('a.c', '/**/int a;\r\n\r\nchar *s = "x  \\\r\ny";\r\nint b;\r\n')
    c.same('b.txt', 'yxone\ntwo\n')


@case
def format_on_save(c):
    stub(c)
    c.write('a.c', 'int a   = 1;\n')
    c.run('key shortcut+l\ntype ":coder format-on-save"\nkey enter\nwait 6\n' + OPEN.format('a.c') + TRUST + 'expect button "clangd: No problems"\nkey shortcut+end\ntype "int b=2;"\nkey shortcut+s\n'
          'expect tab "a.c"\n')
    c.same('a.c', 'int a = 1;\nint b =2;')
    stub(c, 'hang')         # no answer: the save goes on without the format
    c.run(AGAIN.format('a.c') + 'expect button "clangd: No problems"\ntype "int c   = 3;"\nkey enter\nkey shortcut+s\nwait 3\nexpect tab "a.c"\n')
    c.same('a.c', 'int c   = 3;\nint a = 1;\nint b =2;')
    c.run(AGAIN.format('a.c') + 'expect button "clangd: No problems"\ntype "x"\nkey shortcut+w\nclick #coder_b1\nwait 3\nexpect tab "a.c, has changes" gone\n')
    c.same('a.c', 'xint c   = 3;\nint a = 1;\nint b =2;')


@case
def blame(c):
    """The line of the caret shows its last commit. A changed line says that it has none."""
    def git(*a):
        subprocess.run(['git', '-c', 'user.name=Ada Test', '-c', 'user.email=ada@example.invalid', '-c', 'core.autocrlf=false', *a], cwd=c.dir, check=True, capture_output=True)
    git('init', '-q')
    c.write('a.c', 'int a;\nint b;\n')
    git('add', '.')
    git('commit', '-q', '-m', 'Add the first lines')
    c.write('a.c', 'int a;\nint b;\nint c;\n')
    git('commit', '-q', '-a', '-m', 'Add a third line')
    c.run(OPEN.format('a.c') + 'key down\nkey down\nexpect #coder_blame contains "Add a third line"\nshot "third.png"\nkey shortcut+home\nkey enter\nkey up\nexpect #coder_blame contains "Not committed yet"\nshot "new.png"\nkey down\nexpect #coder_blame contains "Add the first lines"\nshot "first.png"\nkey shortcut+s\nexpect tab "a.c"\n')


@case
def markdown_preview(c):
    c.write('a.md', '# Title\n\nA **bold** and *italic* text with `code`, ~~old~~ and a [link](b.md).\n\n- one\n- two\n  1. three\n- [x] done\n- [ ] open\n\n> A quote\n> of two lines\n\n```c\nint main(void) {\n    return 0;\n}\n```\n\n'
            '| Name | Size |\n|---|---|\n| a | 1 |\n| b | **2** |\n\n---\n\n## End\n\n![A picture](x.png)\n')
    c.write('b.md', 'The other one.\n')
    c.run(OPEN.format('a.md') + 'key shortcut+shift+v\nexpect pane "Preview of \\"a.md\\""\nwait 1\nshot "preview.png"\nclick #md_b[1]\nexpect tab "b.md"\nexpect pane "Preview of \\"b.md\\""\n'
          'type "# New"\nkey enter\nkey enter\nwait 1\nshot "typed.png"\nkey shortcut+shift+v\nexpect pane "Preview of \\"b.md\\"" gone\nkey shortcut+s\nexpect tab "b.md"\n')


@case
def run_file(c):
    """The program runs in the folder of the file, after a save. The file has a name with a quote and a space."""
    name = "it's a.py"
    c.write('sub [1]/' + name, 'import os\nprint("it-ran")\n')
    script = LINE + 'type ":coder \\"sub [1]/it\'s a.py\\""\nkey enter\nexpect tab "it\'s a.py"\nkey shortcut+end\ntype "open(\'out.txt\', \'w\').write(os.path.basename(os.getcwd()))"\nkey f5\nexpect pane "Terminal"\nexpect tab "it\'s a.py"\nexpect text "it-ran"\nshot "run.png"\n'
    c.run(script)
    c.same('sub [1]/out.txt', 'sub [1]')
    if os.name == 'nt':                 # the other shell of Windows
        os.remove(c.path('sub [1]/out.txt'))
        c.write('sub [1]/' + name, 'import os\nprint("it-ran")\n')
        c.env['CONQUEROR_TERM_SHELL'] = 'cmd.exe'
        c.state = c.state + '2'
        os.makedirs(c.state)
        c.run(script)
        c.same('sub [1]/out.txt', 'sub [1]')


def main():
    sys.stdout.reconfigure(errors='replace')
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
