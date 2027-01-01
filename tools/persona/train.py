"""train.py: trains the network of the "What you are" classifier and writes its weights for the C code.

Usage:
  python dataset.py            (one time: makes tools/persona/data)
  python train.py [--epochs 14]

Output:
  src/persona_table.h      the titles, groups, words and programs (from spec.py)
  src/persona_weights.h    the weights as 8-bit integers with one scale for each layer
  tests/persona_vectors.h  a small number of raw profiles with the expected result, for tests/test_persona.c

The network is a small MLP: inputs -> 192 -> 96 -> two values for each title, with ReLU. The first value is the
share of the title (softmax, the loss is the cross entropy against the weights of the titles in the mix). The
second value tells if the title applies to the person at all (sigmoid): a second hobby has a small share but applies.
"""
import argparse
import glob
import os

import numpy as np
import torch
import torch.nn as nn

import dataset as D
import gen_tables

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
H1, H2 = 192, 96


def load(folder):
    xs, ys, zs = [], [], []
    for f in sorted(glob.glob(os.path.join(folder, "shard-*.npz"))):
        d = np.load(f)
        xs.append(d["x"])
        ys.append(d["y"])
        zs.append(d["z"])
    return np.concatenate(xs), np.concatenate(ys), np.concatenate(zs)


def quantize(w):
    scale = float(np.abs(w).max()) / 127.0
    return np.clip(np.round(w / scale), -127, 127).astype(np.int8), scale


def forward_q(layers, x):
    """The forward pass with the quantized weights, as the C code does it."""
    h = x.astype(np.float32)
    for i, (q, scale, b) in enumerate(layers):
        h = (h @ q.T.astype(np.float32)) * np.float32(scale) + b
        if i < len(layers) - 1:
            h = np.maximum(h, 0)
    share, applies = h[:, :D.NT], h[:, D.NT:]
    share = share - share.max(axis=-1, keepdims=True)
    e = np.exp(share)
    return e / e.sum(axis=-1, keepdims=True), 1.0 / (1.0 + np.exp(-applies))


def c_array(name, ctype, values, per_line=24, fmt="{}"):
    out = [f"static const {ctype} {name}[{len(values)}] = {{"]
    for i in range(0, len(values), per_line):
        out.append("    " + ",".join(fmt.format(v) for v in values[i:i + per_line]) + ",")
    out.append("};")
    return "\n".join(out)


def write_weights(layers, path, note):
    parts = ["/* persona_weights.h: the trained weights of the \"What you are\" network. tools/persona/train.py wrote this",
             " * file. Do not edit it. " + note + " */",
             "#ifndef CONQUEROR_PERSONA_WEIGHTS_H", "#define CONQUEROR_PERSONA_WEIGHTS_H", "",
             f"#define PERSONA_H1 {H1}", f"#define PERSONA_H2 {H2}", ""]
    for i, (q, scale, b) in enumerate(layers, 1):
        parts.append(f"/* layer {i}: {q.shape[0]} rows of {q.shape[1]} weights */")
        parts.append(f"static const float persona_s{i} = {scale:.9g}f;")
        parts.append(c_array(f"persona_w{i}", "signed char", q.reshape(-1).tolist(), 40))
        parts.append(c_array(f"persona_b{i}", "float", b.tolist(), 8, "{:.7g}f"))
        parts.append("")
    parts.append("#endif")
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(parts) + "\n")


