// The script of the launch video. 120 BPM: one beat is 0.5 s and one bar is 2 s, the same as in music.py.
// Each scene has a start, an end and draw(t). The mistakes are deliberate: the typo, the wrong folder, the crooked
// headline, the circle that misses, the wrong file.
import {
  C, clamp, clips, flat, Hand, hash, H, inExpo, inv, io, ioSoft, keys, lerp, loop, noise, outExpo, Pen, picture, rect, rng, round,
  spring, Swarm, Territory, Text, THREE, typing, W, Win,
} from './engine.js';

export const DURATION = 66;
const step = (t, fps = 12) => Math.floor(t * fps);

// ---- the text that a person types at the start ----------------------------------------------------------------
const L1 = 'There are 403,684 flies on this PC.', FLY = 18, L2 = 'I can find about twelve of them.';
const T1 = typing(L1, .35, 19, 4), TF = typing('files', 3.78, 11, 8), T2 = typing(L2, 4.56, 31, 6);
export const TYPING = [...T1.slice(0, -1), ...TF.slice(0, -1), ...T2.slice(0, -1)].map((x) => +x.toFixed(4));

/** The words of a line come up one after another, from below, with a small turn. */
function pop(line, t, t0, { gap = .055, f = 2.6, d = .52, out = 1e9, from = 90 } = {}) {
  let word = 0;
  const w = [...line.text].map((c) => (c === ' ' ? word++ : word));
  return line.draw((i) => {
    const a = t - t0 - w[i] * gap - (i % 7) * .006, e = spring(a, f, d), o = inExpo(inv(out + w[i] * .02, out + w[i] * .02 + .22, t));
    return { hide: a <= 0 || o >= 1, y: (e - 1) * from + o * 130, r: (1 - e) * (.16 - (w[i] % 3) * .1), sy: 1 + (1 - e) * .5, wdth: lerp(70, line.o.wdth, clamp(e, 0, 1.15)) };
  });
}
const shake = (t, t0, amp, len = .35) => { const u = t - t0; return u < 0 || u > len ? [0, 0] : [noise(u * 46, 5) * amp * (1 - u / len) ** 2, noise(u * 46, 6) * amp * (1 - u / len) ** 2]; };

function wing() { const s = new THREE.Shape(); s.absellipse(0, .5, .2, .5, 0, Math.PI * 2); return new THREE.ShapeGeometry(s, 24); }
/** A letter with wings. */
class Fly extends THREE.Group {
  constructor(ch, size, color, wings) {
    super();
    this.w = [0, 1, 2, 3].map((i) => { const m = new THREE.Mesh(wing(), flat(i < 2 ? wings : color, { opacity: i < 2 ? .85 : .16 })); this.add(m); return m; });
    this.l = new Text(ch, { size, wght: 640, color, align: 'center' });
    this.l.position.y = -size * .35;
    this.add(this.l); this.size = size;
  }
  flap(t, open, rate = 21) {
    this.w.forEach((m, i) => { const sd = i % 2 ? 1 : -1, f = Math.abs(Math.sin(t * rate * Math.PI + (i > 1 ? .7 : 0))); m.visible = open > .02; m.position.set(sd * this.size * .1, this.size * .16, 0); m.rotation.z = -sd * lerp(.35, 1.35, f); m.scale.setScalar(this.size * .8 * open); });
    return this;
  }
}

export function camera(t) {
  let x = 0, y = 0, z = 0, r = 0;
  for (const [a, amp] of [[8, 26], [22.42, 20], [29.55, 18], [53, 44], [54, 12], [54.375, 30], [54.875, 34], [62, 8]]) { const s = shake(t, a, amp); x += s[0]; y += s[1]; }
  z += keys(t, [[0, 60], [6.4, -30], [7.82, -190], [7.99, -190], [8, 0, () => 1], [14, -40]]) * (t < 14 ? 1 : 0);
  if (t >= 32 && t < 36) r = Math.sin((t - 32) * .7) * .008;
  if (t >= 58) z = lerp(-110, 40, outExpo((t - 58) / 5));
  return { x, y, z, r };
}

