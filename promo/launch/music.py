# The soundtrack of the launch video, made from nothing but numpy: a slow loop with a piano, a bass and soft drums, at
# 80 BPM (one bar = 3 s). It is a simple loop on purpose. The cuts of the video do not follow the beat.
# The only sound effect is the typing at the start.
#
#   python promo\launch\music.py out.wav <work folder>\cues.json
import json
import sys

import numpy as np
from scipy.signal import butter, fftconvolve, sosfilt

CUE = json.load(open(sys.argv[2]))   # render.js writes this file from the shots of scenes.js
SR, BEAT, BAR = 48000, .75, 3.0
LEN = CUE['dur']
N = int(round(LEN * SR))
rng = np.random.default_rng(11)
SWING = .045          # the off 16ths come late, as a person plays them


def hz(m):
    return 440 * 2 ** ((m - 69) / 12)


def filt(x, f, kind='low', order=2):
    return sosfilt(butter(order, np.array(f) / (SR / 2), kind, output='sos'), x, axis=0)


def bus():
    return np.zeros((N, 2))


def put(b, t, x, gain=1.0, pan=0.0):
    i = int(max(0, t) * SR)
    x = x[:max(0, N - i)]
    if x.ndim == 1:
        l, r = np.cos((pan + 1) * np.pi / 4), np.sin((pan + 1) * np.pi / 4)
        x = np.stack([x * l, x * r], 1) * 1.2
    b[i:i + len(x)] += x * gain


def human(t, amount=.012):
    return t + rng.normal(0, amount)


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
    t = np.arange(int((dur + .5) * SR)) / SR
    f = hz(m)
    env = np.exp(-t * (1.5 + m / 90)) * np.clip((dur + .08 - t) / .08, 0, 1) * np.clip(t / .003, 0, 1)
    body = np.sin(2 * np.pi * f * t + (1.1 * vel) * np.exp(-t * 3.2) * np.sin(2 * np.pi * f * 1.001 * t))
    tine = np.sin(2 * np.pi * f * t + .55 * vel * np.exp(-t * 14) * np.sin(2 * np.pi * f * 14 * t))
    x = (body * .7 + tine * .4) * env * vel
    trem = .16 * np.sin(2 * np.pi * 4.6 * t + rng.uniform(0, 6))
    return np.stack([x * (1 + trem), x * (1 - trem)], 1) * .34


def bass(m, dur, vel=1.0, dirt=1.4):
    t = np.arange(int((dur + .05) * SR)) / SR
    f = hz(m) * (1 + .015 * np.exp(-t * 45))
    ph = 2 * np.pi * np.cumsum(f) / SR
    saw = sum(np.sin(ph * k) / k * np.exp(-t * (1.5 * k)) for k in range(1, 9))
    x = np.sin(ph) * .75 + saw * .42
    env = np.clip(t / .004, 0, 1) * np.exp(-t * 2.1) * np.clip((dur - t) / .03, 0, 1)
    return np.tanh(x * env * vel * dirt) * .62


def pluck(m, dur=.35, vel=1.0):
    t = np.arange(int((dur + .3) * SR)) / SR
    f = hz(m)
    x = np.sin(2 * np.pi * f * t + 1.8 * np.exp(-t * 26) * np.sin(2 * np.pi * f * 4 * t))
    x += .35 * np.sin(2 * np.pi * f * 2 * t) * np.exp(-t * 9)
    return x * np.exp(-t * 7.5) * np.clip(t / .002, 0, 1) * vel * .3


# ---- the loop --------------------------------------------------------------------------------------------------
CH = [([53, 57, 60, 64], 38), ([53, 57, 59, 64], 43), ([52, 55, 59, 62], 36), ([55, 61, 65, 69], 33)]
MEL = [[(2, 69), (6, 72), (8, 74)], [(4, 71), (10, 74)], [(2, 67), (6, 71), (8, 74), (12, 71)], [(4, 73), (8, 69)]]
drums, tops, chords, low, lead, fx = (bus() for _ in range(6))
kicks = []
K, C = kick(), clap()


