"""dataset.py: makes the training data set of the "What you are" classifier.

No data set of real disks with a known title exists, so this script makes one. A profile is the raw result of a
scan (see spec.py). The script draws one to three titles for a person, mixes what those titles put on a disk
with the files that all persons have, and adds noise. The label is the weight of each title in the mix.

Usage:
  python dataset.py [--n 400000] [--seed 7] [--out data] [--jobs 12]

Output (in --out, not in Git):
  shard-NNN.npz   x: float16 inputs (the same values that persona_features() makes in C), y: float16 shares,
                  z: 1 for each title that applies to the person
  sample.jsonl    the first 300 raw profiles as readable text
"""
import argparse
import json
import math
import os
from multiprocessing import Pool

import numpy as np

import spec

spec.check()

GID = [g[0] for g in spec.GROUPS]
GI = {g: i for i, g in enumerate(GID)}
GSIZE = np.array([g[2] for g in spec.GROUPS])            # mean size of a file in MB
WORDS = spec.name_words()
WI = {w: i for i, w in enumerate(WORDS)}
CWORDS = spec.commit_words()
CI = {w: i for i, w in enumerate(CWORDS)}
APPS = spec.app_phrases()
AI = {a: i for i, a in enumerate(APPS)}
SID = [s[0] for s in spec.SCALARS]
SI = {s: i for i, s in enumerate(SID)}
TID = spec.title_ids()
TI = {t: i for i, t in enumerate(TID)}
NG, NW, NC, NA, NS, NT = len(GID), len(WORDS), len(CWORDS), len(APPS), len(SID), len(TID)
NIN = 3 * NG + NW + NC + NA + NS

LEX_IDX = {k: np.array([WI[w] for w in v.split()]) for k, v in spec.LEX.items()}
CLEX_IDX = {k: np.array([CI[w] for w in v.split()]) for k, v in spec.CLEX.items()}
APP_IDX = {k: np.array([AI[p.strip()] for p in v.split("|") if p.strip()]) for k, v in spec.APPS.items()}

# Groups that count folders, not files.
DIR_GROUPS = np.array([GI["dep_dir"], GI["app_install"], GI["game_install"]])
# Groups that the scanner finds from the name. Such a file is also in the group of its extension.
NAME_GROUPS = np.array([GI["dup"], GI["screenshot"], GI["camera"], GI["episode"]])
CODE_GROUPS = np.array([GI[g] for g in "c_cpp csharp java python js_ts web rust go shell sql lua php_ruby mobile "
                                       "lowlevel shader notebook".split()])

# A title that is the only title of its person.
ALONE = {"minimalist", "newhere"}
# A title that is never the second or third title: it is what stays when no other title applies.
NOT_SECOND = ALONE | {"casual"}

FREQ = np.array([t["freq"] for t in spec.TITLES])
FREQ = FREQ / FREQ.sum()
FREQ2 = np.array([0.0 if t["id"] in NOT_SECOND else t["freq"] for t in spec.TITLES])
FREQ2 = FREQ2 / FREQ2.sum()

# What all persons have: the mean file count of a group on an ordinary disk.
BG_GROUPS = dict(photo=800, camera=300, png=150, pdf=120, worddoc=60, sheet=20, slides=10, text=40, exe=25, archive=30,
                 shortcut=25, video=40, audio=150, screenshot=40, dup=15, partial=1, memeimg=30, log=5, config=10,
                 app_install=6, ebook=2, font=1)
BG_LEX = dict(download=30, dupwords=40, family=25, paperwork=30, office=15, job=4, travel=10, memes=5, gaming=10,
              student=10, cooking=3, musiccollect=20, tv=6, movies=6, photo=6, books=3, notes=5, accounting=8)
BG_APPS = dict(base=0.45, office=0.2, media=0.15, game=0.1)
# Files of programs and games that a scan reads by accident.
POLLUTION = dict(config=300, binary=500, png=300, log=80, text=150, database=10, font=20, wav=60, shader=10, lua=20,
                 web=60, js_ts=120)

WORD_RATE = np.full(NW, 2e-5)        # chance that a file name has the word, for a person without the title
for w in spec.COMMON_WORDS:
    if w in WI:
        WORD_RATE[WI[w]] = 4e-4


