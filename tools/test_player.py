"""Runs scripts of "bare test" on Conqueror Player. No window and no sound is on the desktop.

    python tools/test_player.py <build folder> [script.test ...] [--keep <folder>] [--ffmpeg <ffmpeg.exe>] [--expect-encoder h264_nvenc]

Without scripts, all of tests/bare_player/ run, at the same time. Made-up songs, videos and subtitles are made once with ffmpeg. The first
line of a script tells what the player opens: "# open: Music" (a path below the media folder), or "# open:" for nothing. "# args: ..." adds
options of mpv. "# sound: yes" gives the player a key for the false AcoustID. "# youtube: yes" lets tests/ytdlp_stub.c answer in the place of yt-dlp (UPLOADS below). "# pictures: yes" gives the visualiser two built-in pictures; without it, there are none. "# webp: yes" puts the tall picture stone.webp into the state folder. "# state: <name>=<text>" puts a file into the state folder ("|" is a line break, "{many}" is 3,000 songs). "# later: <file> has <words> => <other file>=<text>" writes a file when the player saved these words. Pictures of "shot" go to
<build folder>/bare-player. "# gpu: yes" draws with the graphics card, for a visualiser with compute shaders. "# export: yes" adds a 0.5-second tone and checks the exported MP4 on Windows. "# video: 1080x1920" also checks its size, at 60 frames a second.
"""
import os, re, shutil, subprocess, sys, tempfile, glob
import base64, http.server, json, threading, urllib.parse
from concurrent.futures import ThreadPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__))
SONGS = [  # artist, album, year, genre, titles, has a cover
    ('The Quiet Harbour', 'Low Tide', 2014, 'Folk', ['Harbour Light', 'Low Tide', 'Rope and Salt', 'Morning Ferry'], '0x2f6f8f'),
    ('Mira Vale', 'Paper Suns', 2019, 'Electronic', ['Paper Suns', 'Slow Neon', 'Glass Garden', 'Afterglow'], '0xd9822b'),
    ('Oskar Lindqvist Trio', 'Night Bus', 1998, 'Jazz', ['Night Bus', 'Two Stops Early', 'Rain on Platform 4', 'Last Call'], None),
]


# What the false YouTube has, by the ID of the video: title, channel, seconds, and artist, track and album of an album track
UPLOADS = {
    'aaaaaaaaaaA': ('Harbour Bells', 'The Quiet Harbour', 40, ('The Quiet Harbour', 'Harbour Bells', 'Slack Water')),
    'bbbbbbbbbbE': ('Mira Vale - Slow Neon (Official Video)', 'Mira Vale', 47, None),
    'ccccccccccI': ('Night Ferry', 'Mira Vale', 33, ('Mira Vale', 'Night Ferry', 'Ferry Songs')),
}

SUBTITLES = ['aaaaaaaaaaA']      # the uploads with subtitles that a person made


def make_youtube(folder):
    os.makedirs(folder)
    for id, (title, channel, length, track) in UPLOADS.items():
        data = dict(id=id, title=title, channel=channel, duration=length, description='Provided to YouTube by Made Up Records' if track else 'A video',
                    thumbnails=[dict(url=f'https://i.ytimg.com/vi/{id}/hq720.jpg', height=720)])
        if id in SUBTITLES:
            data.update(language='en', subtitles={'en': []})
            with open(os.path.join(folder, id + '.en.vtt'), 'w') as f:
                f.write('WEBVTT\n\n' + ''.join(f'00:00:{i * 3:02}.000 --> 00:00:{i * 3 + 2:02}.000\nSubtitle number {i + 1}\n\n' for i in range(8)))
        if track:
            data.update(artist=track[0], track=track[1], album=track[2], release_year=2021)
        with open(os.path.join(folder, id + '.json'), 'w') as f:
            json.dump(data, f)
    with open(os.path.join(folder, 'search.json'), 'w') as f:
        json.dump({'entries': [{'id': i, 'title': UPLOADS[i][0], 'channel': None, 'duration': None} for i in UPLOADS]}, f)