def bar(t0, b, beat=True, tune=False, soft=1.0):
    """One bar of the loop. The song stops at `stop`."""
    at = lambda s: t0 + s * BEAT / 4 + (SWING if s % 2 else 0)
    notes, root = CH[b % 4]
    for s, d in ((0, 8), (10, 5)):
        t = human(at(s))
        for j, m in enumerate(notes):
            put(chords, t + j * .014, keys(m, d * BEAT / 4, rng.uniform(.6, .9)), .7 * soft)
    for s, iv, d in ((0, 0, 5), (7, 0, 2), (10, 7, 3)):
        put(low, human(at(s), .006), bass(root + iv, d * BEAT / 4, rng.uniform(.75, .95), 1.0), .8 * soft)
    if beat:
        for s in (0, 7, 10) if b % 2 else (0, 10):
            put(drums, human(at(s), .005), K, .75)
            kicks.append(at(s))
        for s in (4, 12):
            put(drums, human(at(s), .008), filt(C, 3200), .42 * rng.uniform(.85, 1.1), .08)
        for s in range(0, 16, 2):
            put(tops, human(at(s), .006), hat(), .1 * rng.uniform(.5, 1.15), .2)
        if b % 4 == 3:
            put(tops, human(at(15)), rim(), .1, -.3)
    if tune:
        for s, m in MEL[b % 4]:
            put(lead, human(at(s)), pluck(m, .5, rng.uniform(.6, .9)), .75, rng.uniform(-.15, .2))


# The loop starts with the title and stops for the question. It comes back with the answer and ends on the end card.
t, b = CUE['title'], 0
while t < CUE['quiet'] - .2:
    bar(t, b, beat=b > 0 and b % 12 != 11, tune=b % 8 > 3)
    t, b = t + BAR, b + 1
t, b = CUE['back'], 0
last = CUE['dur'] - 4.2
while t + BAR <= last + .3:
    bar(t, b, beat=b > 0)
    t, b = t + BAR, b + 1
for j, m in enumerate((36, 52, 55, 59, 62, 67)):
    put(chords, t + j * .05, keys(m + (12 if j == 0 else 0), 3.4, .8), .75)
put(low, t, bass(36, 1.8, .8, 1.0), .8)

# ---- the keyboard ----------------------------------------------------------------------------------------------
for k in CUE['keys']:
    n = np.arange(int(.05 * SR)) / SR
    f = rng.uniform(1500, 2300)
    x = filt(rng.normal(0, 1, len(n)), [f * .6, f * 1.8], 'band') * np.exp(-n * 160) + .35 * np.sin(2 * np.pi * 185 * n) * np.exp(-n * 95)
    put(fx, k, x, .3 * rng.uniform(.6, 1.0), rng.uniform(-.25, .25))

# ---- mix -------------------------------------------------------------------------------------------------------
duck = np.ones(N)
for k in kicks:
    i = int(k * SR)
    n = np.arange(max(0, min(int(.26 * SR), N - i))) / SR
    duck[i:i + len(n)] = np.minimum(duck[i:i + len(n)], 1 - .25 * np.exp(-n * 11))
duck = duck[:, None]
ir_t = np.arange(int(1.2 * SR)) / SR
ir = filt(rng.normal(0, 1, (len(ir_t), 2)), [350, 5000], 'band') * np.exp(-ir_t * 5)[:, None]
ir /= np.sqrt((ir ** 2).sum(0))
send = chords * .5 + lead * .8 + drums * .05
wet = np.stack([fftconvolve(send[:, c], ir[:, c])[:N] for c in (0, 1)], 1)
music = filt(drums * .8 + tops * .8 + chords * .95 * duck + filt(low, 900) * .9 * duck + lead * .7 + wet * .22, 7500)

# The music fades in half a second at the question, as when a person cuts the track there.
tt = np.arange(N) / SR
music *= np.where((tt > CUE['quiet']) & (tt < CUE['back'] - .02), np.exp(-np.clip(tt - CUE['quiet'], 0, 9) * 7), 1)[:, None]

out = filt(music + fx, 28, 'high')
out = np.tanh(out * 1.05) / np.tanh(1.05)
out *= np.clip((LEN - tt) / 1.2, 0, 1)[:, None]
out *= .89 / np.abs(out).max()

if __name__ == '__main__':
    from scipy.io import wavfile
    wavfile.write(sys.argv[1], SR, (out * 32767).astype(np.int16))
    print('ok', len(out) / SR)