def beta(rng, mean, conc=12.0):
    mean = min(max(mean, 0.003), 0.997)
    return float(rng.beta(mean * conc, (1 - mean) * conc))


def logn(rng, sigma):
    return float(rng.lognormal(0.0, sigma))


def make_profile(rng):
    """One person. Returns the raw profile and the label."""
    primary = int(rng.choice(NT, p=FREQ))
    # Most persons have one to three titles. Some do many things: their disk has a full amount of files for each.
    k = 1 if TID[primary] in ALONE else int(rng.choice(8, p=[0.30, 0.27, 0.17, 0.10, 0.07, 0.05, 0.03, 0.01])) + 1
    ids = [primary]
    while len(ids) < k:
        j = int(rng.choice(NT, p=FREQ2))
        if j not in ids:
            ids.append(j)
    # The amount of each title comes first: 1 is the full amount of the title, and the first title has the most.
    # The share of a title is its part of the total amount. Thus a second title does not make the first one smaller
    # on the disk: a person with five full hobbies has five times the files, and 20% for each.
    strength = logn(rng, 0.6)                      # how much this person keeps
    part = np.sort(np.concatenate([[1.0], rng.uniform(0.04, 1.0, k - 1) ** 1.6]))[::-1]
    w = part / part.sum()
    acts = [1.6 * pi * strength * logn(rng, 0.35) for pi in part]
    # One title can have many more files than its weight tells: clones of repositories, a mirror, a sample library.
    # The label does not change, so the network learns that a large count of one kind does not remove the other titles.
    bulk = [1.0] * k
    if rng.random() < 0.2:
        bulk[int(rng.integers(k))] = float(rng.uniform(4.0, 40.0))

    gc = np.zeros(NG)
    gb = np.zeros(NG)
    nw = np.zeros(NW)
    cw = np.zeros(NC)
    ap = np.zeros(NA)
    sc = np.zeros(NS)

    pt = spec.TITLES[primary]
    bgm = pt["scal"].get("bg", 1.0) * logn(rng, 0.8)
    partial = rng.random() < 0.1 and TID[primary] not in NOT_SECOND
    if partial:
        bgm *= 0.02                                # a scan of the hobby folders only (a second drive, a fixture)
        small = float(rng.uniform(0.02, 1.0))      # such a folder can be small: some hundred files
        acts = [a * small for a in acts]

    # ---- the files that all persons have
    video_mb = 0.0
    for g, mean in BG_GROUPS.items():
        n = rng.poisson(mean * bgm * logn(rng, 0.8))
        gc[GI[g]] += n
        if g == "video":
            video_mb += n * 80.0 * logn(rng, 0.7)
    if rng.random() < 0.5 * min(1.0, bgm * 3):
        pm = logn(rng, 1.5) * 0.6
        for g, mean in POLLUTION.items():
            if rng.random() < 0.6:
                gc[GI[g]] += rng.poisson(mean * pm * logn(rng, 1.0))
    if rng.random() < 0.3 * min(1.0, bgm * 3):
        gc[GI["game_install"]] += rng.poisson(6 * logn(rng, 0.9))

    # ---- the files of each title
    for t_i, a, bk in zip(ids, acts, bulk):
        t = spec.TITLES[t_i]
        groups = dict(t["groups"])
        if "games" in t["scal"]:
            groups["game_install"] = t["scal"]["games"]
        for n_g, (g, mean) in enumerate(groups.items()):
            if rng.random() < (0.02, 0.1)[n_g] if n_g < 2 else rng.random() < 0.25:
                continue                                   # this person does not have this kind of file
            n = rng.poisson(mean * a * bk * logn(rng, 0.7))
            gc[GI[g]] += n
            if g == "video":
                video_mb += n * t["scal"].get("videomb", 300.0) * logn(rng, 0.5)
        for lex, mean in t["lex"].items():
            idx = LEX_IDX[lex]
            hits = mean * a * bk * logn(rng, 0.6)
            if rng.random() < 0.3:
                hits *= rng.uniform(0.0, 0.15)             # this person gives neutral names to the files
            hits = rng.poisson(hits)
            if hits:
                nw[idx] += rng.multinomial(hits, rng.dirichlet(np.full(len(idx), 0.6)))
        for lex, p in t["apps"].items():
            idx = APP_IDX[lex]
            q = p * min(1.0, 1.2 * a) * 0.6
            ap[idx] = np.maximum(ap[idx], rng.random(len(idx)) < q)

    for lex, mean in BG_LEX.items():
        idx = LEX_IDX[lex]
        hits = rng.poisson(mean * bgm * logn(rng, 0.9))
        if hits:
            nw[idx] += rng.multinomial(hits, rng.dirichlet(np.full(len(idx), 0.6)))
    app_scale = min(1.0, bgm ** 0.3)
    for lex, p in BG_APPS.items():
        idx = APP_IDX[lex]
        ap[idx] = np.maximum(ap[idx], rng.random(len(idx)) < p * app_scale)
    ap = np.maximum(ap, rng.random(NA) < 0.008 * app_scale)       # programs without a reason
    if rng.random() < 0.08:
        ap[:] = 0                                                 # the scan could not read the Start menu

    # ---- sizes
    for g in range(NG):
        if gc[g]:
            gb[g] = gc[g] * GSIZE[g] * logn(rng, 0.6)
    gb[GI["video"]] = video_mb
    file_groups = np.ones(NG, bool)
    file_groups[DIR_GROUPS] = False
    file_groups[NAME_GROUPS] = False
    # files of a type that no group has
    other = float(rng.poisson(gc[file_groups].sum() * 0.3 * logn(rng, 1.0)))
    files = float(gc[file_groups].sum()) + other
    mb = float(gb[file_groups].sum()) + other * 0.5 * logn(rng, 1.0)

    # ---- words that the titles do not explain
    nw += rng.poisson(files * WORD_RATE * rng.lognormal(0.0, 1.0, NW))

    # ---- Git
    repos = 0
    commits = 0.0
    mix = dict(ai=0.0, conv=0.0, merge=0.0, lazy=0.0, subjlen=0.0, night=0.0, weekend=0.0, own=0.0)
    for t_i, a in zip(ids, acts):
        t = spec.TITLES[t_i]
        g = t["git"]
        if not g:
            continue
        r = rng.poisson(g["repos"] * min(a, 2.5) * logn(rng, 0.6))
        if not r:
            continue
        c = float(rng.poisson(g["commits"] * math.sqrt(r + 1) * logn(rng, 0.7)))
        repos += r
        commits += c
        # many repositories on a disk are clones: the user made only a small part of their commits
        own = g["own"] if rng.random() < 0.6 else rng.uniform(0.08, 0.6)
        for key in mix:
            mix[key] += c * (own if key == "own" else g[key])
        for lex, rate in t["clex"].items():
            idx = CLEX_IDX[lex]
            hits = rng.poisson(c * rate * logn(rng, 0.4))
            if hits:
                cw[idx] += rng.multinomial(hits, rng.dirichlet(np.full(len(idx), 0.6)))
    if not repos and rng.random() < 0.06:              # one small repository from a tutorial
        repos = 1
        commits = float(rng.poisson(8) + 1)
        for key, v in dict(ai=0.02, conv=0.02, merge=0.0, lazy=0.6, subjlen=16, night=0.1, weekend=0.3, own=0.9).items():
            mix[key] += commits * v
        for lex, rate in (("generic", 0.5), ("lazy", 0.5)):
            idx = CLEX_IDX[lex]
            hits = rng.poisson(commits * rate)
            if hits:
                cw[idx] += rng.multinomial(hits, rng.dirichlet(np.full(len(idx), 0.6)))
    if commits:
        cw += rng.poisson(commits * 0.004 * rng.lognormal(0.0, 1.0, NC))
        sc[SI["repos"]] = repos
        sc[SI["commits"]] = commits
        for key in ("ai", "conv", "merge", "lazy", "night", "weekend", "own"):
            sc[SI[key]] = beta(rng, mix[key] / commits, 14.0)
        sc[SI["subjlen"]] = max(4.0, rng.normal(mix["subjlen"] / commits, 7.0))

    # ---- scalars
    def over(key, default):
        """The value of the title with the largest weight that sets this scalar."""
        for t_i in ids:
            v = spec.TITLES[t_i]["scal"].get(key)
            if v is not None:
                return v
        return default

    code = float(gc[CODE_GROUPS].sum())
    code_share = code / max(files, 1.0)
    sc[SI["files"]] = files
    sc[SI["bytes"]] = mb
    sc[SI["dirs"]] = files / max(1.5, 10.0 * logn(rng, 0.5))
    depth = over("depth", None)
    sc[SI["depth"]] = max(0.5, rng.normal(depth if depth else 3.2 + 2.5 * code_share, 0.8))
    v = over("desktop", None)
    sc[SI["desktop"]] = round(v * logn(rng, 0.4)) if v else round(25 * logn(rng, 0.9) * min(1.0, bgm ** 0.3))
    v = over("downloads", None)
    sc[SI["downloads"]] = round(v * logn(rng, 0.4)) if v else round(180 * logn(rng, 1.0) * min(1.0, bgm ** 0.3))
    sc[SI["flat"]] = beta(rng, over("flat", 0.12))
    sc[SI["old"]] = beta(rng, over("old", 0.2))
    sc[SI["recent"]] = beta(rng, over("recent", 0.06))
    sc[SI["dated"]] = beta(rng, over("dated", 0.03))
    watched = 0.0
    for t_i, a in zip(ids, acts):
        v = spec.TITLES[t_i]["scal"].get("watched")
        if v:
            watched += rng.poisson(v * a * logn(rng, 0.6))
    if not watched and rng.random() < 0.5:
        watched = rng.poisson(4 * logn(rng, 1.2))
    sc[SI["watched"]] = watched
    sc[SI["watchdone"]] = beta(rng, over("watchdone", 0.5)) if watched else 0.0
    sc[SI["games"]] = gc[GI["game_install"]]
    v = over("apps", None)
    shortcuts = v * logn(rng, 0.3) if v else 60 * logn(rng, 0.6)
    sc[SI["apps"]] = round(max(shortcuts, ap.sum())) if ap.any() or rng.random() < 0.5 else 0
    sc[SI["videomb"]] = video_mb / gc[GI["video"]] if gc[GI["video"]] else 0.0
    sc[SI["drives"]] = 1 + rng.poisson(over("drives", 0.6))
    tests = 0.0
    for t_i, wi in zip(ids, w):
        tests += wi * spec.TITLES[t_i]["scal"].get("tests", 0.0)
    sc[SI["tests"]] = beta(rng, tests, 20.0) if code > 20 and tests else 0.0

    if partial:
        # such a scan has no desktop, no Downloads, no programs and no watch history, and its files can all be new
        ap[:] = 0
        for key in ("desktop", "downloads", "apps", "watched", "watchdone"):
            sc[SI[key]] = 0
        sc[SI["recent"]] = rng.uniform(0.0, 1.0)
        sc[SI["old"]] = rng.uniform(0.0, 1.0 - sc[SI["recent"]])
        sc[SI["flat"]] = 0 if rng.random() < 0.5 else sc[SI["flat"]]

    # ---- the label
    y = np.zeros(NT)
    for t_i, wi in zip(ids, w):
        y[t_i] += wi
    if strength < 0.3 and not partial and TID[primary] not in NOT_SECOND:
        # so little of the hobby is on the disk that the person is mostly an ordinary user
        move = 0.6 * (1.0 - strength / 0.3)
        y *= 1.0 - move
        y[TI["casual"]] += move
    # The second label: 1 for each title that applies to the person, also a small one. The share above divides 100%
    # between the titles, so a second hobby gets a small share. This label does not divide.
    z = np.zeros(NT)
    for t_i, wi, a in zip(ids, w, acts):
        if a >= 0.1 or (partial and t_i == primary):   # a tenth of the full amount and more: the title applies
            z[t_i] = 1.0
    if y[TI["casual"]] >= 0.3:
        z[TI["casual"]] = 1.0
    return dict(gc=gc, gb=gb, nw=nw, cw=cw, ap=ap, sc=sc), y, z