class Databases(http.server.BaseHTTPRequestHandler):
    """The music databases that the player asks (src/webget.c), with the songs above. The address is "/<host>/<path>"."""

    def log_message(self, *a):
        pass

    def answer(self, body, kind='application/json', code=200):
        body = body if isinstance(body, bytes) else json.dumps(body).encode()
        self.send_response(code)
        self.send_header('Content-Type', kind)
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_POST(self):
        """AcoustID. A key must be in the head, and no name or path in the body."""
        body = self.rfile.read(int(self.headers.get('Content-Length', 0))).decode()
        q = {k: v[0] for k, v in urllib.parse.parse_qs(body).items()}
        what, user = self.path.partition('/api.acoustid.org/v2/')[2], self.headers.get('Acoustid-User-Key')
        if self.headers.get('Acoustid-App-Key') != 'testkey' or 'client' in q or 'user' in q or '?' in self.path or set(q) - {'format', 'meta', 'duration', 'fingerprint', 'device'}:
            return self.answer({'status': 'error', 'error': {'code': 4, 'message': 'invalid API key'}}, code=400)
        polls = self.server.polls
        if what == 'user/request_link' and q.get('device') == 'Conqueror':
            key = f'user{len(polls)}'
            polls[key] = 0
            return self.answer({'status': 'ok', 'user': {'apikey': key, 'link': {'code': 'WT14-9E3S', 'url': 'https://acoustid.org/link?code=WT14-9E3S', 'expires': '2099-01-01T00:00:00+00:00'}}})
        if what == 'user/link_status' and user in polls:
            polls[user] += 1
            return self.answer({'status': 'ok', 'key': {'state': 'approved' if polls[user] > 3 else 'pending', 'expires': '2099-01-01T00:00:00+00:00'}})
        if what == 'lookup' and polls.get(user, 0) > 3 and len(q.get('fingerprint', '')) > 200:
            title, artist = {'40': ('Harbour Light', 'The Quiet Harbour'), '47': ('Tin Roof', 'Somebody Made Up')}.get(q['duration'], (None, None))
            found = [{'id': '1', 'score': 0.97, 'recordings': [{'id': '2', 'duration': float(q['duration']), 'title': title, 'artists': [{'id': '3', 'name': artist}]}]}] if title else []
            return self.answer({'status': 'ok', 'results': found})
        self.answer({'status': 'error', 'error': {'code': 21, 'message': 'user key required'}}, code=400)

    def do_GET(self):
        url = urllib.parse.urlparse(self.path)
        q = {k: v[0] for k, v in urllib.parse.parse_qs(url.query).items()}
        host = url.path.split('/')[1]
        asked = (q.get('term', '') + ' ' + q.get('query', '')).lower()
        songs = []
        for a, (artist, album, year, genre, titles, colour) in enumerate(SONGS):
            for i, title in enumerate(titles):
                songs.append(dict(artist=artist, album=album, year=year, genre=genre, title=title, track=i + 1, length=(40 + i * 7) * 1000 + 50, id=100 + a, colour=colour))
        base = f'http://127.0.0.1:{self.server.server_port}'
        if host == 'itunes.apple.com':
            if 'lookup' in url.path:
                hit = [s for s in songs if str(s['id']) == q.get('id')]
            elif q.get('entity') == 'album':
                hit = [s for s in songs if s['album'].lower() in asked and s['track'] == 1]
            else:
                hit = [s for s in songs if s['title'].lower() in asked and s['artist'].lower().replace('the ', '') in asked]
            return self.answer({'resultCount': len(hit), 'results': [
                dict(kind='song', wrapperType='track', trackName=s['title'], artistName=s['artist'], collectionName=s['album'], primaryGenreName=s['genre'], releaseDate=f"{s['year']}-01-01T00:00:00Z",
                     trackNumber=s['track'], trackTimeMillis=s['length'], collectionId=s['id'], artworkUrl100=base + '/picture/' + str(s['id']) + '/100x100bb.png') for s in hit]})
        if host == 'musicbrainz.org':
            return self.answer({'recordings': [], 'release-groups': []})
        if host in ('picture', '127.0.0.1:' + str(self.server.server_port)):
            return self.answer(self.server.picture, 'image/png')
        if host == 'i.ytimg.com':
            return self.answer(self.server.thumbnails[UPLOADS[url.path.split('/')[3]][3] is not None], 'image/jpeg')
        if host == 'lrclib.net':
            if q.get('track_name', '').lower() == 'slow neon':
                return self.answer({'id': 1, 'trackName': 'Slow Neon', 'artistName': 'Mira Vale', 'duration': 47, 'instrumental': False, 'plainLyrics': 'One\nTwo',
                                    'syncedLyrics': '\n'.join(f'[00:{i * 4:02}.00]Made-up line number {i + 1}' for i in range(11))})
            return self.answer({'code': 404}, code=404)
        self.answer({}, code=404)


