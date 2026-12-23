# Makes the disposable folders for the takes "seeds", "storage", "library", "docs" and "games".
# The large files get their disk space without a write (SetEndOfFile), so this takes seconds. They use real space: about 75 GB on G: and 24 GB on F:.
#
#   python promo\launch\features.py            makes the folders
#   python promo\launch\features.py --remove   removes them (only folders with the marker)
import ctypes
import datetime as dt
import os
import pathlib
import random
import shutil
import struct
import subprocess
import sys

random.seed(21)
B = pathlib.Path(__file__).resolve().parents[3] / 'Bare' / 'promo'
KEEP, COPY = pathlib.Path(r'G:\Old projects'), pathlib.Path(r'F:\Old projects')
STUDIO, FILMS, PAPERS = pathlib.Path(r'G:\Studio'), pathlib.Path(r'G:\Movies'), pathlib.Path(r'G:\Paperwork')
ALL = [KEEP, COPY, STUDIO, FILMS, PAPERS]
GB = 1_000_000_000
k32 = ctypes.WinDLL('kernel32', use_last_error=True)
k32.CreateFileW.restype = ctypes.c_void_p
k32.SetFileTime.argtypes = [ctypes.c_void_p] + [ctypes.c_void_p] * 3
k32.CloseHandle.argtypes = [ctypes.c_void_p]


def mark(r):
    if r.exists() and not (r / '.launch-fixture').exists():
        raise SystemExit(f'{r} exists and is not the fixture. Stop.')
    r.mkdir(parents=True, exist_ok=True)
    if not (r / '.launch-fixture').exists():
        (r / '.launch-fixture').write_text('disposable')
        subprocess.run(['attrib', '+h', str(r / '.launch-fixture')])


def dated(p, when):
    """The creation date and the change date: the storage graph reads the creation date."""
    v = ctypes.c_uint64(int((when - dt.datetime(1601, 1, 1)).total_seconds() * 10_000_000))
    h = k32.CreateFileW(str(p), 0x100, 7, None, 3, 0x02000000, None)
    if h in (None, ctypes.c_void_p(-1).value) or not k32.SetFileTime(h, ctypes.byref(v), None, ctypes.byref(v)):
        raise ctypes.WinError(ctypes.get_last_error())
    k32.CloseHandle(h)


def big(p, size, head=b''):
    if p.exists() and p.stat().st_size == size:
        return
    p.parent.mkdir(parents=True, exist_ok=True)
    p.unlink(missing_ok=True)
    subprocess.run(['fsutil', 'file', 'createnew', str(p), str(size)], check=True, capture_output=True)
    if head:
        with open(p, 'r+b') as f:       # a clip that plays, and then a box that players ignore
            f.write(head + struct.pack('>I4sQ', 1, b'free', size - len(head)))


def seeds():
    for r in (KEEP, COPY):
        mark(r)
    for n, clip, gb in [('wedding, all of it.mp4', 'lasttrain', 8.6), ('band practice 2019.mp4', 'aurora', 3.9),
                        ('holiday, drone.mp4', 'ocean', 5.2), ('short film, cut 9.mp4', 'medusae', 4.4),
                        ('thesis renders.mp4', 'singularity', 1.8)]:
        for r in (KEEP, COPY):
            big(r / n, int(gb * GB), (B / f'{clip}.mp4').read_bytes())
            dated(r / n, dt.datetime(2023, random.randint(2, 11), random.randint(1, 27), 15, 12))


def storage():
    """14 months of work: slow growth, a large jump in March, and a small clean."""
    mark(STUDIO)
    now = dt.datetime.now()
    for i in range(170):
        ago = 420 * (1 - (i / 170) ** .8) + random.random() * 2
        kind = random.choices(['Renders/shot_%03d.exr', 'Photos/IMG_%04d.dng', 'Audio/take %d.wav', 'Backups/project %d.zip'], [4, 4, 2, 1])[0]
        p = STUDIO / (kind % (i + 10))
        big(p, int(random.uniform(.02, .22) * GB))
        dated(p, now - dt.timedelta(days=ago))
    for i in range(9):
        p = STUDIO / 'Footage' / f'interview {i + 1}.mov'
        big(p, int(random.uniform(1.6, 2.4) * GB))
        dated(p, now - dt.timedelta(days=96 - i * .4))


def films():
    mark(FILMS)
    for n, clip, minutes in [('Night Dive (2021)', 'ocean', 96), ('The Koi Accountant (2019)', 'koi', 104), ('Last Train Home (2018)', 'lasttrain', 112),
                             ('Jellyfish Weather (2022)', 'medusae', 88), ('Northern Noise (2017)', 'aurora', 91), ('Ink Doesn\'t Float (2020)', 'fluid', 99),
                             ('Nothing Gets Out (2016)', 'singularity', 128), ('Kitchen Glass (2023)', 'pathtrace', 84)]:
        p = FILMS / f'{n}.mp4'
        if p.exists():
            continue
        # The 300 pictures of the clip over the full length of a film. The crop removes the controls of the Bare examples.
        subprocess.run(['ffmpeg', '-v', 'error', '-y', '-i', str(B / f'{clip}.mp4'), '-an', '-vf',
                        f'crop=iw*.72:ih*.72:iw*.2:ih*.2,scale=1280:720,setpts=PTS*{minutes * 6}', '-fps_mode', 'vfr', '-c:v', 'libx264', '-crf', '18',
                        '-pix_fmt', 'yuv420p', str(p)], check=True)


def papers():
    from docx import Document
    from reportlab.lib.pagesizes import A4
    from reportlab.pdfgen.canvas import Canvas
    mark(PAPERS)
    fill = ['The tenant keeps the garden in good order.', 'Keys are returned on the last day.', 'The rent is due on the first of the month.',
            'No drums after ten in the evening.', 'The boiler is serviced once a year.', 'Both parties keep a signed copy.']
    for n, pages, page, line in [('scan_0041.pdf', 14, 11, 'The deposit is returned within 30 days.'), ('lease final (2).pdf', 9, 7, 'A deposit of two months is held by the agent.'),
                                 ('scan_0017.pdf', 6, 3, 'Deposit received, with thanks.')]:
        c = Canvas(str(PAPERS / n), pagesize=A4)
        for q in range(1, pages + 1):
            for i in range(24):
                c.drawString(72, 770 - i * 26, line if q == page and i == 9 else random.choice(fill))
            c.showPage()
        c.save()
    d = Document()
    for i in range(30):
        d.add_paragraph('Please send back our deposit, we have asked four times.' if i == 12 else random.choice(fill))
    d.save(PAPERS / 'letter to landlord.docx')
    for n in ('scan_0018.pdf', 'scan_0022.pdf', 'scan_0030.pdf'):
        c = Canvas(str(PAPERS / n), pagesize=A4)
        c.drawString(72, 770, random.choice(fill))
        c.save()


if __name__ == '__main__':
    if '--remove' in sys.argv:
        for r in ALL:
            if (r / '.launch-fixture').exists():
                shutil.rmtree(r)
        raise SystemExit
    for f in (seeds, storage, films, papers):
        f()
        print(f.__name__, 'ok')
    games = pathlib.Path(__file__).resolve().parents[2] / 'tools' / 'make_games_fixture.ps1'
    subprocess.run(['powershell', '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', str(games), '-Root', os.environ['TEMP'] + r'\conq-launch\games'], check=True)
