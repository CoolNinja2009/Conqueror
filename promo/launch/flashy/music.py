# The soundtrack of the flashy version, made from nothing but numpy. All times here are script times: 120 BPM, one bar = 2 s.
# put() makes the time of the video from them, as warp() in scenes.js does: SLOW times longer (109 BPM), and at each hold the
# half bar before it plays again, without the melody.
# Each sound effect plays one time only: the typing at the start, one whoosh before the title, one tape rewind.
#
#   python promo\launch\flashy\music.py out.wav <work folder>\cues-flashy.json
import json
import sys

import numpy as np
from scipy.signal import butter, fftconvolve, sosfilt

SR, BEAT, BAR = 48000, .5, 2.0
CUES = json.load(open(sys.argv[2]))   # render.js writes this file
SLOW, HOLDS = CUES['slow'], {}
for b_, n_ in CUES['holds']:
    HOLDS[b_] = HOLDS.get(b_, 0) + n_
LEN = CUES['dur']
N = int(LEN * SR)
rng = np.random.default_rng(11)
SWING = .022          # the off 16ths come late, as a person plays them


def hz(m):
    return 440 * 2 ** ((m - 69) / 12)


def filt(x, f, kind='low', order=2):
    return sosfilt(butter(order, np.array(f) / (SR / 2), kind, output='sos'), x, axis=0)


def bus():
    return np.zeros((N, 2))


def at(t):
    """The time in the video of a script time. The .05 keeps a note that a person plays early in its own bar."""
    return (t + sum(n for b, n in HOLDS.items() if t + .05 >= b)) * SLOW


def places(t, again=True):
    out = [at(t)]
    for b, n in HOLDS.items():
        if again and b - 1 <= t + .05 < b:
            out += [at(t) + (k + 1) * SLOW for k in range(n)]
    return out


def put(b, t, x, gain=1.0, pan=0.0):
    if x.ndim == 1:
        l, r = np.cos((pan + 1) * np.pi / 4), np.sin((pan + 1) * np.pi / 4)
        x = np.stack([x * l, x * r], 1) * 1.2
    for p in places(t, not (b is lead or b is fx or (b is dirty and t > 81))):
        i = int(max(0, p) * SR)
        y = x[:max(0, N - i)]
        b[i:i + len(y)] += y * gain


def human(t, amount=.005):
    return t + rng.normal(0, amount)


def step(bar, s16):
    return bar * BAR + s16 * BEAT / 4 + (SWING if s16 % 2 else 0)


# ---- instruments -----------------------------------------------------------------------------------------------
def kick():
    t = np.arange(int(.38 * SR)) / SR
    f = 47 + 120 * np.exp(-t * 38)
    x = np.sin(2 * np.pi * np.cumsum(f) / SR) * np.exp(-t * 9)
    x += filt(rng.normal(0, 1, len(t)), 3500, 'high') * np.exp(-t * 400) * .25
    return np.tanh(x * 1.7) * .8


def clap():
    t = np.arange(int(.32 * SR)) / SR
    e = sum(np.where(t >= d, np.exp(-(t - d) * 170), 0) for d in (0, .011, .021)) + np.where(t >= .029, np.exp(-(t - .029) * 21), 0)
    return filt(rng.normal(0, 1, len(t)), [900, 5200], 'band') * e * .55


def hat(open_=False):
    t = np.arange(int((.24 if open_ else .06) * SR)) / SR
    x = sum(np.sign(np.sin(2 * np.pi * f * t + p)) for f, p in zip((3170, 4310, 5480, 6790, 8210), rng.uniform(0, 6, 5)))
    x = filt(x * .15 + rng.normal(0, .5, len(t)), 7800, 'high', 4)
    return x * np.exp(-t * (15 if open_ else 75))


def rim():
    t = np.arange(int(.07 * SR)) / SR
    return (np.sin(2 * np.pi * 1720 * t) + .6 * np.sin(2 * np.pi * 820 * t)) * np.exp(-t * 95)


