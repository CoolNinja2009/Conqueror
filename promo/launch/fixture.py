# Makes C:\Studio, a disposable folder that looks like a real person's work folder. The captures use it.
# The large files are sparse, so they use no disk space. Nothing outside C:\Studio changes.
#
#   1. powershell -File tools\make_git_fixture.ps1 -Root "$env:TEMP\conq-launch\orbit" -Commits 420
#   2. python promo\launch\fixture.py
import os
import pathlib
import random
import shutil
import subprocess
import sys
import time
import zipfile

random.seed(4)
R = pathlib.Path(r'C:\Studio')
B = pathlib.Path(__file__).resolve().parents[3] / 'Bare' / 'promo'
MARK = R / '.launch-fixture'
if R.exists() and not MARK.exists():
    raise SystemExit(r'C:\Studio exists and is not the fixture. Stop.')
R.mkdir(exist_ok=True)
if not MARK.exists():
    MARK.write_text('disposable')
    subprocess.run(['attrib', '+h', str(MARK)])


def sparse(p, mb):
    if p.exists() and p.stat().st_size == int(mb * 1024 * 1024) and '--again' not in sys.argv:
        return
    p.parent.mkdir(parents=True, exist_ok=True)
    p.write_bytes(b'')
    subprocess.run(['fsutil', 'sparse', 'setflag', str(p)], capture_output=True)
    # Not truncate(): Python writes real zeros there on Windows.
    subprocess.run(['fsutil', 'file', 'seteof', str(p), str(int(mb * 1024 * 1024))], capture_output=True, check=True)


src = pathlib.Path(os.environ['TEMP']) / 'conq-launch' / 'orbit'
o = R / 'orbit'
if not o.exists():
    shutil.copytree(src, o, ignore=shutil.ignore_patterns('origin.git', '.conqueror-fixture'))


def real(p, mb):
    """A file that uses the disk: Clean counts the space on the disk, so a sparse file is 0 KB there."""
    if p.exists() and p.stat().st_size == int(mb * 1048576) and not p.stat().st_file_attributes & 0x200:
        return
    p.parent.mkdir(parents=True, exist_ok=True)
    p.unlink(missing_ok=True)
    with open(p, 'wb') as f:
        for _ in range(int(mb)):
            f.write(b'\1' * 1048576)
        f.write(b'\1' * (int(mb * 1048576) - int(mb) * 1048576))


for n, mb in [('webpack', 210), ('typescript', 340), ('electron', 890), ('three', 160), ('esbuild', 95),
              ('@swc/core', 270), ('react-dom', 44), ('puppeteer', 610), ('lodash', 28), ('date-fns', 61),
              ('rxjs', 37), ('prettier', 52), ('eslint', 73), ('is-odd', 1), ('is-even', 1)]:
    real(o / 'node_modules' / n / 'dist' / 'index.js', mb * .62)
    real(o / 'node_modules' / n / 'package.bin', mb * .38)
(o / 'package.json').write_text('{ "name": "orbit", "version": "0.4.1" }\n')
real(o / 'build' / 'orbit.pdb', 420)
real(o / 'build' / 'orbit.exe', 38)
real(o / 'build' / 'obj' / 'render.obj', 160)
(o / '.gitignore').write_text('node_modules/\nbuild/\n')

v = R / 'Videos'
v.mkdir(exist_ok=True)
CLIPS = dict(ocean='night dive.mp4', koi='koi pond.mp4', lasttrain='last train home.mp4',
             medusae='jellyfish, aquarium.mp4', aurora='aurora timelapse.mp4', fluid='ink test 3.mp4',
             singularity='black hole render.mp4', pathtrace='kitchen glass.mp4')
for a, b in CLIPS.items():
    shutil.copy2(B / f'{a}.mp4', v / b)