def write_vectors(layers, path):
    """Raw profiles in a sparse form, and what the quantized network gives for them."""
    rng = np.random.default_rng(2026)
    rows = []
    want = ["prototyper", "beatmaker", "bingewatcher", "minimalist", "photographer", "gooner"]
    while want:
        p, y, _ = D.make_profile(rng)
        tid = D.TID[int(np.argmax(y))]
        if tid not in want or y.max() < 0.95:
            continue
        probs = forward_q(layers, D.features(p)[None])[0][0]
        if D.TID[int(np.argmax(probs))] != tid:
            continue
        want.remove(tid)
        rows.append((tid, p, probs))
    out = ["/* persona_vectors.h: raw profiles and the expected result. tools/persona/train.py wrote this file. */", "",
           "typedef struct PVPair { short i; double v; } PVPair;",
           "typedef struct PVCase { const char *title; float share; const PVPair *gc, *gb, *nw, *cw, *ap, *sc, *ed, *od; } PVCase;", ""]

    def pairs(name, arr):
        items = ", ".join(f"{{ {i}, {float(arr[i])!r} }}" for i in np.flatnonzero(arr))
        out.append(f"static const PVPair {name}[] = {{ {items}{', ' if items else ''}{{ -1, 0 }} }};")

    for n, (tid, p, probs) in enumerate(rows):
        for key in ("gc", "gb", "nw", "cw", "ap", "sc", "ed", "od"):
            pairs(f"pv{n}_{key}", p[key])
    out.append("")
    out.append("static const PVCase pv_cases[] = {")
    for n, (tid, p, probs) in enumerate(rows):
        out.append(f"    {{ \"{tid}\", {float(probs.max()):.5f}f, pv{n}_gc, pv{n}_gb, pv{n}_nw, pv{n}_cw, pv{n}_ap, pv{n}_sc, pv{n}_ed, pv{n}_od }},")
    out.append("};")
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(out) + "\n")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--data", default=os.path.join(HERE, "data"))
    ap.add_argument("--epochs", type=int, default=14)
    ap.add_argument("--seed", type=int, default=7)
    a = ap.parse_args()
    torch.manual_seed(a.seed)
    np.random.seed(a.seed)
    dev = "cuda" if torch.cuda.is_available() else "cpu"

    x, y, z = load(a.data)
    assert x.shape[1] == D.NIN and y.shape[1] == D.NT, "the data set is from an older spec.py: run dataset.py again"
    n_val = min(20000, len(x) // 10)
    xv, yv = torch.tensor(x[:n_val], dtype=torch.float32, device=dev), torch.tensor(y[:n_val], dtype=torch.float32, device=dev)
    xt, yt = torch.tensor(x[n_val:], dtype=torch.float32, device=dev), torch.tensor(y[n_val:], dtype=torch.float32, device=dev)
    zv = torch.tensor(z[:n_val], dtype=torch.float32, device=dev)
    zt = torch.tensor(z[n_val:], dtype=torch.float32, device=dev)
    print(f"{len(xt)} training profiles, {n_val} validation profiles, {D.NIN} inputs, {D.NT} titles, {dev}")

    net = nn.Sequential(nn.Linear(D.NIN, H1), nn.ReLU(), nn.Linear(H1, H2), nn.ReLU(), nn.Linear(H2, 2 * D.NT)).to(dev)
    opt = torch.optim.AdamW(net.parameters(), lr=2e-3, weight_decay=2e-4)
    batch = 512
    steps = a.epochs * (len(xt) // batch)
    sched = torch.optim.lr_scheduler.OneCycleLR(opt, max_lr=3e-3, total_steps=steps)
    # the blocks of the input: a real scan can miss one of them (no Start menu, no Git)
    o_apps = 5 * D.NG + D.NW + D.NC
    for epoch in range(a.epochs):
        net.train()
        perm = torch.randperm(len(xt), device=dev)
        total = 0.0
        for i in range(0, len(perm) - batch + 1, batch):
            idx = perm[i:i + batch]
            xb, yb, zb = xt[idx], yt[idx], zt[idx]
            xb = xb * (torch.rand_like(xb) > 0.06)                       # some signals are missing
            drop = (torch.rand(len(idx), 1, device=dev) < 0.1).float()
            xb = torch.cat([xb[:, :o_apps], xb[:, o_apps:o_apps + D.NA] * (1 - drop), xb[:, o_apps + D.NA:]], 1)
            out = net(xb)
            # the first half is the share of each title (softmax), the second half tells if a title applies (sigmoid)
            loss = -(yb * torch.log_softmax(out[:, :D.NT], -1)).sum(-1).mean()
            loss = loss + D.NT * 0.25 * nn.functional.binary_cross_entropy_with_logits(out[:, D.NT:], zb)
            opt.zero_grad()
            loss.backward()
            opt.step()
            sched.step()
            total += float(loss)
        net.eval()
        with torch.no_grad():
            both = net(xv)
            out, app = both[:, :D.NT], both[:, D.NT:] > 0
            top1 = (out.argmax(-1) == yv.argmax(-1)).float().mean().item()
            top3 = (out.topk(3, -1).indices == yv.argmax(-1, keepdim=True)).any(-1).float().mean().item()
            found = ((app & (zv > 0)).sum() / (zv > 0).sum()).item()          # titles that apply and the network says so
            right = ((app & (zv > 0)).sum() / app.sum().clamp(min=1)).item()  # titles the network names that do apply
        print(f"epoch {epoch + 1}: loss {total / (len(perm) // batch):.4f}  first title correct {top1:.3f}  in the first three {top3:.3f}"
              f"  applies: found {found:.3f}, right {right:.3f}", flush=True)

    lin = [m for m in net if isinstance(m, nn.Linear)]
    layers = []
    for m in lin:
        q, scale = quantize(m.weight.detach().cpu().numpy())
        layers.append((q, scale, m.bias.detach().cpu().numpy().astype(np.float32)))
    probs, applies = forward_q(layers, x[:n_val].astype(np.float32))
    zq = z[:n_val] > 0
    print(f"with 8-bit weights, applies: found {((applies > 0.5) & zq).sum() / zq.sum():.3f}, "
          f"right {((applies > 0.5) & zq).sum() / max(1, (applies > 0.5).sum()):.3f}")
    yv_np = y[:n_val].astype(np.float32)
    top1q = float((probs.argmax(-1) == yv_np.argmax(-1)).mean())
    print(f"with 8-bit weights: first title correct {top1q:.3f}")
    # the worst titles, to see where the spec needs work
    pred, true = probs.argmax(-1), yv_np.argmax(-1)
    acc = [(float((pred[true == t] == t).mean()) if (true == t).any() else 1.0, D.TID[t]) for t in range(D.NT)]
    print("lowest:", ", ".join(f"{n} {v:.2f}" for v, n in sorted(acc)[:10]))

    gen_tables.write(os.path.join(ROOT, "src", "persona_table.h"))
    note = (f"{len(xt)} generated profiles, {a.epochs} epochs, seed {a.seed}; on {n_val} more profiles the first title is "
            f"correct for {top1q * 100:.1f}%.")
    write_weights(layers, os.path.join(ROOT, "src", "persona_weights.h"), note)
    write_vectors(layers, os.path.join(ROOT, "tests", "persona_vectors.h"))
    print("wrote src/persona_table.h, src/persona_weights.h and tests/persona_vectors.h")


if __name__ == "__main__":
    main()