def keys(m, dur, vel=1.0):
    """An electric piano: two FM pairs and a slow tremolo."""
    dur *= SLOW
    t = np.arange(int((dur + .5) * SR)) / SR
    f = hz(m)
    env = np.exp(-t * (1.5 + m / 90)) * np.clip((dur + .08 - t) / .08, 0, 1) * np.clip(t / .003, 0, 1)
    body = np.sin(2 * np.pi * f * t + (1.1 * vel) * np.exp(-t * 3.2) * np.sin(2 * np.pi * f * 1.001 * t))
    tine = np.sin(2 * np.pi * f * t + .55 * vel * np.exp(-t * 14) * np.sin(2 * np.pi * f * 14 * t))
    x = (body * .7 + tine * .4) * env * vel
    trem = .16 * np.sin(2 * np.pi * 4.6 * t + rng.uniform(0, 6))
    return np.stack([x * (1 + trem), x * (1 - trem)], 1) * .34


def bass(m, dur, vel=1.0, dirt=1.4):
    dur *= SLOW
    t = np.arange(int((dur + .05) * SR)) / SR
    f = hz(m) * (1 + .015 * np.exp(-t * 45))
    ph = 2 * np.pi * np.cumsum(f) / SR
    saw = sum(np.sin(ph * k) / k * np.exp(-t * (1.5 * k)) for k in range(1, 9))
    x = np.sin(ph) * .75 + saw * .42
    env = np.clip(t / .004, 0, 1) * np.exp(-t * 2.1) * np.clip((dur - t) / .03, 0, 1)
    return np.tanh(x * env * vel * dirt) * .62


def pluck(m, dur=.35, vel=1.0):
    dur *= SLOW
    t = np.arange(int((dur + .3) * SR)) / SR
    f = hz(m)
    x = np.sin(2 * np.pi * f * t + 1.8 * np.exp(-t * 26) * np.sin(2 * np.pi * f * 4 * t))
    x += .35 * np.sin(2 * np.pi * f * 2 * t) * np.exp(-t * 9)
    return x * np.exp(-t * 7.5) * np.clip(t / .002, 0, 1) * vel * .3


def rage(m, dur):
    """The angry guitar of "rage-prompted": a detuned fifth through too much gain."""
    dur *= SLOW
    t = np.arange(int(dur * SR)) / SR
    x = 0
    for k, d in ((m, 0), (m, .12), (m + 7, -.07), (m + 12, .05)):
        ph = hz(k + d) * t + rng.uniform()
        x = x + (2 * (ph % 1) - 1)
    x = np.tanh(filt(x, [90, 2600], 'band') * 5)
    x = filt(x, 4200) * np.clip(t / .003, 0, 1) * np.clip((dur - t) / .02, 0, 1)
    d = int(.011 * SR)
    return np.stack([x, np.concatenate([np.zeros(d), x[:-d]])], 1) * .2


# ---- the song --------------------------------------------------------------------------------------------------
CH = [([53, 57, 60, 64], 38), ([53, 57, 59, 64], 43), ([52, 55, 59, 62], 36), ([55, 61, 65, 69], 33)]
MEL = [[(0, 69), (3, 72), (6, 74), (8, 76), (11, 74), (14, 72)], [(0, 71), (3, 74), (6, 76), (10, 74)],
       [(0, 67), (3, 71), (6, 74), (8, 76), (11, 79), (14, 76)], [(0, 73), (3, 76), (6, 77), (8, 76), (12, 73)]]
STAB = [(0, 3.2), (3, 1.0), (7, 2.4), (10, 1.0), (13, 1.6)]
BASS = [(0, 0, 2.5), (3, 0, 1), (6, 12, 1), (7, 0, 1.6), (10, 7, 1.2), (12, 0, 1.4), (14, 12, 1), (15, 10, .8)]

drums, tops, chords, low, lead, dirty, fx = (bus() for _ in range(7))
kicks = []
K, C = kick(), clap()


