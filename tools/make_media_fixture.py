"""Makes a disposable folder of films, series and music for tests of Continue watching and of the media library.

    python tools/make_media_fixture.py [folder]                    the files (default: %TEMP%\\conqueror-media)
    python tools/make_media_fixture.py [folder] --history <state>  also a watch history in <state>\\state.db

The files are real but small (one picture each second, silent sound), so that the length, the tags and the pictures can be
read. All names are invented. ffmpeg must be in PATH. For --history, start Conqueror one time with
CONQUEROR_STATE_DIR=<state> before (it makes state.db), and close it.
"""
import argparse, os, sqlite3, subprocess, sys, tempfile, time
from concurrent.futures import ThreadPoolExecutor

FILMS = [  # name, minutes, colours
    ("The Glass Harbor (2019)/The.Glass.Harbor.2019.1080p.BluRay.x264-NONE.mkv", 104, ("0x0b3954", "0xbfd7ea")),
    ("Paper Moons (2021).mp4", 92, ("0x3a0ca3", "0xf72585")),
    ("North.of.Winter.2016.2160p.WEB-DL.mkv", 118, ("0x014f86", "0xcaf0f8")),
    ("A Quiet Orbit.mp4", 88, ("0x10002b", "0xff9e00")),
    ("Salt Road (2008).mkv", 131, ("0x7f4f24", "0xffe6a7")),
]
CLIPS = [("Clips/VID_20240611_181500.mp4", 1, ("0x2d6a4f", "0xd8f3dc")), ("Clips/cat on the shelf.mp4", 1, ("0x6d597a", "0xffcdb2"))]
SERIES = [
    ("Series/Tidewater/Season 1/Tidewater.S01E%02d.%s.720p.mkv", 1, ["Low Water", "The Buoy", "Undertow", "Slack"], ("0x006d77", "0x83c5be")),
    ("Series/Tidewater/Season 2/Tidewater.S02E%02d.%s.720p.mkv", 2, ["Return", "Breakwater"], ("0x9d0208", "0xffba08")),
    ("Series/Night Desk/Night Desk - 1x%02d - %s.mp4", 1, ["Pilot", "Second Edition", "Dead Air"], ("0x240046", "0x5a189a")),
]
MUSIC = [
    ("Marrow Lane", "Copper Weather", 2018, ["Rain Meter", "Old Wire", "Kettle", "Last Tram"], ("0xbc6c25", "0xfefae0")),
    ("Marrow Lane", "Small Hours", 2022, ["Porch Light", "Two Keys", "Snowfall"], ("0x1d3557", "0xf1faee")),
    ("Ines Falk", "Kites", 2020, ["Up", "Thread", "Down Again"], ("0xd90429", "0xedf2f4")),
]


def run(args):
    r = subprocess.run(["ffmpeg", "-nostdin", "-v", "error", "-y", *args], capture_output=True, text=True)
    if r.returncode:
        print(r.stderr[:400], file=sys.stderr)
    return r.returncode == 0


def video(path, minutes, colours, seed):
    if os.path.exists(path):
        return True
    os.makedirs(os.path.dirname(path), exist_ok=True)
    src = f"gradients=s=640x360:r=1:c0={colours[0]}:c1={colours[1]}:x0=0:y0=0:x1=640:y1=360:nb_colors=2:seed={seed}:speed=0.01"
    return run(["-f", "lavfi", "-i", src, "-t", str(minutes * 60), "-c:v", "libx264", "-preset", "ultrafast", "-crf", "40",
                "-g", "60", "-pix_fmt", "yuv420p", path])