def option(name, default=None):
    if name in sys.argv:
        i = sys.argv.index(name)
        value = sys.argv[i + 1]
        del sys.argv[i:i + 2]
        return value
    return default


def find_ffmpeg(build):
    for p in (os.path.join(build, 'bin', 'Release', 'ffmpeg', 'ffmpeg.exe'), os.path.join(build, 'bin', 'Release', 'ffmpeg.exe'), shutil.which('ffmpeg'),
              os.path.expandvars(r'%LOCALAPPDATA%\Programs\Conqueror\ffmpeg\ffmpeg.exe')):
        if p and os.path.isfile(p):
            return p
    sys.exit('ffmpeg is not here. Give it with --ffmpeg.')


# Names in many scripts, as file names (there is no tag) and in the tags of one album
WORLD = ['اغنية البحر (Remix TikTok) (ريمكس) [8DGb9KUx6xQ]', 'שיר של ים', 'Песня моря', 'Τραγούδι της θάλασσας',
         'เพลงของทะเลที่นี่', 'समुद्र का गीत हिन्दी', 'সমুদ্রের গান', 'கடல் பாடல்', 'సముద్రం పాట', 'ನೀಲಿ ಹಾಡು',
         'കടല്‍ പാട്ട്', 'ગીત દરિયો', 'ਸਮੁੰਦਰ ਦਾ ਗੀਤ', '海洋之歌', '海のうた カタカナ', '바다의 노래',
         'Party 😀🎵🫠 ❤️ mix', '𝐑𝐞𝐦𝐢𝐱 ｜ fancy？', 'မြန်မာ', 'የባሕር ዘፈን', 'ზღვა Երգ', 'សមុទ្រ', 'རྒྱ་མཚོ']