p = R / 'Photos'
p.mkdir(exist_ok=True)
names = ['IMG_2041', 'IMG_2042', 'IMG_2047', 'IMG_2050', 'IMG_2063', 'IMG_2071', 'IMG_2090', 'IMG_2101',
         'IMG_2102', 'IMG_2118', 'IMG_2120', 'IMG_2133']
SHOT = dict(ocean=3.7, koi=1.2, lasttrain=5.1, medusae=4.0, aurora=2.0, fluid=.3, singularity=3.0, pathtrace=7.0)
clips = ['koi', 'fluid', 'lasttrain', 'medusae', 'singularity', 'ocean', 'aurora', 'koi', 'pathtrace', 'medusae',
         'fluid', 'ocean']
for k, (n, a) in enumerate(zip(names, clips)):
    # The crop removes the controls of the Bare examples from the picture.
    subprocess.run(['ffmpeg', '-v', 'error', '-y', '-ss', str(SHOT[a] + k * .05), '-i', str(B / f'{a}.mp4'),
                    '-frames:v', '1', '-vf', 'crop=iw*.72:ih*.72:iw*%.2f:ih*%.2f' % ((.14, .14) if a in (
                        'koi', 'lasttrain', 'medusae', 'singularity') else (.26, .24)), '-q:v', '2',
                    str(p / f'{n}.jpg')])

c = R / 'pond'   # real C code for the editor: the koi example of Bare
c.mkdir(exist_ok=True)
shutil.copy2(B.parent / 'examples' / 'koi' / 'koi.c', c / 'koi.c')
shutil.copytree(B.parent / 'examples' / 'koi' / 'shaders', c / 'shaders', dirs_exist_ok=True)

d = R / 'Documents'
d.mkdir(exist_ok=True)
for n in ['rent agreement.pdf', 'taxes_final.pdf', 'taxes_final_v2.pdf', 'taxes_final_v2_REAL.pdf', 'resume.docx',
          'resume (1).docx', 'resume (1) (1).docx', 'invoice 014.pdf', 'invoice 015.pdf']:
    (d / n).write_bytes(os.urandom(random.randint(20000, 900000)))
(d / 'groceries.txt').write_text('milk\neggs\ncoffee (the good one)\n')
(d / 'ideas.md').write_text('# ideas\n\n- app that finds the other sock\n- file manager, but nice\n'
                            '- learn to cook rice properly\n')
(R / 'untitled folder').mkdir(exist_ok=True)
(R / 'untitled folder (2)').mkdir(exist_ok=True)

z = R / 'Downloads'
z.mkdir(exist_ok=True)
if not (z / 'brand-kit.zip').exists():
    with zipfile.ZipFile(z / 'brand-kit.zip', 'w', zipfile.ZIP_DEFLATED) as f:
        for q in sorted(p.glob('*.jpg'))[:6]:
            f.write(q, 'photos/' + q.name)
        for nm in ['logo.svg', 'logo-dark.svg', 'colors.json', 'README.md', 'fonts/Inter.ttf', 'fonts/OFL.txt']:
            f.writestr(nm, 'x' * random.randint(900, 90000))
for n, mb in [('Downloads/ubuntu-26.04-desktop-amd64.iso', 6100), ('Downloads/Setup (3).exe', 240),
              ('Downloads/Setup (4).exe', 240), ('Downloads/recording 14.mov', 2900),
              ('Backups/phone 2023.tar', 8800), ('Backups/phone 2024.tar', 5200),
              ('Backups/old laptop.vhdx', 14100), ('Renders/shot_010.exr', 1900), ('Renders/shot_020.exr', 2300),
              ('Renders/shot_020_final.exr', 2350), ('Renders/shot_030.exr', 1200)]:
    sparse(R / n, mb)
(R / 'todo.txt').write_text('1. launch the thing\n2. sleep\n')
old = time.time() - 200 * 86400
for d0, _, fs in os.walk(o):          # an old project, so Clean lists its folders
    if '.git' not in d0:
        for f in fs:
            os.utime(pathlib.Path(d0) / f, (old, old))
print('ok')
