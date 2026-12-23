# Splits the takes into pictures for render.js and writes frames.json (the pointer path of each take).
#   python promo\launch\frames.py <folder with the takes> <work folder>
import concurrent.futures as cf
import json
import pathlib
import subprocess
import sys

SRC, WORK = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2])
NAMES = ['instant', 'player', 'seeds', 'seeded', 'tree', 'storage', 'disks', 'clean', 'undo', 'git', 'zip', 'quick', 'code', 'library', 'games', 'docs', 'palette', 'term', 'who', 'skin_light',
         'skin_nexus', 'skin_ember', 'skin_normal', 'skin_dark', 'skin_paper']
only = sys.argv[3:]


def cut(n):
    d = WORK / 'frames' / n
    d.mkdir(parents=True, exist_ok=True)
    if not only or n in only:
        for f in d.glob('*.jpg'):
            f.unlink()
        subprocess.run(['ffmpeg', '-v', 'error', '-y', '-i', str(SRC / f'{n}.mp4'), '-q:v', '2', '-start_number', '0',
                        str(d / '%05d.jpg')], check=True)
    info = json.loads((SRC / f'{n}.json').read_text())
    info.update(first=0, last=len(list(d.glob('*.jpg'))) - 1)
    return n, info


with cf.ThreadPoolExecutor(4) as ex:
    out = dict(ex.map(cut, NAMES))
(WORK / 'frames' / 'frames.json').write_text(json.dumps(out))
print({k: v['last'] + 1 for k, v in out.items()})