def beat_bar(b, k=True, c=True, h=True, fill=False, oh=True):
    for s in range(16):
        t = step(b, s)
        if k and s % 4 == 0:
            put(drums, t, K, .95)
            kicks.append(t)
        if c and s in (4, 12):
            put(drums, human(t, .003), C, .8 * rng.uniform(.9, 1.05), .05)
        if h and (s % 4 == 2 or rng.random() < .62):
            put(tops, human(t, .003), hat(oh and s % 4 == 2), (.26 if s % 4 == 2 else .15) * rng.uniform(.75, 1.1), .25)
        if h and s in (3, 9, 11):
            put(tops, human(t), rim(), .1 * rng.uniform(.8, 1.2), -.4)
    if fill:
        for s, v in ((10, .5), (11, .6), (13, .7), (14, .85), (15, 1)):
            put(drums, step(b, s), C, .55 * v, -.15)


def chord_bar(b, g=1.0, sus=False, c=None):
    notes, _ = CH[(b if c is None else c) % 4]
    for s, d in ([(0, 14)] if sus else STAB):
        t = human(step(b, s), .004)
        for j, m in enumerate(notes):
            put(chords, t + j * .004, keys(m + (12 if m < 55 else 0), d * BEAT / 4, rng.uniform(.75, 1.0)), g * .62)


def bass_bar(b, g=1.0, simple=False, c=None):
    _, root = CH[(b if c is None else c) % 4]
    for s, iv, d in (BASS[:1] + BASS[3:4] if simple else BASS):
        put(low, human(step(b, s), .003), bass(root + iv, d * BEAT / 4, rng.uniform(.85, 1)), g)


def lead_bar(b, g=1.0, up=0, c=None):
    for s, m in MEL[(b if c is None else c) % 4]:
        put(lead, human(step(b, s), .005), pluck(m + up, vel=rng.uniform(.8, 1.05)), g, rng.uniform(-.2, .3))


def arp_bar(b, g=.5, c=None):
    notes, _ = CH[(b if c is None else c) % 4]
    seq = [notes[i % 4] + 24 + (12 if i % 8 > 4 else 0) for i in (0, 1, 2, 3, 1, 2, 3, 5, 0, 2, 1, 3, 2, 5, 3, 1)]
    for s, m in enumerate(seq):
        put(lead, human(step(b, s), .003), pluck(m, .15, rng.uniform(.5, .95)), g, np.sin(s * .8) * .7)