def features(p):
    """The inputs of the network from a raw profile. src/persona.c has the same function (persona_features)."""
    gc, gb, nw, cw, ap, sc = p["gc"], p["gb"], p["nw"], p["cw"], p["ap"], p["sc"]
    files = max(sc[SI["files"]], 1.0)
    mb = max(sc[SI["bytes"]], 1e-6)
    commits = max(sc[SI["commits"]], 1.0)
    x = np.zeros(NIN, np.float32)
    o = 0
    x[o:o + NG] = np.minimum(1.0, np.log1p(gc) / 12.0); o += NG
    x[o:o + NG] = np.sqrt(np.minimum(1.0, gc / files)); o += NG
    x[o:o + NG] = np.sqrt(np.minimum(1.0, gb / mb)); o += NG
    x[o:o + NW] = np.minimum(1.0, np.log1p(nw) / 9.0); o += NW
    x[o:o + NC] = np.sqrt(np.minimum(1.0, cw / commits)); o += NC
    x[o:o + NA] = ap; o += NA
    s = np.zeros(NS)
    s[SI["files"]] = math.log10(1.0 + sc[SI["files"]]) / 7.0
    s[SI["bytes"]] = math.log10(1.0 + sc[SI["bytes"]]) / 8.0
    s[SI["dirs"]] = math.sqrt(min(1.0, sc[SI["dirs"]] / files))
    s[SI["depth"]] = sc[SI["depth"]] / 12.0
    s[SI["desktop"]] = math.log1p(sc[SI["desktop"]]) / 7.0
    s[SI["downloads"]] = math.log1p(sc[SI["downloads"]]) / 10.0
    for key in ("flat", "old", "recent", "dated", "own", "ai", "conv", "merge", "lazy", "night", "weekend",
                "watchdone", "tests"):
        s[SI[key]] = sc[SI[key]]
    s[SI["repos"]] = math.log1p(sc[SI["repos"]]) / 5.0
    s[SI["commits"]] = math.log1p(sc[SI["commits"]]) / 10.0
    s[SI["subjlen"]] = sc[SI["subjlen"]] / 100.0
    s[SI["watched"]] = math.log1p(sc[SI["watched"]]) / 7.0
    s[SI["games"]] = math.log1p(sc[SI["games"]]) / 6.0
    s[SI["apps"]] = math.log1p(sc[SI["apps"]]) / 7.0
    s[SI["videomb"]] = math.log10(1.0 + sc[SI["videomb"]]) / 4.0
    s[SI["drives"]] = sc[SI["drives"]] / 8.0
    x[o:o + NS] = np.clip(s, 0.0, 1.0)
    return x