def make_media(root, ffmpeg):
    jobs = []
    run = lambda *a: jobs.append([ffmpeg, '-v', 'error', '-y', *a])
    note = 220
    x264 = ' libx264 ' in subprocess.run([ffmpeg, '-hide_banner', '-encoders'], capture_output=True, text=True).stdout   # not in our own ffmpeg
    video = ['-c:v', 'libx264', '-preset', 'ultrafast', '-crf', '35'] if x264 else ['-c:v', 'libopenh264', '-b:v', '400k']
    for artist, album, year, genre, titles, colour in SONGS:
        folder = os.path.join(root, 'Music', artist, album)
        os.makedirs(folder)
        cover = os.path.join(root, album + '.png')
        if colour:
            subprocess.run([ffmpeg, '-v', 'error', '-y', '-f', 'lavfi', '-i', f'color={colour}:s=300x300,drawbox=60:60:180:180:white@0.5:20',
                            '-frames:v', '1', cover], check=True)
        for i, title in enumerate(titles):
            tags = {'title': title, 'artist': artist, 'album': album, 'album_artist': artist, 'date': year, 'genre': genre, 'track': f'{i + 1}/{len(titles)}'}
            meta = [x for k, v in tags.items() for x in ('-metadata', f'{k}={v}')]
            art = ['-i', cover, '-map', '0', '-map', '1', '-c:v', 'png', '-disposition:v', 'attached_pic'] if colour else []
            run('-f', 'lavfi', '-i', f'sine=frequency={note}:duration={40 + i * 7}', *art, '-c:a', 'libmp3lame', '-b:a', '64k', '-id3v2_version', '3', *meta,
                os.path.join(folder, f'{i + 1:02} {title}.mp3'))
            note += 20
    os.makedirs(os.path.join(root, 'Loose'))
    os.makedirs(os.path.join(root, 'Untagged'))
    for i, name in enumerate(['Mira Vale - Slow Neon', 'Mira Vale - Glass Garden', 'Mira Vale - Afterglow (Live)', 'Oskar Lindqvist Trio - Two Stops Early']):
        run('-f', 'lavfi', '-i', f'sine=frequency={250 + i * 30}:duration={[47, 54, 61, 47][i]}', '-c:a', 'libmp3lame', '-b:a', '64k', os.path.join(root, 'Untagged', name + '.mp3'))
    run('-f', 'lavfi', '-i', 'sine=frequency=330:duration=12', os.path.join(root, 'Loose', 'Unknown Song.mp3'))
    os.makedirs(os.path.join(root, 'Sounds'))
    for name, length in (('track03', 40), ('AUD-20240113-WA0007', 47), ('12', 33)):      # noise, because one tone gives almost no fingerprint
        run('-f', 'lavfi', '-i', f'anoisesrc=d={length}:c=pink:seed={length}', '-af', 'tremolo=f=0.3:d=0.9,aphaser', '-map_metadata', '-1', '-c:a', 'libmp3lame', '-b:a', '64k',
            os.path.join(root, 'Sounds', name + '.mp3'))
    os.makedirs(os.path.join(root, 'YouTube'))
    for name, length in (('Harbour Bells [aaaaaaaaaaA]', 40), ('clip 7 [bbbbbbbbbbE]', 47), ('Mira Vale - Night Ferry', 33)):
        run('-f', 'lavfi', '-i', f'sine=frequency=330:duration={length}', '-c:a', 'libmp3lame', '-b:a', '64k', os.path.join(root, 'YouTube', name + '.mp3'))
    run('-f', 'lavfi', '-i', 'testsrc=s=720x720', '-vf', 'pad=1280:720:280:0:0x304860', '-frames:v', '1', os.path.join(root, 'album.jpg'))
    run('-f', 'lavfi', '-i', 'testsrc2=s=1280x720', '-frames:v', '1', os.path.join(root, 'video.jpg'))
    world = os.path.join(root, 'World')
    os.makedirs(world)
    for i, name in enumerate(WORLD):
        run('-f', 'lavfi', '-i', 'sine=frequency=300:duration=9', '-c:a', 'libmp3lame', '-b:a', '64k', os.path.join(world, f'{name}.mp3'))
    os.makedirs(os.path.join(root, 'World covers'))
    for i, (title, artist, album) in enumerate([('أغنية البحر', 'فرقة الميناء', 'المد والجزر'), ('海のうた', '港の楽団', '潮の本'), ('सागर', 'तट वाले', 'लहर')]):
        run('-f', 'lavfi', '-i', 'sine=frequency=300:duration=9', '-c:a', 'libmp3lame', '-b:a', '64k', '-metadata', 'title=' + title, '-metadata', 'artist=' + artist,
            '-metadata', 'album=' + album, os.path.join(root, 'World covers', f'{i + 1}.mp3'))
    with open(os.path.join(root, 'World', WORLD[5] + '.lrc'), 'w', encoding='utf-8') as f:
        f.write(''.join(f'[00:0{i}.00]{line}\n' for i, line in enumerate([WORLD[0][:10], *WORLD[1:8]])))
    shows = os.path.join(root, 'Shows', 'Tidewater', 'Season 1')
    os.makedirs(shows)
    for i, part in enumerate(['The Ferry', 'High Water', 'Lanterns']):
        name = os.path.join(shows, f'Tidewater S01E{i + 1:02} {part}')
        with open(name + '.en.srt', 'w') as f:
            f.write('1\n00:00:00,000 --> 00:01:20,000\nThe tide turns at six.\n')
        run('-f', 'lavfi', '-i', f'testsrc2=size=640x360:rate=12:duration=80,hue=h={i * 90}', '-f', 'lavfi', '-i', 'sine=frequency=300:duration=80', '-f', 'lavfi', '-i',
            'sine=frequency=500:duration=80', '-map', '0', '-map', '1', '-map', '2', '-metadata:s:a:0', 'language=eng', '-metadata:s:a:1', 'language=fra',
            *video, '-c:a', 'aac', '-b:a', '48k', name + '.mkv')
    with ThreadPoolExecutor(4) as pool:
        for r in pool.map(lambda a: subprocess.run(a, capture_output=True, text=True), jobs):
            if r.returncode:
                sys.exit('ffmpeg: ' + r.stderr)