for b in range(45):
    if b < 3:                       # 0 s: a quiet room
        chord_bar(b, .9)
        beat_bar(b, c=b > 0, h=b > 1)
        bass_bar(b, .7, True)
    elif b == 3:                    # 6 s: the build to the title
        chord_bar(b, 1)
        beat_bar(b, k=False, fill=True)
    elif b == 4:                    # 8 s: the title
        chord_bar(b); beat_bar(b); bass_bar(b)
    elif b == 5:                    # 10 s: the old way. The band waits for the copy
        chord_bar(b, .7, sus=True); beat_bar(b, k=False, c=False, oh=False); bass_bar(b, .8, True)
    elif b == 6:                    # 12 s: the last bad number, then the click
        chord_bar(b, .9); beat_bar(b, k=False, c=False, fill=True); bass_bar(b, .8, True)
    elif b == 7:                    # 14 s: 40 files in one moment
        chord_bar(b); beat_bar(b, fill=True); bass_bar(b); arp_bar(b, .4)
    elif b < 12:                    # 16 s: the number, then the last video plays
        chord_bar(b); beat_bar(b, fill=b == 11); bass_bar(b); lead_bar(b); arp_bar(b, .25)
    elif b < 14:                    # 24 s: the old projects. The drums sit down for a moment
        chord_bar(b, .85, sus=b == 12); beat_bar(b, c=False, h=b > 12, oh=False); bass_bar(b, .9, b == 12); arp_bar(b, .35)
    elif b == 14:                   # 28 s: the number falls into a seed, and at 29 s the seed lands
        bass_bar(b, .8, True)
        for s, m in enumerate((93, 88, 84, 81, 76, 72, 69, 64)):
            put(lead, step(b, 0) + s * .07, pluck(m, .16, 1), .9, .6 - s * .16)
        put(drums, 29.0, K, 1); kicks.append(29.0)
        for s, m in ((9, 81), (10, 88)):
            put(lead, step(b, s), pluck(m, .4, .9), 1)
        for s, v in ((12, .6), (13, .7), (14, .85), (15, 1)):
            put(drums, step(b, s), C, .55 * v, -.15)
    elif b == 15:                   # 30 s: the seeds
        chord_bar(b); beat_bar(b, fill=True); bass_bar(b); lead_bar(b); arp_bar(b, .25)
    elif b < 19:                    # 32 s: the address bar and the Tree view
        chord_bar(b); beat_bar(b, c=b > 16); bass_bar(b)
        if b > 16: lead_bar(b, .8)
    elif b < 22:                    # 38 s: Clean
        chord_bar(b, .9, sus=b == 19); beat_bar(b, k=b > 19, c=b > 19); bass_bar(b, 1, b == 19)
        if b > 19: arp_bar(b, .3)
    elif b < 25:                    # 44 s: the wrong file, and Ctrl+Z
        chord_bar(b); beat_bar(b); bass_bar(b)
        if b == 24: lead_bar(b)
    elif b < 27:                    # 50 s: the storage graph
        chord_bar(b, .9); beat_bar(b); bass_bar(b); arp_bar(b, .45)
    elif b < 29:                    # 54 s: the disk manager
        chord_bar(b); beat_bar(b, fill=b == 28); bass_bar(b); lead_bar(b, .9, 12)
    elif b < 32:                    # 58 s: Git
        chord_bar(b, .85); beat_bar(b, c=b > 29, fill=b == 31); bass_bar(b); arp_bar(b, .55)
    elif b < 36:                    # 64 s: the short clips
        chord_bar(b); beat_bar(b); bass_bar(b); lead_bar(b, 1, 12 if b > 33 else 0)
    elif b < 38:                    # 72 s: the appearances
        chord_bar(b); beat_bar(b, fill=b == 37); bass_bar(b); lead_bar(b, .8); arp_bar(b, .3)
    elif b == 38:                   # 76 s: "is it vibecoded slop?" Almost nothing plays
        put(low, step(b, 0), bass(38, .5), .8)
        put(tops, step(b, 8), rim(), .22); put(tops, step(b, 12), rim(), .22); put(tops, step(b, 14), rim(), .16)
    elif b == 39:                   # 78 s: silence, then "no." at 79 s
        put(drums, 79.0, K, 1.1); put(drums, 79.0, C, .9); put(dirty, 79.0, rage(38, .42), 1.0); kicks.append(79.0)
    elif b == 40:                   # 80 s: rage-prompted craft
        beat_bar(b, h=True, oh=True)
        for s, m, d in ((0, 38, .3), (3, 38, .12), (4, 41, .22), (7, 38, .12), (8, 43, .3), (11, 44, .12), (12, 43, .2), (14, 41, .2)):
            put(dirty, step(b, s), rage(m, d), 1.15)
            put(low, step(b, s), bass(m - 0, d, 1, 3), .7)
    elif b == 41:                   # 82 s: the app has another opinion
        chord_bar(2, 0)
        for s, m in ((0, 76), (3, 74), (6, 71), (8, 67)):
            put(lead, step(b, s), pluck(m, .4), 1.2)
        for m in (52, 59, 62, 67):
            put(chords, step(b, 8), keys(m, 1.0, .8), .6)
        beat_bar(b, k=False, c=False)
    elif b < 44:                    # 84 s: the end card. The chords lead to the last one
        beat_bar(b, fill=b == 43)
        for f, g in ((chord_bar, 1.0), (bass_bar, 1.0), (lead_bar, 1.0), (arp_bar, .2)):
            f(b, g, c=b - 9)
    else:                           # 88 s: the last chord
        put(drums, 88.0, K, 1.0); put(drums, 88.0, C, .7); kicks.append(88.0)
        for j, m in enumerate((48, 55, 59, 64, 67, 71, 74)):
            put(chords, 88.0 + j * .018, keys(m, 3.2, .95), .62)
        put(low, 88.0, bass(36, 1.6), 1.0)