def readable(p, y):
    top = lambda arr, names, n: {names[i]: int(arr[i]) for i in np.argsort(-arr)[:n] if arr[i] > 0}
    return dict(label={TID[i]: round(float(y[i]), 2) for i in np.argsort(-y)[:4] if y[i] > 0},
                groups=top(p["gc"], GID, 14), words=top(p["nw"], WORDS, 16), commit_words=top(p["cw"], CWORDS, 10),
                apps=[APPS[i] for i in np.flatnonzero(p["ap"])],
                scalars={SID[i]: round(float(p["sc"][i]), 3) for i in range(NS) if p["sc"][i]})


def make_shard(args):
    index, n, seed, out = args
    rng = np.random.default_rng([seed, index])
    x = np.zeros((n, NIN), np.float16)
    y = np.zeros((n, NT), np.float16)
    z = np.zeros((n, NT), np.uint8)
    lines = []
    for i in range(n):
        p, lab, applies = make_profile(rng)
        x[i] = features(p)
        y[i] = lab
        z[i] = applies
        if index == 0 and i < 300:
            lines.append(json.dumps(readable(p, lab)))
    np.savez_compressed(os.path.join(out, f"shard-{index:03d}.npz"), x=x, y=y, z=z)
    if lines:
        with open(os.path.join(out, "sample.jsonl"), "w", encoding="utf-8", newline="\n") as f:
            f.write("\n".join(lines) + "\n")
    return index


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--n", type=int, default=400000)
    ap.add_argument("--seed", type=int, default=7)
    ap.add_argument("--out", default=os.path.join(os.path.dirname(os.path.abspath(__file__)), "data"))
    ap.add_argument("--jobs", type=int, default=max(1, (os.cpu_count() or 4) - 2))
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    per = 10000
    jobs = [(i, min(per, a.n - i * per), a.seed, a.out) for i in range((a.n + per - 1) // per)]
    with Pool(a.jobs) as pool:
        for done in pool.imap_unordered(make_shard, jobs):
            print(f"shard {done + 1} of {len(jobs)}", flush=True)
    print(f"{a.n} profiles, {NIN} inputs, {NT} titles in {a.out}")


if __name__ == "__main__":
    main()
