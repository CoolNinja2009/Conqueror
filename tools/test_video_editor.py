"""Tests the video editor in the hidden app (docs/notes/testing.md, "Test the app hidden"). No window and no sound.

    python tools/test_video_editor.py <build folder> [name ...]

It makes small videos, a song and a picture with ffmpeg in a temporary folder, and runs each script of tests/bare/edit/ in a
copy of it. The scripts <name>.1.test and <name>.2.test are two starts of the app with the same state: the first one is killed, as in a crash. A script starts in the folder above "files". Its
pictures (shot "x.png") go to <build folder>/edit-shots. ffmpeg comes from CONQUEROR_FFMPEG or from the build folder.
"""
import glob, os, shutil, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__))
SCRIPTS = os.path.join(HERE, '..', 'tests', 'bare', 'edit')


def program(build, name, must=True):
    for folder in ('bin/Release', 'bin', 'bin/Debug'):
        for end in ('.exe', ''):
            p = os.path.join(build, folder, name + end)
            if os.path.isfile(p):
                return os.path.abspath(p)
    return sys.exit(f'{name} is not in {build}. Build the target Conqueror first.') if must else None


def media(ffmpeg, folder):
    def make(*args):
        subprocess.run([ffmpeg, '-y', '-v', 'error', *args], cwd=folder, check=True)
    listed = subprocess.run([ffmpeg, '-hide_banner', '-encoders'], capture_output=True, text=True).stdout
    code = ['-c:v', 'libopenh264' if 'libopenh264' in listed else 'libx264', '-b:v', '3000k', '-g', '25', '-pix_fmt', 'yuv420p', '-c:a', 'aac']
    make('-f', 'lavfi', '-i', 'testsrc2=s=1280x720:r=25:d=8', '-f', 'lavfi', '-i', "aevalsrc='0.5*sin(440*2*PI*t)*lt(mod(t,1),0.5)':d=8", *code, 'first.mp4')
    make('-f', 'lavfi', '-i', 'mandelbrot=s=640x360:r=25', '-f', 'lavfi', '-i', 'sine=300:d=5', '-t', '5', *code, 'second.mp4')
    make('-f', 'lavfi', '-i', "aevalsrc='0.4*sin(220*2*PI*t)*(0.5+0.5*sin(2*PI*t/3))':d=6", 'song.wav')
    make('-f', 'lavfi', '-i', 'color=0xE05030:s=200x100', '-frames:v', '1', 'logo.png')


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    build = os.path.abspath(sys.argv[1])
    bare, app = program(build, 'bare'), program(build, 'Conqueror')
    ffmpeg = os.environ.get('CONQUEROR_FFMPEG') or program(build, 'ffmpeg/ffmpeg', False) or program(build, 'ffmpeg', False)
    if not ffmpeg:
        print('There is no ffmpeg. Set CONQUEROR_FFMPEG.')
        return 77
    names = sys.argv[2:] or sorted({os.path.basename(p).split('.')[0] for p in glob.glob(os.path.join(SCRIPTS, '*.test'))})
    shots = os.path.join(build, 'edit-shots')
    os.makedirs(shots, exist_ok=True)

    with tempfile.TemporaryDirectory(prefix='conqueror-edit-', ignore_cleanup_errors=True) as top:
        src = os.path.join(top, 'media')
        os.makedirs(src)
        media(ffmpeg, src)

        def run(name):
            root = os.path.join(top, name)
            folder = os.path.join(root, 'files')
            os.makedirs(os.path.join(root, 'state'))
            shutil.copytree(src, folder)
            before = {f: os.path.getmtime(os.path.join(folder, f)) for f in os.listdir(folder)}
            env = dict(os.environ, CONQUEROR_FFMPEG=ffmpeg, CONQUEROR_STATE_DIR=os.path.join(root, 'state'))
            text, code = '', 0
            for script in sorted(glob.glob(os.path.join(SCRIPTS, name + '.*test'))):
                r = subprocess.run([bare, 'test', app, os.path.abspath(script), '--size', '1360x860', '--timeout', '120', '--', folder], cwd=root,
                                   env=env, capture_output=True, text=True, encoding='utf-8', errors='replace')
                text += r.stdout + r.stderr
                code = code or r.returncode
            for f in glob.glob(os.path.join(root, '*.png')) + glob.glob(os.path.join(root, 'bare-test', '*.png')):
                shutil.copy(f, shots)
            for f, t in before.items():   # the editor never changes a video of the user
                if not os.path.isfile(os.path.join(folder, f)) or os.path.getmtime(os.path.join(folder, f)) != t:
                    text, code = text + f'\n{f} changed\n', 1
            made = os.path.join(folder, 'first (edited).mp4')
            if name == 'all':   # the length, the sound and one picture of the export
                err = subprocess.run([ffmpeg, '-hide_banner', '-i', made], capture_output=True, text=True, errors='replace').stderr
                if 'Duration: 00:00:12.0' not in err or 'Audio: aac' not in err or '1280x720' not in err:
                    text, code = text + f'\nwrong export: {err}\n', 1
                subprocess.run([ffmpeg, '-y', '-v', 'error', '-ss', '7.6', '-i', made, '-frames:v', '1', os.path.join(shots, 'all-export.png')])
            return code, text + 'files: ' + ', '.join(sorted(set(os.listdir(folder)) - set(before)))

        bad = 0
        with ThreadPoolExecutor(3) as pool:
            for name, (code, text) in zip(names, pool.map(run, names)):
                print(('passed  ' if code == 0 else 'FAILED  ') + name)
                print(text)
                bad += code != 0
    print(f'{len(names) - bad} of {len(names)} passed')
    return 1 if bad else 0


sys.exit(main())