def song(path, tags, colours, seed):
    if os.path.exists(path):
        return True
    os.makedirs(os.path.dirname(path), exist_ok=True)
    pic = path + ".png"
    ok = run(["-f", "lavfi", "-i", f"gradients=s=500x500:c0={colours[0]}:c1={colours[1]}:x0=0:y0=0:x1=500:y1=500:nb_colors=2:seed={seed}",
              "-frames:v", "1", pic])
    meta = [x for k, v in tags.items() for x in ("-metadata", f"{k}={v}")]
    ok = ok and run(["-f", "lavfi", "-i", "anullsrc=r=44100:cl=mono", "-i", pic, "-t", str(150 + seed * 7), "-map", "0", "-map", "1",
                     "-c:a", "libmp3lame", "-b:a", "32k", "-c:v", "copy", "-disposition:v", "attached_pic", "-id3v2_version", "3", *meta, path])
    if os.path.exists(pic):
        os.remove(pic)
    return ok


def files(root):
    jobs = []
    with ThreadPoolExecutor(4) as pool:
        for i, (name, minutes, c) in enumerate(FILMS + CLIPS):
            jobs.append(pool.submit(video, os.path.join(root, "Videos", name), minutes, c, i + 1))
        for i, (form, _, titles, c) in enumerate(SERIES):
            for n, t in enumerate(titles, 1):
                jobs.append(pool.submit(video, os.path.join(root, "Videos", form % (n, t.replace(" ", ".") if ".S0" in form else t)),
                                        24 + n, c, 20 + i * 10 + n))
        for i, (artist, album, year, titles, c) in enumerate(MUSIC):
            for n, t in enumerate(titles, 1):
                tags = {"artist": artist, "album_artist": artist, "album": album, "title": t, "track": f"{n}/{len(titles)}", "date": year}
                jobs.append(pool.submit(song, os.path.join(root, "Music", artist, album, f"{n:02d} {t}.mp3"), tags, c, i + n))
        good = sum(j.result() for j in jobs)
    print(f"{good} of {len(jobs)} files in {root}")
    return good == len(jobs)


def history(root, state):
    db = sqlite3.connect(os.path.join(state, "state.db"))
    now = int(time.time() * 1000)
    rows = [("The Glass Harbor (2019)/The.Glass.Harbor.2019.1080p.BluRay.x264-NONE.mkv", 104, 0.32), ("Paper Moons (2021).mp4", 92, 0.71),
            ("Series/Tidewater/Season 1/Tidewater.S01E01.Low.Water.720p.mkv", 25, 1), ("Series/Tidewater/Season 1/Tidewater.S01E02.The.Buoy.720p.mkv", 26, 0.45),
            ("Salt Road (2008).mkv", 131, 0.12), ("Series/Night Desk/Night Desk - 1x02 - Second Edition.mp4", 26, 0.6),
            ("North.of.Winter.2016.2160p.WEB-DL.mkv", 118, 0.88), ("A Quiet Orbit.mp4", 88, 0.5)]
    db.execute("DELETE FROM watch_history")
    put = lambda i, path, size, mtime, minutes, part: db.execute(
        "INSERT INTO watch_history (norm_path, file_size, mtime_utc, position_ms, duration_ms, completed, last_player, session_seq, last_watched_at, created_at)"
        " VALUES (?,?,?,?,?,?,?,?,?,?)", (path.lower() if os.name == "nt" else path, size, mtime, int(minutes * 60000 * part), minutes * 60000,
                                          part == 1, "mpv", 100 - i, now - i * 60000, now))
    for i, (name, minutes, part) in enumerate(rows):
        p = os.path.normpath(os.path.join(root, "Videos", name))
        st = os.stat(p)
        put(i, p, st.st_size, st.st_mtime_ns // 100 + 116444736000000000, minutes, part)
    put(50, r"q:\films\on a drive that is away.mkv", 5, 5, 100, 0.5)   # it must not show
    db.commit()
    print(f"{len(rows) + 1} rows in the watch history")


if __name__ == "__main__":
    a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    a.add_argument("folder", nargs="?", default=os.path.join(tempfile.gettempdir(), "conqueror-media"))
    a.add_argument("--history")
    o = a.parse_args()
    ok = files(os.path.abspath(o.folder))
    if o.history:
        history(os.path.abspath(o.folder), o.history)
    sys.exit(0 if ok else 1)