export function buildScenes(world, { icon }) {
  const list = [], clip = (n) => clips.get(n);
  const scene = (a, b, make) => { const g = new THREE.Group(); world.add(g); const draw = make((...o) => { g.add(...o); return o[0]; }, g); list.push({ a, b, g, draw }); };
  const wipes = [];
  const wipe = (cut, color, o = {}) => wipes.push([cut, color, o]);

  // 1. 0 s: a typo ---------------------------------------------------------------------------------------------
  scene(0, 8, (add) => {
    add(rect(C.paper));
    const SZ = 111, X = -880, a = add(new Text(L1, { size: SZ, wght: 640 })), b = add(new Text(L2, { size: SZ, wght: 640 }));
    a.position.set(X, 60, 0); b.position.set(X, -100, 0);
    const caret = add(rect(C.cobalt, 9, SZ * .98)), note = add(new Hand('on a good day', { size: 84 })), arrow = add(new Pen([[0, 0], [58, -8], [96, 26], [104, 78]], { width: 8, seed: 4 }));
    const flies = [...'flies'].map((c) => add(new Fly(c, SZ, C.ink, C.sky)));
    const swarm = add(new Swarm(4200));
    const OFF = 2.62;
    return (t) => {
      const burst = clamp((t - 6.62) / .5);
      const push = (i) => { const d = i / 34 - .4; return { x: d * burst ** 2 * 900, y: burst ** 2 * (noise(i, 2) * 500), r: burst * noise(i, 3) * 1.5, s: 1 - burst ** 3 }; };
      a.draw((i) => {
        const fly = i >= FLY && i < FLY + 5, typed = t >= T1[i], again = fly && t >= TF[i - FLY];
        return { ...push(i), hide: !typed || (fly && t > OFF && !again) || burst >= 1, gone: !typed && t < T1[34] };
      });
      // the second word has its letters in another order, so it has its own text
      if (!a.fix) { a.fix = new Text('files', { size: SZ, wght: 640 }); a.parent.add(a.fix); a.fix.visible = false; }
      const x0 = a.ch[FLY].x;
      a.fix.visible = t > OFF && burst < 1; a.fix.position.set(X + x0, 60, 0);
      a.fix.draw((i) => ({ ...push(i + FLY), hide: t < TF[i] }));
      for (let i = FLY; i < FLY + 5; i++) if (t > OFF) a.ch[i].m.visible = false;
      b.draw((i) => ({ ...push(i), hide: t < T2[i] || burst >= 1 }));
      flies.forEach((f, i) => {
        const u = t - OFF - i * .05;
        f.visible = u > -.25 && t > OFF && t < 5.2;
        if (!f.visible) return;
        const e = ioSoft(u / .6), go = inExpo(clamp((u - 1.15 - i * .04) / .75)), q = t * (5.2 + i * .7) + i * 2.1;
        const lx = X + a.ch[FLY + i].x + a.ch[FLY + i].adv / 2, ly = 60 + SZ * .35;
        f.position.set(lx + e * (Math.sin(q) * 90 + Math.sin(q * 2.3) * 30 + (i - 2) * 150) + go * (900 + i * 220), ly + e * (190 + Math.cos(q * 1.4) * 70 + (i % 2) * 90) + go * (620 - i * 90), 0);
        f.rotation.z = e * Math.sin(q * 1.1) * .5;
        f.scale.setScalar(1 + e * .35); f.flap(t, spring(u + .12, 3, .5));
      });
      let cx, cy = 60, on = true;
      if (t < 3.55) { const n = T1.filter((x) => x <= t).length; cx = n > 34 ? a.width : n ? a.ch[Math.min(n, 34)].x : 0; on = n > 0 && n < 35 ? true : Math.floor(t * 2.6) % 2 === 0; }
      else if (t < 4.55) { const n = Math.min(5, TF.filter((x) => x <= t).length); cx = x0 + (n > 4 ? a.fix.width : a.fix.ch[n].x); }
      else { cy = -100; const n = T2.filter((x) => x <= t).length; cx = n > 31 ? b.width : b.ch[n].x; on = n < 32 || Math.floor(t * 2.6) % 2 === 0; }
      caret.visible = on && burst <= 0; caret.position.set(X + cx + 10, cy + SZ * .34, 0);
      note.position.set(X + b.width - 560, -290, 0); note.rotation.z = .055; note.write(t, 5.7, 32); note.visible = burst <= 0 && t > 5.7;
      arrow.position.set(X + b.width - 118, -246, 0); arrow.draw(inv(6.12, 6.28, t), t); if (burst > 0) arrow.visible = false;
      // all the files come out of the number. The silence before the title stops them in the air.
      const w = t < 7.82 ? t : 7.82 + (t - 7.82) * .06;
      swarm.visible = t > 6.55;
      if (swarm.visible) swarm.draw((i, k, o) => {
        const age = w - 6.58 - k[0] ** 1.4 * .95;
        if (age <= 0) return false;
        const r = 1500 * age ** 1.7 * (.35 + k[1]) + 20, an = k[2] * 6.283 + age * 2.4;
        o.position.set(-250 * (1 - clamp(age * 1.4)) + Math.cos(an) * r * 1.25, 90 * (1 - clamp(age * 1.4)) + Math.sin(an) * r * .8, k[3] ** 2 * 1450 * age ** 1.3);
        o.rotation.set(k[4] * 5 + age * 3 * (k[5] - .5), k[5] * 5 + age * 4 * (k[4] - .5), k[2] * 6 + age * 2);
        o.scale.setScalar((22 + k[4] * 44) * clamp(age * 5));
      });
    };
  });

  // 2. 8 s: the title and the first look -------------------------------------------------------------------------
  scene(8, 14, (add) => {
    add(rect(C.cobalt));
    const mk = (c) => add(new Text('Conqueror', { size: 272, wdth: 125, wght: 900, color: c, align: 'center', track: -.03 }));
    const ghost = mk(C.lime), title = mk(C.white), sub = add(new Text('A file manager for Windows 11', { size: 66, wght: 560, color: C.white, align: 'center' }));
    const win = add(new Win(clip('hero')));
    const note = add(new Hand('wrong folder, hang on', { size: 92 })), line = add(new Pen([[0, 0], [-70, 46], [-160, 50], [-226, 12]], { width: 8, seed: 2 })), tip = add(new Pen([[34, 34], [0, 0], [44, -16]], { width: 8, seed: 7 }));
    return (t) => {
      const u = t - 8, up = io(inv(9.15, 10.0, t));
      const st = (i) => { const e = spring(u - Math.abs(i - 4) * .028 + .05, 1.9, .42); return { wdth: lerp(62, 125, clamp(e, 0, 1.2)), sy: lerp(2.9, 1, e), wght: 900 }; };
      const j = step(t);
      for (const [x, dx, dy] of [[ghost, 11 + hash(j) * 5, -11 - hash(j + 9) * 5], [title, 0, 0]]) { x.draw(st); x.scale.setScalar(lerp(1, .74, up)); x.position.set(dx, lerp(-60, 330, up) + dy, 0); }
      pop(sub, t, 8.5); sub.position.set(0, lerp(-190, 40, up), 0);
      const rise = spring(t - 9.12, 1.15, .72);
      const [fx, fy, s, sx, sy] = keys(t, [[9, [640, 360, 1.14, 0, -168]], [10.05, [640, 360, 1.14, 0, -168]], [10.75, [560, 330, 1.72, 40, -40], io], [11.75, [560, 330, 1.76, 40, -40]], [12.6, [640, 360, 1.36, 0, -20], io], [14, [640, 370, 1.46, 0, 0]]]);
      win.visible = t > 9.1;
      win.focus(fx, fy, s, sx, sy - (1 - rise) * 1100);
      win.rotation.set((1 - rise) * -.75, (1 - rise) * .25 + Math.sin(t) * .012, (1 - rise) * .06);
      win.at(keys(t, [[9.1, 1.0], [9.7, 1.2, (x) => x], [10.65, 2.25, (x) => x], [11.05, 2.7, (x) => x], [11.85, 2.95, (x) => x], [12.75, 4.1, (x) => x], [14, 6.6, (x) => x]]));
      const off = inv(12.05, 12.2, t);
      note.visible = t > 11.0 && off < 1; note.position.set(110, -210 - off * 40, 0); note.rotation.z = -.05; note.write(t, 11.02, 38);
      line.position.set(90, -168, 0); line.draw(inv(11.45, 11.62, t), t); tip.position.set(-136, -156, 0); tip.draw(inv(11.6, 11.7, t), t);
      if (off > 0) { line.visible = false; tip.visible = false; }
    };
  });
  wipe(14, C.lime, { from: [-300, 200], seed: 12 });

  // 3. 14 s: the address bar, then the tree map -------------------------------------------------------------------
  scene(14, 20, (add) => {
    add(rect(C.lime));
    const win = add(new Win(clip('tree'), { shade: .34 }));
    const h1 = add(new Text('The address bar takes commands', { size: 108, wght: 760, wdth: 98, align: 'center' }));
    const h2 = add(new Text('So that’s where 51 GB went', { size: 118, wght: 800, wdth: 104, align: 'center' }));
    return (t) => {
      const [fx, fy, s, sx, sy] = keys(t, [[14, [700, 60, 2.7, 0, 60]], [14.7, [710, 130, 2.42, 0, -40], outExpo], [16.05, [710, 130, 2.5, 0, -40]], [16.9, [640, 360, 1.16, 0, -160], io], [18.32, [650, 380, 1.18, 0, -160]], [18.95, [1000, 500, 2.05, 90, -130], io], [19.35, [1000, 500, 2.1, 90, -130]], [20, [720, 450, 1.4, 0, -150], io]]);
      win.focus(fx, fy, s, sx, sy - (1 - outExpo(t - 13.95)) * 700);
      win.rotation.set(-.05 * (1 - inv(16, 17, t)), Math.sin(t * .9) * .014, 0);
      win.at(keys(t, [[14, 1.0], [14.6, 1.62, (x) => x], [16.0, 3.3, (x) => x], [17.0, 4.05, (x) => x], [19.0, 6.27, (x) => x], [20, 7.3, (x) => x]]));
      pop(h1, t, 14.12, { out: 16.0 }); h1.position.set(0, 385, 0); h1.visible = t < 16.4;
      // the headline lands crooked, stays crooked for a moment, and then somebody moves it
      const fix = spring(t - 17.72, 3.2, .38);
      pop(h2, t, 16.45, { out: 18.22 }); h2.visible = t > 16.4; h2.position.set(lerp(-46, 0, fix), lerp(352, 372, fix), 0); h2.rotation.z = lerp(-.046, 0, fix);
    };
  });
  wipe(20, C.ink, { from: [500, -200], seed: 5, shades: .16 });

  // 4. 20 s: node_modules ----------------------------------------------------------------------------------------
  scene(20, 26, (add) => {
    add(rect(C.ink));
    const small = add(new Text('It’s always', { size: 96, wght: 560, color: C.white, align: 'center' }));
    const big = add(new Text('node_modules', { size: 250, wght: 100, wdth: 62, color: C.white, align: 'center', track: -.02 }));
    const win = add(new Win(clip('clean'), { shade: .9 }));
    const head = add(new Text('3 GB of code nobody here wrote', { size: 100, wght: 760, color: C.white, align: 'center' }));
    const miss = add(new Pen(loop(330, 74, 3), { width: 8, seed: 3 })), x1 = add(new Pen([[-150, -30], [-60, 26], [-90, -26], [20, 30], [0, -24], [100, 26], [150, -20]], { width: 8, seed: 5 }));
    const hit = add(new Pen(loop(350, 92, 9, 1.2), { width: 10, seed: 9, color: C.lime })), size = add(new Pen(loop(190, 74, 14, 1.15), { width: 10, seed: 11, color: C.lime }));
    const there = add(new Hand('there', { size: 84, color: C.lime }));
    return (t) => {
      const u = clamp((t - 20.05) / 1.95), beat = Math.floor((t - 20) * 2), k = (beat + outExpo(((t - 20) * 2) % 1)) / 4;
      const fall = t - 22.0, drop = fall > 0 ? fall * fall * 5200 : 0;
      pop(small, t, 20.06, { gap: .1 }); small.position.set(0, 215 + clamp(k) * 38, 0); small.visible = t < 22.1;
      big.draw((i) => { const q = clamp(k + noise(i * 2.3, 4) * .06); return { wght: lerp(100, 900, q), wdth: lerp(62, 125, q), sy: 1 + q * .32 + (1 - outExpo(((t - 20) * 2) % 1)) * .07, y: noise(i + step(t, 20), 7) * q * q * 7 }; });
      big.color(new THREE.Color(C.white).lerp(new THREE.Color(C.red), ioSoft(inv(.55, 1, u)))); big.position.set(0, -70 - k * 24 - drop, 0); big.rotation.z = fall > 0 ? -fall * .5 : 0; big.visible = t < 22.9;
      const land = spring(t - 22.12, 1.7, .55);
      const [fx, fy, s, sx, sy] = keys(t, [[22, [640, 360, 1.15, 0, -150]], [22.9, [640, 360, 1.15, 0, -150]], [23.5, [620, 400, 1.42, 0, -253], io], [26, [630, 402, 1.46, 0, -272]]]);
      win.visible = t > 22.1; win.focus(fx, fy, s, sx, sy + (1 - land) * 1100); win.rotation.set((1 - land) * .5, 0, (1 - land) * -.12 + Math.sin(t * 1.1) * .004);
      win.at(keys(t, [[22, 2.7], [23.1, 4.0, (x) => x], [26, 6.6, (x) => x]]));
      pop(head, t, 22.55); head.position.set(0, 395, 0); head.visible = t > 22.5;
      const put = (o, lx, ly) => o.position.set(sx + (lx - fx) * s, sy - (ly - fy) * s, 0);
      const gone = inv(24.0, 24.12, t);
      put(miss, 400, 372); miss.draw(t < 24.12 ? inv(23.3, 23.56, t) : 0, t); put(x1, 400, 372); x1.draw(t < 24.12 ? inv(23.68, 23.88, t) : 0, t); miss.material.opacity = x1.material.opacity = 1 - gone;
      put(hit, 397, 411); hit.draw(inv(24.06, 24.4, t), t); put(size, 1229, 417); size.draw(inv(24.72, 24.96, t), t);
      put(there, 478, 480); there.rotation.z = .06; there.write(t, 24.42, 26); there.visible = t > 24.42;
    };
  });
  wipe(26, C.red, { from: [-400, -300], seed: 21 });

  // 5. 26 s: the wrong file, and Ctrl+Z --------------------------------------------------------------------------
  scene(26, 32, (add) => {
    add(rect(C.red));
    const win = add(new Win(clip('undo'), { shade: .4 }));
    const s1 = 'Deleted the wrong file', h1 = add(new Text(s1, { size: 122, wght: 780, color: C.ink, align: 'center' })), tt = typing(s1, 26.35, 17, 3);
    const h2 = add(new Text('Ctrl+Z works on files', { size: 122, wght: 780, color: C.white, align: 'center' }));
    const shade = add(rect(C.ink));
    const key = (label, w) => { const g = new THREE.Group(), side = round('#B9C0CE', w, 300, 46), top = round('#FFFFFF', w, 300, 46), tx = new Text(label, { size: 118, wght: 680, align: 'center' }); tx.position.y = -40; const cap = new THREE.Group(); cap.add(top, tx); g.add(side, cap); g.cap = cap; add(g); return g; };
    const k1 = key('Ctrl', 430), k2 = key('Z', 300);
    return (t) => {
      // from 29.55 s to 30.5 s the scene runs backwards, with the tape
      const back = t >= 29.55 && t < 30.5, v = back ? lerp(29.55, 26.4, ioSoft((t - 29.55) / .9)) : t, after = t >= 30.5;
      const n = tt.filter((x) => x <= v).length;
      h1.draw((i) => ({ hide: i >= n })); h1.visible = !after; h1.position.set(0, 385, 0);
      pop(h2, t, 30.52); h2.visible = after; h2.position.set(0, 385, 0);
      const [fx, fy, s, sx, sy] = keys(v, [[26, [640, 360, 1.15, 0, -160]], [26.6, [640, 360, 1.15, 0, -160]], [27.5, [620, 440, 1.27, 0, -248], io], [29.5, [620, 440, 1.31, 0, -266]]]);
      if (after) { const q = keys(t, [[30.5, [640, 360, 1.18, 0, -160]], [32, [640, 366, 1.28, 0, -160]]]); win.focus(...q); } else win.focus(fx, fy, s, sx + (back ? noise(t * 40, 1) * 12 : 0), sy - (1 - outExpo((t - 25.9) * 1.4)) * 800);
      win.rotation.z = back ? noise(t * 30, 2) * .012 : 0;
      win.at(after ? keys(t, [[30.5, 6.0], [30.9, 6.4, (x) => x], [32, 7.6, (x) => x]]) : keys(v, [[26, 1.05], [26.5, 1.3, (x) => x], [27.7, 3.6, (x) => x], [28.3, 4.95, (x) => x], [29.5, 5.35, (x) => x]]));
      const on = t > 29.2 && t < 30.62, io1 = spring(t - 29.2, 2.6, .6), leave = inExpo(inv(30.3, 30.6, t)), press = (a) => { const d = t - a; return d < 0 ? 0 : Math.min(1, d / .04) * (t < 30.25 ? 1 : 1 - inv(30.25, 30.33, t)); };
      shade.visible = on; shade.material.opacity = .42 * clamp(io1) * (1 - leave);
      [[k1, -270, 29.44], [k2, 330, 29.52]].forEach(([k, x, a]) => { k.visible = on; k.position.set(x, -40 - (1 - io1) * 700 - leave * 900, 0); k.rotation.z = (x < 0 ? .05 : -.04) * (2 - io1); k.scale.setScalar(1.45 + (1 - io1) * .4); k.cap.position.y = 34 - press(a) * 28; });
    };
  });
  wipe(32, C.paper, { from: [0, 420], seed: 33, n: 34 });

  // 6. 32 s: Git -------------------------------------------------------------------------------------------------
  scene(32, 40, (add) => {
    add(rect(C.paper));
    const N = 230, r = rng(8), pal = ['#7BD62B', '#FF4A6E', '#5B7CFF', '#A55BFF', '#2A36FF', '#0F1016'];
    const bars = Array.from({ length: N }, () => { const m = rect(pal[Math.floor(r() ** 1.3 * 6)], 5, 10); add(m); return { m, h: 12 + r() ** 3 * 60, j: r() }; });
    const win = add(new Win(clip('git'), { shade: .55 }));
    const a1 = add(new Text('Every commit you made,', { size: 104, wght: 760, align: 'center' })), a2 = add(new Text('right above the files it broke', { size: 104, wght: 760, align: 'center', color: C.cobalt }));
    const b1 = add(new Text('See who broke it', { size: 124, wght: 800, align: 'center' }));
    const me = add(new Hand('it was me', { size: 116 })), ar = add(new Pen([[0, 0], [-10, 60], [-70, 118], [-150, 132]], { width: 9, seed: 6 })), at = add(new Pen([[40, 34], [0, 0], [46, -30]], { width: 9, seed: 8 }));
    return (t) => {
      const ft = keys(t, [[32, 1.35], [32.4, 1.6, (x) => x], [35.7, 5.15, (x) => x], [36.3, 6.0, (x) => x], [36.95, 7.4, (x) => x], [37.75, 8.8, (x) => x], [39.15, 9.3, (x) => x], [40, 11.2, (x) => x]]);
      win.at(ft);
      const [px] = win.clip.pointer(ft), follow = lerp(700, clamp(px, 560, 960), .8);
      const [fy, s, sy, m] = keys(t, [[32, [184, 2.05, -212, 0]], [35.85, [186, 2.2, -246, 0]], [36.55, [360, 1.2, -165, 1], io], [40, [360, 1.3, -165, 1]]]), fx = lerp(follow, 640, m);
      win.focus(fx, fy, s, 0, sy - (1 - outExpo((t - 31.95) * 1.2)) * 900); win.rotation.y = lerp(.05, 0, m) * Math.sin(t * .9); win.rotation.x = lerp(-.09, 0, m);
      const topY = win.position.y + 360 * s, cxs = win.position.x + (px - 640) * s;
      bars.forEach((b, i) => {
        const x = lerp(-W * .52, W * .52, i / (N - 1)), g = Math.exp(-(((x - cxs) / 120) ** 2)), up = spring(t - 32.25 - Math.abs(x) / 2600 - b.j * .1, 2.2, .5), away = 1 - inExpo(inv(35.6 + b.j * .2, 36.1 + b.j * .2, t));
        const pulse = 1 + .35 * Math.exp(-(((t * 8) % 1) * 3)) * (hash(i + Math.floor(t * 8) * 13) > .7 ? 1 : 0), h = Math.max(.01, (b.h * pulse + g * 60) * up * away);
        b.m.scale.set(5 + g * 3, Math.min(h, 102), 1); b.m.position.set(x, topY + Math.min(h, 102) / 2 - 3, 0);
      });
      pop(a1, t, 32.3, { out: 35.55 }); pop(a2, t, 33.3, { out: 35.6 }); a1.position.set(0, 420, 0); a2.position.set(0, 306, 0); a1.visible = a2.visible = t < 36.1;
      pop(b1, t, 36.45); b1.position.set(0, 392, 0); b1.visible = t > 36.4;
      me.position.set(-262, -350, 0); me.rotation.z = .06; me.write(t, 37.85, 20); me.visible = t > 37.85 && t < 39.2;
      ar.position.set(-190, -262, 0); ar.draw(t < 39.2 ? inv(38.34, 38.54, t) : 0, t); at.position.set(-342, -130, 0); at.draw(t < 39.2 ? inv(38.52, 38.62, t) : 0, t);
    };
  });
  wipe(40, C.cobalt, { from: [300, 0], seed: 44, n: 20 });

  // 7. 40 s: the short clips, one on each second -------------------------------------------------------------------
  const SHORT = [['zip', 'zips', C.cobalt, C.white, 1.55, 1.7], ['quick', 'photos', C.pink, C.ink, 2.0, 2.1], ['code', 'code', C.lime, C.ink, 2.9, 1.9], ['videos', 'videos', C.red, C.white, 4.0, 1.9], ['term', 'terminals', C.sky, C.ink, 3.9, 1.8], ['palette', 'dark mode, obviously', C.ink, C.white, 2.7, 1.5]];
  SHORT.forEach(([name, word, bg, fg, f0, sp], i) => scene(40 + i, 41 + i, (add) => {
    add(rect(bg));
    const also = add(new Text('it also does', { size: 72, wght: 560, color: fg })), w = add(new Text(word, { size: 100, wdth: 118, wght: 880, color: fg, align: 'center', track: -.03 }));
    w.o.size = 100 * Math.min(1720 / w.width, 3.7);
    const win = add(new Win(clip(name), { pointer: name !== 'palette' && name !== 'term', shade: .55 })), side = i % 2 ? 1 : -1, t0 = 40 + i, fit = w.o.size;
    return (t) => {
      const u = t - t0, e = spring(u + .03, 2.1, .62), z = inExpo(inv(.86, 1, u));
      also.visible = i === 0 || u > .02; also.position.set(-860, 430, 0); also.draw((k) => ({ hide: i === 0 && u * 60 < k }));
      w.draw((k, n) => { const q = spring(u + .06 - k * .014, 2.6, .5); return { wdth: lerp(62, 118, clamp(q, 0, 1.1)), sy: lerp(1.9, 1, q), y: 0 }; });
      w.position.set(0, 395 - fit * .72 - 24, 0);
      win.position.set(side * (90 + u * 26) + side * (1 - e) * 900, -318 - z * 60, u * 40);
      win.scale.setScalar(1.02 + u * .05); win.rotation.set(-.12 + u * .05, side * (-.3 + u * .1 + (1 - e) * -.6), side * .035);
      win.at(f0 + u * sp);
    };
  }));

  // 8. 46 s: the appearances -------------------------------------------------------------------------------------
  scene(46, 50, (add) => {
    const bg = add(rect(C.cobalt)), S = 7, order = ['light', 'nexus', 'paper', 'ember', 'dark', 'normal', 'nexus', 'ember'], bgs = [C.sky, '#1B1450', '#F0B48A', '#5A2410', C.lime, C.white, C.cobalt, C.red], inkOn = [1, 0, 1, 0, 1, 1, 0, 1];
    const all = add(new THREE.Group()), sh = new Win(clip('skin_light'), { pointer: false, shade: .22 }); sh.face.visible = false; all.add(sh);
    const slabs = Array.from({ length: S }, (_, k) => { const g = new THREE.Group(); g.position.x = -640 + (k + .5) * 1280 / S; all.add(g); const w = {}; for (const n of new Set(order)) { const x = new Win(clip('skin_' + n), { pointer: false, shade: 0 }); x.children[0].visible = x.children[1].visible = false; x.position.x = -g.position.x; x.mat.uniforms.lo.value = k / S; x.mat.uniforms.hi.value = (k + 1) / S; const p = new THREE.Group(); p.add(x); g.add(p); w[n] = { p, x }; } return { g, w }; });
    const h1 = add(new Text('Pick a look.', { size: 112, wght: 800, align: 'right' })), h2 = add(new Text('Change your mind.', { size: 112, wght: 800 }));
    return (t) => {
      const u = (t - 46) * 2, b = Math.min(7, Math.floor(u)), f = u - b, c = new THREE.Color(bgs[Math.max(0, b - 1)]).lerp(new THREE.Color(bgs[b]), b ? outExpo(f * 1.6) : 1);
      bg.material.color.copy(c);
      const fg = inkOn[b] ? C.ink : C.white; h1.color(fg); h2.color(fg);
      pop(h1, t, 46.02); pop(h2, t, 47.0); h1.position.set(-186, 392, 0); h2.position.set(-146, 392, 0);
      const sp = Math.sin(Math.min(1, (t - 46) / 4) * Math.PI);
      all.scale.setScalar(1.17 + (t - 46) * .025); all.position.set(0, -140, 0); all.rotation.set(-.1 + (t - 46) * .035, .3 - (t - 46) * .15, 0);
      for (const n of order) slabs[0].w[n].x.at(2.4);
      slabs.forEach((s, k) => {
        s.g.position.z = sp * Math.sin(k * 1.4 + t * 2.4) * 34;
        for (const n in s.w) s.w[n].p.visible = false;
        const q = b ? io((f - k * .045) / .5) : 1, half = q < .5, n = half ? order[b - 1] : order[b], p = s.w[n].p;
        p.visible = true; p.rotation.y = half ? q * Math.PI : (q - 1) * Math.PI;
      });
    };
  });

  // 9. 50 s: the question ----------------------------------------------------------------------------------------
  scene(50, 53, (add) => {
    add(rect(C.ink));
    const s = 'is it vibecoded slop?', q = add(new Text(s, { size: 128, wght: 500, color: C.white, align: 'center' })), tt = typing(s, 50.2, 19, 14), caret = add(rect(C.lime, 10, 126));
    return (t) => {
      const n = tt.filter((x) => x <= t).length;
      q.draw((i) => ({ hide: i >= n })); const z = 1 + (t - 50) * .018; q.scale.setScalar(z); q.position.set(0, -40, 0);
      caret.visible = n < s.length || Math.floor((t - 51.5) * 2.4) % 2 === 0; caret.position.set((n >= s.length ? q.width / 2 + 16 : q.ch[n].x + 8) * z, 4, 0);
    };
  });
  scene(53, 54, (add) => {
    add(rect(C.red));
    const n = add(new Text('no.', { size: 1000, wdth: 125, wght: 900, color: C.ink, align: 'center', track: -.04 }));
    return (t) => { const e = spring(t - 53 + .03, 3, .5); n.draw((i) => ({ wdth: lerp(80, 122, e), y: noise(i + step(t), 3) * 5 })); n.scale.setScalar(lerp(1.7, 1, e) + (t - 53) * .05); n.position.set(0, -300, 0); };
  });
  scene(54, 56, (add) => {
    const bg = add(rect(C.ink));
    const its = add(new Text('it’s', { size: 150, wght: 560, color: C.white })), rage = add(new Text('rage-', { size: 470, wdth: 120, wght: 900, color: C.red, align: 'center', track: -.03 })), rg = add(new Text('rage-', { size: 470, wdth: 120, wght: 900, color: C.lime, align: 'center', track: -.03 }));
    const pro = add(new Text('prompted', { size: 298, wdth: 110, wght: 900, color: C.white, align: 'center', track: -.03 })), craft = add(new Text('craft.', { size: 300, wdth: 100, wght: 200, color: C.ink, align: 'center', track: .02 }));
    const under = add(new Pen([[-330, 0], [-120, 14], [90, -4], [330, 10], [300, 24], [60, 22]], { width: 10, seed: 12, color: C.cobalt }));
    add(rage);
    return (t) => {
      const c = t >= 55.375, hit = [54, 54.375, 54.5, 54.875, 55, 55.375].filter((x) => x <= t).pop() ?? 54, u = t - hit;
      bg.material.color.set(c ? C.paper : C.ink);
      its.visible = !c; its.position.set(-860, 350, 0); its.draw((i) => ({ y: (spring(t - 54 + .02 - i * .02, 3, .5) - 1) * 80 }));
      const ang = (seed, amp) => (i) => ({ x: noise(i * 3 + step(t, 24), seed) * amp, y: noise(i * 5 + step(t, 24), seed + 1) * amp, r: noise(i * 7 + step(t, 24), seed + 2) * amp * .004, wdth: 120, sy: 1 + Math.exp(-u * 14) * .28 });
      rage.visible = rg.visible = t >= 54.375 && !c; rage.draw(ang(1, 11)); rg.draw(ang(20, 16)); rage.position.set(0, -20, 0); rg.position.set(14, -34, 0); rage.scale.setScalar(1 + Math.exp(-(t - 54.375) * 12) * .5); rg.scale.copy(rage.scale);
      pro.visible = t >= 54.875 && !c; pro.draw(ang(40, 9)); pro.position.set(0, -390, 0); pro.scale.setScalar(1 + Math.exp(-(t - 54.875) * 12) * .5);
      craft.visible = c; craft.draw((i) => { const e = ioSoft((t - 55.36 - i * .03) / .3); return { hide: e <= 0, y: (1 - e) * 26, wght: lerp(100, 260, e) }; }); craft.position.set(0, -70, 0);
      under.position.set(0, -165, 0); under.draw(c ? inv(55.62, 55.92, t) : 0, t);
    };
  });
  scene(56, 58, (add) => {
    add(rect(C.lime));
    const win = add(new Win(clip('who'), { shade: .4, pointer: false })), h = add(new Text('The app scanned my PC. It says', { size: 92, wght: 720, align: 'center' }));
    const o = add(new Pen(loop(760, 190, 6, 1.14), { width: 13, seed: 6 })), ok = add(new Hand('ok, 40%', { size: 150 }));
    return (t) => {
      const e = spring(t - 55.98, 1.7, .62), [fx, fy, s, sx, sy] = keys(t, [[56, [500, 160, 2.55, 0, -76]], [58, [508, 162, 2.68, 0, -98]]]);
      win.focus(fx, fy, s, sx, sy - (1 - e) * 900); win.at(3.0 + (t - 56) * .3);
      pop(h, t, 56.05); h.position.set(0, 408, 0);
      const put = (q, lx, ly) => q.position.set(sx + (lx - fx) * s, sy - (ly - fy) * s, 0);
      put(o, 464, 148); o.draw(inv(56.4, 56.72, t), t);
      ok.position.set(360, -96, 0); ok.rotation.z = .07; ok.write(t, 56.72, 24); ok.visible = t > 56.72;
    };
  });
  wipe(58, C.cobalt, { from: [0, 0], seed: 51, n: 30, d: .42 });

  // 10. 58 s: the end card. One fly is still here ------------------------------------------------------------------
  scene(58, 66, (add) => {
    add(rect(C.cobalt));
    const swarm = add(new Swarm(420, 9));
    const pic = add(picture(icon, [.0755, .0765, .848, .822], .25));
    const mk = (c) => add(new Text('Conqueror', { size: 252, wdth: 118, wght: 900, color: c, align: 'center', track: -.03 })), ghost = mk(C.lime), title = mk(C.white);
    const l1 = add(new Text('Windows 11 first. Mac and Linux after.', { size: 58, wght: 560, color: C.white, align: 'center' }));
    const l2 = add(new Text('Coming soon. I keep adding things.', { size: 58, wght: 560, color: C.sky, align: 'center' }));
    const pill = add(new THREE.Group()), url = new Text('github.com/CoolNinja2009', { size: 40, wght: 680, align: 'center' });
    pill.add(round(C.lime, 620, 86, 43), url); url.position.y = -14;
    const file = add(new Text('launch_video_final_v2_REAL.mp4', { size: 25, wght: 520, color: C.sky }));
    const fly = add(new Fly('f', 104, C.ink, C.white));
    return (t) => {
      const u = t - 58, j = step(t), end = inv(64.5, 65.1, t);
      swarm.draw((i, k, o) => { const a = u * (.7 + k[0]) - k[1] * .35; if (a <= 0 || a > 1.1) return false; const e = inExpo(clamp(a)) * .5 + clamp(a) * .5, an = k[2] * 6.283, r = (1 - e) * 1500; o.position.set(Math.cos(an) * r, 250 + Math.sin(an) * r * .7, (1 - e) * 500); o.rotation.set(k[3] * 6 * (1 - e), k[4] * 6 * (1 - e), k[5] * 6); o.scale.setScalar(lerp(54, 6, e)); });
      const e = spring(t - 57.97, 2, .5); pic.visible = e > 0; const bump = 1 + .05 * Math.exp(-((u * 2) % 1) * 5) * (u > 1 && t < 62 ? 1 : 0); pic.scale.setScalar(Math.max(.001, 262 * e * bump)); pic.position.set(0, 312, 0); pic.rotation.z = (1 - e) * .5;
      const st = (i) => { const q = spring(t - 57.99 - Math.abs(i - 4) * .025, 2.1, .46); return { hide: q <= 0, wdth: lerp(62, 118, clamp(q, 0, 1.15)), sy: lerp(2, 1, q) }; };
      const off = spring(t - 64.5, 3.2, .28), land = clamp((t - 62) * 8) * (1 - off), dip = t > 62 ? Math.exp(-(t - 62) * 5) * Math.sin((t - 62) * 26) * 9 : 0;
      for (const [x, dx, dy] of [[ghost, 8 + hash(j) * 3, -8 - hash(j + 9) * 3], [title, 0, 0]]) { x.draw((i) => { const s = st(i); if (i === 8) { s.y = -land * 9 - dip; s.r = -land * .05; } return s; }); x.position.set(dx, -30 + dy, 0); }
      pop(l1, t, 59.5); l1.position.set(0, -170, 0); pop(l2, t, 60.5); l2.position.set(0, -250, 0);
      const p = spring(t - 61.0, 2.2, .55); pill.visible = p > .01; pill.scale.setScalar(Math.max(.001, p)); pill.position.set(0, -376, 0);
      file.visible = t > 61.5; file.position.set(-905, -505, 0); file.draw((i) => ({ hide: (t - 61.5) * 30 < i }));
      // the letter that got away at the start comes back and sits on the last r
      const tx = title.ch[8].x + title.ch[8].adv * .56, ty = -30 + 252 * .60 + 38, v = inv(60.2, 62, t), w = ioSoft(v);
      fly.visible = t > 60.2; fly.position.set(lerp(1150, tx, w) + Math.sin(t * 7) * 90 * (1 - v), lerp(480, ty, w) + Math.cos(t * 9) * 70 * (1 - v) - land * 5 - dip, 0); fly.rotation.z = Math.sin(t * 6) * .4 * (1 - v) - land * .06;
      fly.flap(t, 1, t < 62 || t > 64.5 ? 21 : t % 1.25 < .2 ? 12 : 0);
      if (end > 0) { fly.position.y += inExpo(end) * 760; fly.position.x += end * end * 420; }
    };
  });

  for (const [cut, color, o] of wipes) { const d = o.d ?? .6; scene(cut - d, cut, (add) => { const m = add(new Territory(color, o)); return (t) => m.draw((t - cut + d) / (d - .02)); }); }
  return list;
}
