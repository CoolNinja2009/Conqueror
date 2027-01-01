"""Runs scripts of "bare test" on Conqueror. No window, sound or mouse is on the desktop.

    python tools/test_hidden.py <build folder> [script.test ...]

Without scripts, all of tests/bare/ run. Each run gets a new folder with files (Alpha/inside.txt, Alpha/Nested, Empty, notes.txt,
second.txt, and the names in lines "# file: name" of the script), a new state folder and its own clipboard. The scripts run at the same time. The guide is docs/notes/testing.md, and the
commands of a script are in ../Bare/docs/TESTING.md. A line "# then: parts/name.test" starts Conqueror again after the script, without
a folder and with the same files and state, and runs that script: this is how a test examines a restart. Pictures of failures go to <build folder>/bare-test.
"""
import glob, os, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__))


def program(build, name):
    for folder in ('bin/Release', 'bin', 'bin/Debug'):
        for end in ('.exe', ''):
            p = os.path.join(build, folder, name + end)
            if os.path.isfile(p):
                return os.path.abspath(p)
    sys.exit(f'{name} is not in {build}. Build the target Conqueror first.')


def files(root):
    os.makedirs(os.path.join(root, 'Alpha', 'Nested'))
    os.makedirs(os.path.join(root, 'Empty'))
    for name in ('notes.txt', 'second.txt', 'Alpha/inside.txt'):
        with open(os.path.join(root, name), 'w') as f:
            f.write(name)


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    build = sys.argv[1]
    bare, app = program(build, 'bare'), program(build, 'Conqueror')
    scripts = [os.path.abspath(s) for s in sys.argv[2:]] or sorted(glob.glob(os.path.join(HERE, '..', 'tests', 'bare', '*.test')))
    if os.name != 'nt':                 # a script with the line "# Windows only" tests a screen that other systems do not have
        scripts = [s for s in scripts if '# Windows only' not in open(s, encoding='utf-8').read().splitlines()]
    env = {k: v for k, v in os.environ.items() if not k.startswith('CONQUEROR_STATE')}

    def run(script):
        with tempfile.TemporaryDirectory(prefix='conqueror-hidden-', ignore_cleanup_errors=True) as root:
            folder = os.path.join(root, 'files')
            files(folder)
            own, args, then = env, [folder], []
            for line in open(script, encoding='utf-8'):
                if line.startswith('# state: '):             # "name=text": a file in the state folder of this script
                    own = dict(own, CONQUEROR_STATE_DIR=os.path.join(root, 'state'))
                    os.makedirs(own['CONQUEROR_STATE_DIR'], exist_ok=True)
                    name, _, text = line[9:].strip().partition('=')
                    with open(os.path.join(root, 'state', name), 'w') as f:
                        f.write(text)
                if line.startswith('# env: '):               # "NAME=text": a variable for this script
                    name, _, text = line[7:].strip().partition('=')
                    own = dict(own, **{name: text})
                if line.startswith('# args: '):              # the command line in place of the folder, {files} is the folder
                    args = [a.replace('{files}', folder) for a in line[8:].split()]
                if line.startswith('# file: '):              # one more file for this script
                    open(os.path.join(folder, line[8:].strip()), 'w').close()
                if line.startswith('# then: '):
                    then.append(os.path.join(os.path.dirname(script), line[8:].strip()))
            if then and 'CONQUEROR_STATE_DIR' not in own:
                own = dict(own, CONQUEROR_STATE_DIR=os.path.join(root, 'state'))
            text = ''
            for part, opens in [(script, ['--', *args])] + [(t, []) for t in then]:
                r = subprocess.run([bare, 'test', app, part, '--timeout', '60'] + opens, cwd=build, env=own, capture_output=True,
                                   text=True, encoding='utf-8', errors='replace')
                said = r.stdout + r.stderr
                text = said if r.returncode or not text else text + said.partition('\n')[2]     # without the line "passed"
                if r.returncode:
                    break
            return r.returncode, text

    bad = 0
    with ThreadPoolExecutor(6) as pool:
        for script, (code, text) in zip(scripts, pool.map(run, scripts)):
            print(('passed  ' if code == 0 else 'FAILED  ') + os.path.basename(script))
            rest = text.split('\n', 1)[1].strip() if '\n' in text else text
            if code or rest:
                print(rest)
            bad += code != 0
    print(f'{len(scripts) - bad} of {len(scripts)} passed')
    return 1 if bad else 0


sys.exit(main())