# ---- effects, one time each ------------------------------------------------------------------------------------
for t in CUES['keys']:              # each click is on its letter
    n = np.arange(int(.05 * SR)) / SR
    f = rng.uniform(1500, 2300)
    x = filt(rng.normal(0, 1, len(n)), [f * .6, f * 1.8], 'band') * np.exp(-n * 160) + .35 * np.sin(2 * np.pi * 185 * n) * np.exp(-n * 95)
    put(fx, t, x, .34 * rng.uniform(.6, 1.0), rng.uniform(-.25, .25))

w = np.arange(int(.95 * SLOW * SR)) / SR / (.95 * SLOW)
noise = rng.normal(0, 1, (len(w), 2))
air = np.zeros_like(noise)
for lo, hi, a, z in ((300, 900, 0, .5), (900, 2600, .3, .85), (2600, 7000, .6, 1.0)):
    air += filt(noise, [lo, hi], 'band') * (np.sin(np.pi * np.clip((w - a) / (z - a), 0, 1)) ** 2)[:, None]
put(fx, 7.12, air * (w ** 1.6)[:, None], .4)

# ---- mix -------------------------------------------------------------------------------------------------------
duck = np.ones(N)
for t in (p for k in kicks for p in places(k)):
    i = int(t * SR)
    n = np.arange(min(int(.26 * SR), N - i)) / SR
    duck[i:i + len(n)] = np.minimum(duck[i:i + len(n)], 1 - .5 * np.exp(-n * 11))
duck = duck[:, None]

ir_t = np.arange(int(1.7 * SR)) / SR
ir = filt(rng.normal(0, 1, (len(ir_t), 2)), [350, 7000], 'band') * np.exp(-ir_t * 3.6)[:, None]
ir /= np.sqrt((ir ** 2).sum(0))
send = chords * .5 + lead * .8 + drums * .05 + tops * .15 + dirty * .15
wet = np.stack([fftconvolve(send[:, c], ir[:, c])[:N] for c in (0, 1)], 1)
d = int(.375 * SLOW * SR)                  # a dotted eighth echo on the lead
echo = np.zeros_like(lead)
for k in (1, 2, 3):
    e = np.zeros_like(lead)
    e[d * k:] = lead[:-d * k] * .38 ** k
    echo += e[:, ::-1] if k % 2 else e

music = drums * .82 + tops * .8 + chords * .95 * duck + filt(low, 1900) * .9 * duck + lead * .72 + echo * .6 + wet * .3 * duck + dirty

# The first six seconds sound as if they come from the next room. The filter opens at the title.
tt = np.arange(N) / SR
mix = np.clip((tt - at(6.0)) / (1.9 * SLOW), 0, 1)[:, None] ** 2
music = filt(filt(music, 420), 700) * .8 * (1 - mix) + music * mix
music *= np.clip(tt / .4, 0, 1)[:, None]

# Silence before the title and before "no.".
for a, z in ((7.82, 8.0), (78.0, 78.995)):
    g = np.ones(N)
    i, j = int(at(a) * SR), int(at(z) * SR)
    g[i:j] = np.exp(-np.arange(j - i) / SR * 45)
    music *= g[:, None]

# Ctrl+Z at 47.5 s: the tape goes back for one second.
a, z = int(at(47.5) * SR), int(at(48.5) * SR)
span = z - a
pos = np.cumsum(np.interp(np.linspace(0, 1, span), [0, .12, .5, .9, 1], [1.0, -1.2, -3.6, -2.2, -.4]))
src = np.clip(a + pos, 0, N - 1).astype(int)
rew = filt(music[src], 5200)
rew *= np.interp(np.linspace(0, 1, span), [0, .04, .85, 1], [1, .85, .8, 0])[:, None]
music[a:z] = rew

out = music + fx
out = filt(out, 28, 'high')
out = np.tanh(out * 1.05) / np.tanh(1.05)
out *= np.clip((LEN - tt) / 1.6, 0, 1)[:, None]
out *= .89 / np.abs(out).max()

if __name__ == '__main__':
    from scipy.io import wavfile
    wavfile.write(sys.argv[1], SR, (out * 32767).astype(np.int16))
    print('ok', len(out) / SR)