def write_later(state, rule, done):
    """An author saves a file while the player runs: "<file> has <words> => <other file>=<text>"."""
    when, then = rule.split(' => ', 1)
    name, words = when.split(' has ', 1)
    target, text = then.split('=', 1)
    while not done.wait(0.05):
        p = os.path.join(state, name)
        if os.path.isfile(p) and words in open(p, encoding='utf-8', errors='replace').read():
            with open(os.path.join(state, target), 'w', encoding='utf-8') as f:
                f.write(text.replace('|', '\n'))
            return


def main():
    keep, ffmpeg = option('--keep'), option('--ffmpeg')
    expect_encoder = option('--expect-encoder')
    sys.stdout.reconfigure(errors='replace')      # a log file can't show every name
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    build = os.path.abspath(sys.argv[1])
    programs, end = (os.path.join(build, 'bin', 'Release'), '.exe') if os.name == 'nt' else (os.path.join(build, 'bin'), '')
    bare, app = os.path.join(programs, 'bare' + end), os.path.join(programs, 'ConquerorPlayer' + end)
    scripts = [os.path.abspath(s) for s in sys.argv[2:]] or sorted(glob.glob(os.path.join(HERE, '..', 'tests', 'bare_player', '*.test')))
    shots = os.path.join(build, 'bare-player')
    os.makedirs(shots, exist_ok=True)
    top = keep or tempfile.mkdtemp(prefix='conqueror-player-')
    media = os.path.join(top, 'media')
    if not os.path.isdir(media):
        make_media(media, ffmpeg or find_ffmpeg(build))

    server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Databases)
    with open(os.path.join(media, 'Paper Suns.png'), 'rb') as f:
        server.picture = f.read() + b'\0' * 4096
    server.polls = {}
    server.thumbnails = [open(os.path.join(media, n), 'rb').read() for n in ('video.jpg', 'album.jpg')]
    threading.Thread(target=server.serve_forever, daemon=True).start()

    def run(script):
        head = {}
        with open(script, encoding='utf-8') as f:
            for line in f:
                if line.startswith('# ') and ':' in line:
                    key, value = line[2:].split(':', 1)
                    head.setdefault(key.strip(), []).append(value.strip())
        if 'export' in head and os.name != 'nt' and not (os.getenv('DISPLAY') or os.getenv('WAYLAND_DISPLAY')):
            return 0, 'note: the export renderer needs a display'
        with tempfile.TemporaryDirectory(prefix='run-', dir=top, ignore_cleanup_errors=True) as root:
            state, files = os.path.join(root, 'state'), os.path.join(root, 'media')
            os.makedirs(state)
            shutil.copytree(media, files)          # a script can write to the files
            with open(os.path.join(state, 'player-visualiser.conf'), 'w') as f:
                f.write('style=off\n')             # it moves all the time
            for s in head.get('state', []):
                name, text = s.split('=', 1)
                os.makedirs(os.path.dirname(os.path.join(state, name)), exist_ok=True)
                with open(os.path.join(state, name), 'w', encoding='utf-8') as f:
                    f.write(text.replace('{many}', '|'.join(['{media}/Loose/Unknown Song.mp3'] * 3000)).replace('|', '\n').replace('{media}', files).replace('{events}', '\n'.join(f'{i + 1:x} {i % 9 + 1:016x} s 100 100 e {i % 24} 0' for i in range(200))))
            env = {**os.environ, 'CONQUEROR_STATE_DIR': state, 'MPV_HOME': os.path.join(root, 'mpv'), 'CONQUEROR_WEB_SERVER': '' if 'offline' in head else f'http://127.0.0.1:{server.server_port}'}
            for x in head.get('script', []):       # "# script: name.lua=code", a script of the user for mpv
                name, code = x.split('=', 1)
                os.makedirs(os.path.join(root, 'mpv', 'scripts'), exist_ok=True)
                with open(os.path.join(root, 'mpv', 'scripts', name), 'w') as f:
                    f.write(code)
            env['CONQUEROR_YTDLP'] = os.path.join(programs, 'no-yt-dlp')
            env['CONQUEROR_VIS_PICTURES'] = os.path.join(root, 'pictures')
            if 'pictures' in head:
                os.makedirs(env['CONQUEROR_VIS_PICTURES'])
                for name, source in (('face.jpg', 'video.jpg'), ('figure.jpg', 'album.jpg')):
                    shutil.copy(os.path.join(media, source), os.path.join(env['CONQUEROR_VIS_PICTURES'], name))
            env.pop('CONQUEROR_ACOUSTID_KEY', None)
            if 'export' in head:
                encoder = ffmpeg or find_ffmpeg(build)
                env['CONQUEROR_FFMPEG'] = encoder
                subprocess.run([encoder, '-v', 'error', '-f', 'lavfi', '-i', 'sine=frequency=64:duration=0.5',
                                '-af', 'tremolo=f=4:d=0.95', os.path.join(files, 'Pulse ü.wav')], check=True)
            if 'webp' in head:
                with open(os.path.join(state, 'stone.webp'), 'wb') as f:
                    f.write(base64.b64decode('UklGRh4AAABXRUJQVlA4TBEAAAAvCMADAAdQqKKUu/+BiOh/AAA='))      # 9 x 16 pixels, blue
            if 'sound' in head:
                env.update(CONQUEROR_ACOUSTID_KEY='testkey', CONQUEROR_FFMPEG=ffmpeg or find_ffmpeg(build))
            if 'youtube' in head:
                env.update(CONQUEROR_YTDLP=os.path.join(programs, 'ytdlp_stub' + end), YTDLP_STUB_DIR=os.path.join(state, 'youtube'))
                make_youtube(env['YTDLP_STUB_DIR'])
            with open(script, encoding='utf-8') as f:
                text = ('expect #play\n' if any(head.get('open', [])) else '') + f.read().replace('{media}', files.replace('\\', '/')).replace('{state}', state.replace('\\', '/'))
            own = os.path.join(root, os.path.basename(script))
            with open(own, 'w', encoding='utf-8') as f:
                f.write(text)
            args = ['--ao=null', '--mute=yes', '--media-controls=no', '--pause', *' '.join(head.get('args', [])).split()]
            opened = [os.path.join(files, p) for p in head.get('open', []) if p]
            done = threading.Event()
            for s in head.get('later', []):
                threading.Thread(target=write_later, args=(state, s, done), daemon=True).start()
            r = subprocess.run([bare, 'test', app, own, '--timeout', '50', '--size', head.get('size', ['1100x700'])[0], *(['--gpu'] if 'gpu' in head else []), '--', *args, '--', *opened], cwd=shots, env=env,
                               capture_output=True, text=True, encoding='utf-8', errors='replace')
            done.set()
            log = r.stdout + r.stderr
            if 'export' in head and not r.returncode:
                movie = os.path.join(state, 'Green ü.mp4')
                if expect_encoder:
                    probe = os.path.join(os.path.dirname(encoder), 'ffprobe' + end)
                    tag = subprocess.run([probe, '-v', 'error', '-select_streams', 'v:0', '-show_entries', 'stream_tags=encoder',
                                          '-of', 'default=nw=1:nk=1', movie], capture_output=True, text=True)
                    if tag.returncode or expect_encoder not in tag.stdout.split():
                        return 1, log + f'\nExpected {expect_encoder}, got {tag.stdout.strip()}. {tag.stderr}'
                # Require both streams. Check the color after a change in the Visualizer tab.
                check = subprocess.run([encoder, '-v', 'error', '-xerror', '-i', movie, '-map', '0:a', '-f', 'null', '-',
                                        '-map', '0:v', '-vf', 'scale=64:36', '-pix_fmt', 'rgb24', '-f', 'rawvideo', '-'], capture_output=True)
                rgb = check.stdout
                if 'video' in head:
                    probe = os.path.join(os.path.dirname(encoder), 'ffprobe' + end)
                    size = subprocess.run([probe, '-v', 'error', '-select_streams', 'v:0', '-show_entries', 'stream=width,height',
                                           '-of', 'csv=p=0:s=x', movie], capture_output=True, text=True).stdout.strip()
                    if size != head['video'][0]:
                        return 1, log + f"\nExpected a video of {head['video'][0]}, got {size}."
                frames = 30 if 'video' in head else 15       # 0.5 seconds at 60 or 30 frames a second
                if check.returncode or len(rgb) != frames * 64 * 36 * 3 or sum(rgb[1::3]) <= max(sum(rgb[0::3]), sum(rgb[2::3])):
                    return 1, log + '\nExpected green frames and sound. ' + check.stderr.decode(errors='replace')
                if glob.glob(os.path.join(state, '*.part')) or os.path.exists(os.path.join(state, 'Canceled.mp4')):
                    return 1, log + '\nAn incomplete video remains.'
            for want in head.get('file', []) if r.returncode == 0 else []:      # "# file: player-queue.m3u8 has Low Tide", or "matches" and a pattern
                name, how, words = re.split(' (has|matches) ', want, maxsplit=1)
                p = os.path.join(state, name.replace('{media}', files))
                got = open(p, encoding='utf-8').read() if os.path.isfile(p) else ''
                if not re.search(words, got) if how == 'matches' else words not in got:
                    return 1, log + f'\n{name} does not have "{words}":\n{got[:1500]}'
            return r.returncode, log

    bad = 0
    # The names from the sound need the fingerprints of ffmpeg. The one of Arch Linux makes none.
    sound = [s for s in scripts if '# sound: yes' in open(s, encoding='utf-8').read()]
    if sound and 'Muxer chromaprint' not in subprocess.run([ffmpeg or find_ffmpeg(build), '-hide_banner', '-h', 'muxer=chromaprint'], capture_output=True, text=True).stdout:
        for s in sound:
            print('left out ' + os.path.basename(s) + ': this ffmpeg has no chromaprint')
            scripts.remove(s)
    with ThreadPoolExecutor(4) as pool:
        for script, (code, text) in zip(scripts, pool.map(run, scripts)):
            print(('passed  ' if code == 0 else 'FAILED  ') + os.path.basename(script))
            if code or 'note' in text or '--print' in os.environ.get('PLAYER_TEST', ''):
                print(text.strip()[:6000])
            bad += code != 0
    if not keep:
        shutil.rmtree(top, ignore_errors=True)
    print(f'{len(scripts) - bad} of {len(scripts)} passed')
    return 1 if bad else 0


sys.exit(main())
