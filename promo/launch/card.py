# Makes C:\Card\DCIM, a disposable folder with 40 videos and exactly 100 GB, for the take "instant".
# Each file is a real clip of Bare with a sparse end, so the folder uses little disk space. A player plays the clip.
import pathlib
import random
import struct
import subprocess

random.seed(9)
R = pathlib.Path(r'C:\Card\DCIM')
B = pathlib.Path(__file__).resolve().parents[3] / 'Bare' / 'promo'
MARK, COUNT, TOTAL = R.parent / '.launch-fixture', 40, 100_000_000_000
if R.parent.exists() and not MARK.exists():
    raise SystemExit(r'C:\Card exists and is not the fixture. Stop.')
R.mkdir(parents=True, exist_ok=True)
MARK.write_text('disposable')
sea = R.parent / 'sea.mp4'     # the last video is the one that plays, so it has no controls in the picture
subprocess.run(['ffmpeg', '-v', 'error', '-y', '-i', str(B / 'ocean.mp4'), '-vf', 'crop=1152:648:416:216,scale=1920:1080:flags=lanczos',
                '-c:v', 'libx264', '-crf', '15', '-preset', 'fast', '-pix_fmt', 'yuv420p', '-an', '-movflags', '+faststart', str(sea)], check=True)
CLIPS = ['ocean', 'koi', 'lasttrain', 'medusae', 'aurora', 'fluid', 'singularity', 'pathtrace']
weights = [random.uniform(1.3, 3.9) for _ in range(COUNT)]
done = 0
for i, w in enumerate(weights):
    size = int(w * TOTAL / sum(weights)) if i < COUNT - 1 else TOTAL - done
    done += size
    p, clip = R / f'GX01{412 + i:04d}.MP4', (sea if i == COUNT - 1 else B / f'{CLIPS[i % 8]}.mp4').read_bytes()
    p.write_bytes(clip + struct.pack('>I4sQ', 1, b'free', size - len(clip)))    # a box that players ignore
    subprocess.run(['fsutil', 'sparse', 'setflag', str(p)], check=True, capture_output=True)
    subprocess.run(['fsutil', 'file', 'seteof', str(p), str(size)], check=True, capture_output=True)
print(f'{COUNT} files, {done:,} bytes')
