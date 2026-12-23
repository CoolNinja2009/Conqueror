# Records the take "player": ConquerorPlayer plays the last video of the card while the copy of the 100 GB runs.
# The copy is the take "instant" with more time. The picture comes from the screen, so do not cover the player.
#
#   python promo\launch\player_take.py <folder with Conqueror.exe> <takes> <state folder>
import ctypes
import json
import os
import pathlib
import subprocess
import sys
import threading
import time
from ctypes import wintypes as w

import capture
import takes

APP, OUT, STATE = (pathlib.Path(a) for a in sys.argv[1:4])
VIDEO, SECONDS = takes.TRIP + '/GX010451.MP4', 6
u = ctypes.windll.user32
u.SetProcessDPIAware()


def windows(pid):
    out = []

    @ctypes.WINFUNCTYPE(ctypes.c_bool, w.HWND, w.LPARAM)
    def each(h, _):
        q = w.DWORD()
        u.GetWindowThreadProcessId(h, ctypes.byref(q))
        if q.value == pid and u.IsWindowVisible(h):
            r = w.RECT()
            u.GetWindowRect(h, ctypes.byref(r))
            out.append((h, (r.left, r.top, r.right - r.left, r.bottom - r.top)))
        return True
    u.EnumWindows(each, 0)
    return out


take = next(t for t in takes.all_takes() if t.name == 'instant')
take.name, take.seconds = 'instant_long', 36
tmp = OUT / 'player-tmp'
(tmp / 'state').mkdir(parents=True, exist_ok=True)
copy = threading.Thread(target=capture.run, args=(take, APP / 'Conqueror.exe', tmp, STATE))
copy.start()
end = time.time() + 40
while not os.path.exists(VIDEO):
    if time.time() > end:
        raise SystemExit('The copy did not start.')
    time.sleep(.01)
time.sleep(1)
if not os.stat(VIDEO).st_file_attributes & 0x400000:
    raise SystemExit('The video is complete already, so this take shows nothing.')
player = subprocess.Popen([str(APP / 'ConquerorPlayer.exe'), '--mute=yes', VIDEO],
                          env=dict(os.environ, CONQUEROR_STATE_DIR=str(tmp / 'state')))
try:
    start = time.time()
    while not (found := windows(player.pid)) and player.poll() is None and time.time() - start < 12:
        time.sleep(.02)
    print('the window came after %.1f s' % (time.time() - start))
    for h, _ in reversed(found):
        u.SetWindowPos(h, -1, 0, 0, 0, 0, 0x13)      # on top, without the focus
    x, y, cw, ch = max((r for _, r in found), key=lambda r: r[2] * r[3])
    grab = f'ddagrab=framerate=60:draw_mouse=0:offset_x={x}:offset_y={y}:video_size={cw & ~1}x{ch & ~1},hwdownload,format=bgra'
    subprocess.run(['ffmpeg', '-v', 'error', '-y', '-f', 'lavfi', '-i', grab, '-t', str(SECONDS), '-c:v', 'libx264', '-crf', '12',
                    '-preset', 'ultrafast', '-pix_fmt', 'yuv420p', str(OUT / 'player.mp4')], check=True, timeout=40)
    print('the video is still incomplete:', bool(os.stat(VIDEO).st_file_attributes & 0x400000))
finally:
    player.terminate()
    copy.join()
(OUT / 'player.json').write_text(json.dumps(dict(fps=60, size=[1280, 720], zoom=1, seconds=SECONDS, path=[], clicks=[], keys=[])))
