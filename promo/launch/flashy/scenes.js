// The script of the flashy version of the launch video. The times in this file are script times: one beat is 0.5 s and one
// bar is 2 s, the same as in flashy/music.py. warp() makes the video from it: all of it is SLOW times longer, and the HOLDS
// give more time to the texts that need it.
// Each scene has a start, an end and draw(t). The mistakes are deliberate: the typo, the wrong unit, the crooked
// headline, the circle that misses, the wrong file.
import {
  C, clamp, clips, flat, Hand, hash, H, inExpo, inv, io, ioSoft, keys, lerp, loop, noise, outExpo, Pen, picture, rect, rng, round,
  spring, Swarm, Territory, Text, THREE, typing, W, Win,
} from '../engine.js';

const END = 92;
export const LOOK = { shutter: .8, grain: 1, drift: 1 };
export const SLOW = 1.1;   // a script second is then 66 frames, so each cut is between two frames
/** [from, to, boundary, n]: the script time between `from` and `to` gets n more script seconds, as slow motion. The music puts
 *  n more half bars at `boundary`, which is a full second near it. No hit of the music can be between the two places. */
export const HOLDS = [[6.2, 6.55, 6, 1], [9, 9.4, 9, 1], [12.7, 13, 13, 1], [17.6, 18, 18, 1], [21.2, 21.6, 21, 1], [23.15, 23.4, 23, 2], [27.05, 27.45, 27, 1],
  [30.1, 30.5, 31, 1], [31.15, 31.4, 31, 3], [33.5, 34, 34, 1], [35.2, 35.6, 35, 1], [48.9, 49.3, 49, 1], [53.6, 54, 54, 1], [60.3, 60.75, 60, 1], [63, 63.4, 63, 1], [64.4, 64.7, 65, 1],
  [69.4, 69.8, 70, 1], [71.4, 71.8, 72, 1], [81.05, 81.3, 81, 1], [81.6, 82, 82, 1], [83, 83.4, 83, 1]];
export const DURATION = (END + HOLDS.reduce((s, h) => s + h[3], 0)) * SLOW;
/** The script time at the time t of the video. */
export function warp(t) {
  let u = t / SLOW + 1e-6;
  for (const [a, b, , n] of HOLDS) { if (u <= a) break; const d = b - a + n; u = u < a + d ? a + (u - a) * (b - a) / d : u - n; if (u < b) break; }
  return u;
}
const step = (t, fps = 12) => Math.floor(t * fps);

// ---- the text that a person types at the start ----------------------------------------------------------------
const L1 = 'There are 403,684 flies on this PC.', FLY = 18, L2 = 'I can find about twelve of them.';
const T1 = typing(L1, .35, 19, 4), TF = typing('files', 3.78, 11, 8), T2 = typing(L2, 4.56, 31, 6);
const KEYS = [...T1.slice(0, -1), ...TF.slice(0, -1), ...T2.slice(0, -1)].map((x) => +x.toFixed(4));

/** [first moment, last moment, text] in script time, for check.mjs. */
export const READ = [[4.56, 6.62, L2], [5.7, 6.62, 'on a good day'], [8.3, 9.65, 'A file manager for Windows 11'], [10, 13, 'Copying 100 GB left'], [13.05, 16, '40 videos, 100 GB, one click'],
  [17, 18, 'ready in a second*'], [19.9, 21.6, 'The last one already plays'], [22.45, 23.65, '*the other 99.8 GB are still on their way'], [24.1, 26.5, 'I might need these someday'],
  [25.35, 26.5, '(I won’t)'], [26.52, 28, 'So shrink them to seeds'], [29.52, 31.65, 'Same names. Same sizes. No space. *open one and it grows back from your other copy'], [30.56, 31.65, '*open one and it grows back from your other copy'],
  [32.12, 34, 'The address bar takes commands'], [34.45, 36.22, 'So that’s where 51 GB went'], [38.06, 40.1, 'It’s always node_modules'], [40.55, 43.65, '3 GB of code nobody here wrote'],
  [44.35, 47.5, 'Deleted the wrong file'], [48.52, 49.65, 'Ctrl+Z works on files'], [50.06, 53.3, 'See the week your disk filled up'], [53.3, 54, 'oh. that week.'],
  [54.04, 57.65, 'Move space between drives, back up first'], [58.04, 60.84, 'Every commit you made, right above the files it broke'], [61.63, 63.65, 'See who broke it'],
  [62.84, 63.65, 'it was me'], [64, 64.95, 'it also does zips'], [69, 69.95, 'words inside PDFs'], [71, 71.95, 'dark mode, obviously'], [72.02, 76, 'Pick a look. Change your mind.'],
  [76.2, 79, 'is it vibecoded slop?'], [80, 81.375, 'it’s rage-prompted'], [81.4, 82, 'craft.'], [82.05, 83.65, 'The app scanned my PC. It says'], [85.5, 91, 'Windows 11 first, Linux right behind. Coming soon. I keep adding things.']];

export const CUES = { keys: KEYS, holds: HOLDS.map(([, , b, n]) => [b, n]), slow: SLOW, dur: DURATION };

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

const JUMP = [776, 200];   // the week of the jump in the storage take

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
  for (const [a, amp] of [[8, 26], [16, 40], [16.75, 22], [29, 16], [40.42, 20], [47.55, 18], [79, 44], [80, 12], [80.375, 30], [80.875, 34], [88, 8]]) { const s = shake(t, a, amp); x += s[0]; y += s[1]; }
  z += keys(t, [[0, 60], [6.4, -30], [7.82, -190], [7.99, -190], [8, 0, () => 1], [10, -30]]) * (t < 10 ? 1 : 0);
  if (t >= 58 && t < 60.8) r = Math.sin((t - 58) * .8) * .008;
  if (t >= 84) z = lerp(-110, 40, outExpo((t - 84) / 5));
  return { x, y, z, r };
}

export function buildScenes(world, { icon }) {
  const list = [], clip = (n) => clips.get(n);
  const scene = (a, b, make) => { const g = new THREE.Group(); world.add(g); const draw = make((...o) => { g.add(...o); return o[0]; }, g); list.push({ a, b, g, draw }); };
  /** A scene with its own clock: at the time t of the video, the scene is at its time t - d. */
  const later = (d, make) => (add, g) => { const draw = make(add, g); return (t) => draw(t - d); };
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

  // 2. 8 s: the title -------------------------------------------------------------------------------------------
  scene(8, 10, (add) => {
    add(rect(C.cobalt));
    const mk = (c) => add(new Text('Conqueror', { size: 272, wdth: 125, wght: 900, color: c, align: 'center', track: -.03 }));
    const ghost = mk(C.lime), title = mk(C.white), sub = add(new Text('A file manager for Windows 11', { size: 66, wght: 560, color: C.white, align: 'center' }));
    return (t) => {
      const u = t - 8, j = step(t);
      const st = (i) => { const e = spring(u - Math.abs(i - 4) * .028 + .05, 1.9, .42); return { wdth: lerp(62, 125, clamp(e, 0, 1.2)), sy: lerp(2.9, 1, e), wght: 900 }; };
      for (const [x, dx, dy] of [[ghost, 11 + hash(j) * 5, -11 - hash(j + 9) * 5], [title, 0, 0]]) { x.draw(st); x.position.set(dx, -50 + dy, 0); }
      pop(sub, t, 8.3); sub.position.set(0, -180, 0);
    };
  });
  wipe(10, C.paper, { from: [0, -300], seed: 12 });

  // 3. 10 s: instant files, the headline. First the old way: a number that nobody believes ------------------------
  scene(10, 13, (add) => {
    add(rect(C.paper));
    const what = add(new Text('Copying 100 GB', { size: 96, wght: 640, align: 'center' }));
    const LEFT = [[10.5, '14 minutes'], [11.25, '2 hours'], [11.75, '6 seconds'], [12.25, '3 days']];
    const nums = LEFT.map(([, s]) => add(new Text(s, { size: 290, wdth: 104, wght: 880, color: C.cobalt, align: 'center', track: -.035 })));
    const left = add(new Text('left', { size: 96, wght: 640, align: 'center' }));
    const back = add(rect('#C9D0DE', 1180, 12)), bar = add(rect(C.ink, 1, 12)), sure = add(new Hand('sure.', { size: 150 }));
    return (t) => {
      pop(what, t, 10.0); what.position.set(0, 270, 0);
      LEFT.forEach(([a], i) => {
        const n = nums[i], u = t - a; n.visible = u >= 0 && t < (LEFT[i + 1]?.[0] ?? 99);
        if (!n.visible) return;
        const e = spring(u + .05, 2.7, .42);
        n.draw((k) => ({ sy: lerp(1.7, 1, e), wdth: lerp(66, 104, clamp(e, 0, 1.15)), y: noise(k + step(t), i) * (i === 3 ? 5 : 1.5) })); n.position.set(0, -40, 0);
      });
      pop(left, t, 10.55); left.position.set(0, -210, 0);
      const p = keys(t, [[10.2, .02], [11.2, .11, (x) => x], [11.35, .09], [11.75, .1], [11.95, .93, outExpo], [12.25, .94], [12.45, .12, outExpo], [13, .13]]);
      const on = outExpo(inv(10.15, 10.5, t)); back.scale.x = 1180 * on; back.position.set(0, -330, 0); bar.scale.x = Math.max(.01, 1180 * p * on); bar.position.set(-590 * on + 590 * p * on, -330, 0);
      sure.position.set(560, 130, 0); sure.rotation.z = .12; sure.write(t, 12.42, 17); sure.visible = t > 12.42;
    };
  });

  // 13 s: 40 videos in Conqueror. The clock of the recording does not stop between the click and the files -------
  scene(13, 16, (add) => {
    add(rect(C.cobalt));
    const win = add(new Win(clip('instant'))), h = add(new Text('40 videos, 100 GB, one click', { size: 104, wght: 760, color: C.white, align: 'center' }));
    return (t) => {
      const [fx, fy, s, sx, sy] = keys(t, [[13, [640, 360, 1.24, 0, -170]], [13.75, [690, 370, 1.52, 0, -282], io], [14.12, [690, 370, 1.54, 0, -290]], [14.85, [720, 380, 1.24, 0, -190], io], [16, [724, 384, 1.3, 0, -214]]]);
      win.focus(fx, fy, s, sx, sy - (1 - outExpo((t - 12.97) * 1.3)) * 900); win.rotation.set(-.03, Math.sin(t * .9) * .016, 0);
      win.at(keys(t, [[13, 4.95], [14, 5.807, (x) => x], [16, 7.807, (x) => x]]));
      pop(h, t, 13.05); h.position.set(0, 392, 0);
    };
  });

  // 16 s: the number, with the wrong unit
  scene(16, 18, (add) => {
    add(rect(C.ink));
    const n = add(new Text('100', { size: 448, wdth: 112, wght: 900, color: C.white, align: 'right', track: -.045 })), mb = add(new Text('MB', { size: 448, wdth: 112, wght: 900, color: C.white, track: -.045 }));
    const cross = add(new Pen([[-16, 48], [144, 200], [320, 120], [512, 264], [700, 168]], { width: 24, seed: 5 })), cross2 = add(new Pen([[0, 264], [208, 152], [400, 208], [690, 72]], { width: 22, seed: 8 }));
    const gb = add(new Hand('GB', { size: 400, color: C.lime })), l = add(new Text('ready in a second*', { size: 150, wdth: 104, wght: 760, color: C.white, align: 'center' }));
    return (t) => {
      const e = spring(t - 16 + .04, 2.6, .46), j = (k) => ({ wdth: lerp(74, 112, clamp(e, 0, 1.15)), sy: lerp(1.6, 1, e), y: noise(k + step(t), 2) * 3 });
      n.draw(j); mb.draw((k) => ({ ...j(k + 4), wght: 900 })); n.position.set(20, -20, 0); mb.position.set(66, -20, 0);
      cross.position.set(76, -30, 0); cross.draw(inv(16.42, 16.56, t), t); cross2.position.set(76, -30, 0); cross2.draw(inv(16.58, 16.7, t), t);
      const m = inv(16.42, 16.7, t); mb.color(new THREE.Color(C.white).lerp(new THREE.Color('#4A4D5C'), m));
      gb.position.set(330, 150, 0); gb.rotation.z = .09; gb.write(t, 16.75, 11); gb.visible = t > 16.75;
      pop(l, t, 17.0, { gap: .07 }); l.position.set(0, -300, 0);
    };
  });

  // 18 s: the last video plays, and the panel says how much is there. 22 s: the footnote
  scene(18, 24, (add) => {
    add(rect(C.cobalt));
    const win = add(new Win(clip('instant'))), dim = add(rect(C.ink)), pl = add(new Win(clip('player'), { pointer: false, shade: .8 }));
    const h = add(new Text('The last one already plays', { size: 116, wght: 780, color: C.white, align: 'center' }));
    const ring = add(new Pen(loop(520, 96, 4, 1.15), { width: 11, seed: 4, color: C.red })), tape = add(rect(C.ink, 1, 150)), note = add(new Hand('*the other 99.8 GB are still on their way', { size: 108, color: C.white }));
    return (t) => {
      const [fx, fy, s, sx, sy] = keys(t, [[18, [940, 380, 1.7, 40, -200]], [18.7, [900, 540, 2.0, 0, -200], io], [19.3, [900, 545, 2.04, 0, -200]], [20, [640, 360, 1.16, 0, -170], io], [21.7, [640, 360, 1.2, 0, -170]], [22.4, [1060, 560, 3.0, 0, -80], io], [24, [1062, 560, 3.12, 0, -80]]]);
      win.focus(fx, fy, s, sx, sy); win.rotation.set(0, Math.sin(t * .8) * .012, 0);
      win.at(keys(t, [[18, 8.1], [19.5, 9.6, (x) => x], [22, 12.1, (x) => x], [24, 13.9, (x) => x]]));
      pop(h, t, 19.9, { out: 21.6 }); h.position.set(0, 392, 0); h.visible = t > 19.9 && t < 22.1;
      // the player opens from the row of the file, and leaves to the top
      const e = spring(t - 19.62, 1.9, .62), go = inExpo(inv(21.6, 22.05, t)), rx = sx + (832 - fx) * s, ry = sy - (606 - fy) * s;
      pl.visible = e > .01 && go < 1; pl.scale.setScalar(Math.max(.001, lerp(.06, 1.02 + (t - 19.6) * .02, e))); pl.position.set(lerp(rx, 0, clamp(e, 0, 1.06)), lerp(ry, -110, clamp(e, 0, 1.06)) + go * 1200, 0); pl.rotation.z = (1 - e) * -.12 + go * .06;
      pl.at(Math.max(0, t - 19.62));
      dim.visible = pl.visible; dim.material.opacity = .34 * clamp(e) * (1 - go);
      ring.position.set(sx + (968 - fx) * s, sy - (567 - fy) * s, 0); ring.draw(inv(22.5, 22.8, t), t);
      const wide = (note.width + 130) * outExpo(inv(22.3, 22.75, t)); tape.visible = t > 22.3; tape.scale.x = Math.max(.01, wide); tape.position.set(-note.width / 2 - 65 + wide / 2, 344 + wide * .008, 0); tape.rotation.z = .016;
      note.position.set(-note.width / 2, 306, 0); note.rotation.z = .016; note.write(t, 22.45, 52); note.visible = t > 22.45;
    };
  });
  wipe(24, C.paper, { from: [-300, 200], seed: 12 });

  // 4. 24 s: seeds. First the files that nobody deletes -----------------------------------------------------------
  scene(24, 26.5, (add) => {
    add(rect(C.paper));
    const win = add(new Win(clip('seeds'), { shade: .4 })), h = add(new Text('I might need these someday', { size: 124, wght: 780, align: 'center' })), no = add(new Hand('(I won’t)', { size: 150 }));
    return (t) => {
      const [fx, fy, s, sx, sy] = keys(t, [[24, [640, 330, 1.2, 0, -170]], [24.7, [640, 330, 1.22, 0, -170]], [25.4, [640, 330, 1.68, 0, -270], io], [26.5, [646, 334, 1.74, 0, -285]]]);
      win.focus(fx, fy, s, sx, sy - (1 - outExpo((t - 23.95) * 1.2)) * 900); win.rotation.set(-.03, Math.sin(t * .9) * .014, 0);
      win.at(keys(t, [[24, .85], [25.2, 2.0, (x) => x], [26.5, 2.04, (x) => x]]));
      pop(h, t, 24.1); h.position.set(0, 385, 0);
      no.position.set(400, 150, 0); no.rotation.z = .07; no.write(t, 25.35, 16); no.visible = t > 25.35;
    };
  });
  scene(26.5, 28, (add) => {
    add(rect(C.paper));
    const win = add(new Win(clip('seeds'), { shade: .4 })), top = add(rect(C.paper, W * 1.2, 420)), h = add(new Text('So shrink them to seeds', { size: 132, wght: 800, align: 'center' }));
    return (t) => {
      const [fx, fy, s, sx, sy] = keys(t, [[26.5, [650, 350, 1.62, 0, -230]], [26.8, [650, 354, 1.62, 0, -230]], [27.45, [800, 450, 1.9, 60, -190], io], [28, [810, 456, 1.98, 60, -190]]]);
      win.focus(fx, fy, s, sx, sy); win.rotation.set(0, Math.sin(t * .9) * .014, 0);
      win.at(win.clip.info.clicks[1] + t - 27.5); top.position.set(0, 530, 0); top.rotation.z = .01;
      pop(h, t, 26.52); h.position.set(0, 385, 0);
    };
  });
  // 28 s: the number loses its air, and what is left is a seed. It falls, and a leaf comes out
  scene(28, 29.5, (add) => {
    const bg = add(rect(C.ink)), n = add(new Text('23.9 GB', { size: 430, wdth: 118, wght: 900, color: C.white, align: 'center', track: -.04 }));
    const steps = ['23.9 GB', '17.2 GB', '9.8 GB', '3.1 GB', '0.4 GB', '0 GB'].map((x) => add(new Text(x, { size: 430, wdth: 118, wght: 900, color: C.white, align: 'center', track: -.04 })));
    const drop = () => { const q = new THREE.Shape(); q.moveTo(0, .62); q.bezierCurveTo(.16, .3, .42, .12, .42, -.16); q.bezierCurveTo(.42, -.42, .22, -.56, 0, -.56); q.bezierCurveTo(-.22, -.56, -.42, -.42, -.42, -.16); q.bezierCurveTo(-.42, .12, -.16, .3, 0, .62); return new THREE.Mesh(new THREE.ShapeGeometry(q, 32), flat(C.lime)); };
    const seed = add(drop()), leaf = [0, 1].map(() => add(new THREE.Mesh(wing(), flat(C.lime)))), stem = add(new Pen([[0, 0], [5, 60], [-4, 120], [2, 180]], { width: 13, seed: 3, color: C.lime, wobble: 1 }));
    n.visible = false;
    return (t) => {
      const u = t - 28, q = Math.min(5, Math.floor(clamp(u / .52) * 6)), k = clamp(u / .56), e = k ** 1.7;
      steps.forEach((x, i) => { x.visible = i === q && u < .6; if (x.visible) { x.draw((j) => ({ wdth: lerp(118, 62, e), y: noise(j + step(t, 24), i) * 14 * k, r: noise(j * 3 + step(t, 24), 9) * .08 * k })); x.scale.set(lerp(1, .13, e), lerp(1.04, .2, e), 1); x.position.set(0, lerp(-150, -20, e), 0); } });
      const b = spring(u - .5, 3.2, .4), fall = u < .7 ? 0 : Math.min(1, ((u - .7) / .3) ** 2), y = lerp(0, -330, fall), squash = u > 1 ? 1 - Math.exp(-(u - 1) * 9) * Math.cos((u - 1) * 34) * .38 : 1 + fall * .3;
      seed.visible = u > .5; seed.scale.set(130 * b * (2 - squash), 130 * b * squash, 1); seed.position.set(0, y - (1 - squash) * 40, 0);
      stem.position.set(0, -262, 0); stem.draw(outExpo(inv(1.02, 1.26, u)), t);
      leaf.forEach((m, i) => { const g = spring(u - 1.08 - i * .06, 2.8, .45), sd = i ? 1 : -1; m.visible = g > .01; m.position.set(0, -90 + i * 12, 0); m.rotation.z = -sd * (1.12 + Math.sin(t * 5 + i) * .05); m.scale.set(150 * g, 170 * g, 1); });
      bg.material.color.set(C.ink);
    };
  });
  scene(29.5, 32, (add) => {
    add(rect(C.cobalt));
    const win = add(new Win(clip('seeded'), { shade: .5 })), h = add(new Text('Same names. Same sizes. No space.', { size: 104, wght: 780, color: C.white, align: 'center' }));
    const tape = add(rect(C.ink, 1, 128)), note = add(new Hand('*open one and it grows back from your other copy', { size: 92, color: C.lime })), freed = add(new Pen(loop(262, 72, 5, 1.12), { width: 9, seed: 6 }));
    return (t) => {
      const [fx, fy, s, sx, sy] = keys(t, t < 30.5 ? [[29.5, [600, 320, 1.6, 0, -210]], [30.5, [596, 326, 1.68, 0, -240]]] : [[30.5, [660, 330, 1.82, 0, -300]], [32, [656, 332, 1.9, 0, -326]]]);
      win.focus(fx, fy, s, sx, sy - (1 - outExpo((t - 29.45) * 1.8)) * 500); win.rotation.set(0, Math.sin(t * .9) * .014, 0);
      win.at(t < 30.5 ? 1.2 + (t - 29.5) : 9.1 + (t - 30.5));
      freed.position.set(sx + (447 - fx) * s, sy - (81 - fy) * s, 0); freed.draw(t > 30.5 ? inv(30.72, 30.98, t) : 0, t);
      pop(h, t, 29.52, { gap: .04 }); h.position.set(0, 396, 0);
      const wide = (note.width + 120) * outExpo(inv(30.5, 30.8, t)); tape.visible = t > 30.5; tape.scale.x = Math.max(.01, wide); tape.position.set(-note.width / 2 - 60 + wide / 2, -416 - wide * .006, 0); tape.rotation.z = -.012;
      note.position.set(-note.width / 2, -448, 0); note.rotation.z = -.012; note.write(t, 30.56, 72); note.visible = t > 30.56;
    };
  });
  wipe(32, C.lime, { from: [-300, 200], seed: 12 });

  // 5. 32 s: the address bar, then the tree map -------------------------------------------------------------------
  scene(32, 38, later(18, (add) => {
    add(rect(C.lime));
    const win = add(new Win(clip('tree'), { shade: .34 }));
    const h1 = add(new Text('The address bar takes commands', { size: 108, wght: 760, wdth: 98, align: 'center' }));
    const h2 = add(new Text('So that’s where 51 GB went', { size: 118, wght: 800, wdth: 104, align: 'center' }));
    return (t) => {
      const [fx, fy, s, sx, sy] = keys(t, [[14, [700, 60, 2.7, 0, 60]], [14.7, [700, 140, 2.42, 0, -40], outExpo], [16.05, [700, 140, 2.5, 0, -40]], [16.9, [640, 360, 1.16, 0, -160], io], [18.32, [650, 380, 1.18, 0, -160]], [18.95, [1000, 500, 2.05, 90, -130], io], [19.35, [1000, 500, 2.1, 90, -130]], [20, [720, 450, 1.4, 0, -150], io]]);
      win.focus(fx, fy, s, sx, sy - (1 - outExpo(t - 13.95)) * 700);
      win.rotation.set(-.05 * (1 - inv(16, 17, t)), Math.sin(t * .9) * .014, 0);
      win.at(keys(t, [[14, 1.0], [14.6, 1.62, (x) => x], [16.0, 3.3, (x) => x], [17.0, 4.05, (x) => x], [19.0, 6.27, (x) => x], [20, 7.3, (x) => x]]));
      pop(h1, t, 14.12, { out: 16.0 }); h1.position.set(0, 385, 0); h1.visible = t < 16.4;
      // the headline lands crooked, stays crooked for a moment, and then somebody moves it
      const fix = spring(t - 17.72, 3.2, .38);
      pop(h2, t, 16.45, { out: 18.22 }); h2.visible = t > 16.4; h2.position.set(lerp(-46, 0, fix), lerp(352, 372, fix), 0); h2.rotation.z = lerp(-.046, 0, fix);
    };
  }));
  wipe(38, C.ink, { from: [500, -200], seed: 5, shades: .16 });

  // 6. 38 s: node_modules ----------------------------------------------------------------------------------------
  scene(38, 44, later(18, (add) => {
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
      win.at(keys(t, [[22, 3.75], [23.1, 4.7, (x) => x], [26, 7.4, (x) => x]]));
      pop(head, t, 22.55); head.position.set(0, 395, 0); head.visible = t > 22.5;
      const put = (o, lx, ly) => o.position.set(sx + (lx - fx) * s, sy - (ly - fy) * s, 0);
      const gone = inv(24.0, 24.12, t);
      put(miss, 400, 372); miss.draw(t < 24.12 ? inv(23.3, 23.56, t) : 0, t); put(x1, 400, 372); x1.draw(t < 24.12 ? inv(23.68, 23.88, t) : 0, t); miss.material.opacity = x1.material.opacity = 1 - gone;
      put(hit, 397, 411); hit.draw(inv(24.06, 24.4, t), t); put(size, 1229, 417); size.draw(inv(24.72, 24.96, t), t);
      put(there, 478, 480); there.rotation.z = .06; there.write(t, 24.42, 26); there.visible = t > 24.42;
    };
  }));
  wipe(44, C.red, { from: [-400, -300], seed: 21 });

  // 7. 44 s: the wrong file, and Ctrl+Z --------------------------------------------------------------------------
  scene(44, 50, later(18, (add) => {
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
  }));
  wipe(50, C.sky, { from: [500, -200], seed: 5 });

  // 8. 50 s: the storage graph -----------------------------------------------------------------------------------
  scene(50, 54, later(12, (add) => {
    add(rect(C.sky));
    const win = add(new Win(clip('storage'), { shade: .4 })), h = add(new Text('See the week your disk filled up', { size: 110, wght: 800, align: 'center' }));
    const ring = add(new Pen(loop(210, 330, 7, 1.14), { width: 12, seed: 6 })), oh = add(new Hand('oh. that week.', { size: 136 }));
    return (t) => {
      const [fx, fy, s, sx, sy] = keys(t, [[38, [860, 170, 2.3, 60, -90]], [39.3, [900, 175, 2.45, 60, -120]], [40, [640, 360, 1.3, 0, -170], io], [40.6, [640, 360, 1.32, 0, -170]], [41.2, [740, 250, 1.95, 0, -180], io], [42, [742, 250, 2.02, 0, -196]]]);
      win.focus(fx, fy, s, sx, sy - (1 - outExpo((t - 37.95) * 1.3)) * 900); win.rotation.set(0, Math.sin(t * .9) * .016, 0);
      win.at(keys(t, [[38, 1.7], [39.3, 3.4, (x) => x], [40.0, 4.5, (x) => x], [42, 6.9, (x) => x]]));
      pop(h, t, 38.06); h.position.set(0, 392, 0);
      const px = sx + (JUMP[0] - fx) * s, py = sy - (JUMP[1] - fy) * s;
      ring.position.set(px, py, 0); ring.draw(inv(41.05, 41.35, t), t); oh.position.set(px - 760, py + 60, 0); oh.rotation.z = .06; oh.write(t, 41.3, 26); oh.visible = t > 41.3;
    };
  }));

  // 9. 54 s: the disk manager. It is experimental, and the picture says it. Keep its label "Experimental" in the picture.
  // Keep the sidebar and the lock icon of the sample C: out of it: the app needs BitLocker off here ------------------------
  scene(54, 58, later(12, (add) => {
    add(rect(C.pink));
    const win = add(new Win(clip('disks'), { shade: .4 })), top = add(rect(C.pink, W * 1.2, 420)), h = add(new Text('Move space between drives', { size: 94, wght: 800, align: 'center' }));
    const tag = add(new THREE.Group()), soon = new Hand('back up first', { size: 92, color: C.white }); tag.add(rect(C.red, soon.width + 80, 116), soon); soon.position.set(-soon.width / 2, -26, 0);
    return (t) => {
      const cut = t >= 44.5, [fx, fy, s, sx, sy] = cut ? keys(t, [[44.5, [660, 300, 2.36, 0, -130]], [46, [660, 300, 2.42, 0, -130]]]) : keys(t, [[42, [760, 455, 2.05, 0, -190]], [42.6, [750, 455, 2.1, 0, -190]], [42.8, [735, 425, 2.15, 0, -185]], [43.3, [672, 374, 2.5, 0, -150], io], [44.5, [676, 372, 2.56, 0, -150]]]);
      win.focus(fx, fy, s, sx - (1 - outExpo((t - 41.95) * 1.4)) * 1900, sy);
      win.at(cut ? 9.0 + (t - 44.5) : keys(t, [[42, 2.75], [42.6, 3.38, (x) => x], [43.3, 4.95, (x) => x], [43.45, 5.6, (x) => x], [44.35, 6.75, (x) => x], [44.5, 6.9, (x) => x]]));
      top.position.set(0, 540, 0); top.rotation.z = -.012;
      pop(h, t, 42.04); h.position.set(-250, 392, 0);
      const e = spring(t - 42.75, 2.4, .5); tag.visible = e > .01; tag.position.set(706, 425, 0); tag.rotation.z = -.075; tag.scale.setScalar(Math.max(.001, lerp(1.9, 1, e))); if (e < .2) tag.scale.setScalar(.001);
    };
  }));
  wipe(58, C.paper, { from: [0, 420], seed: 33, n: 34 });

  // 10. 58 s: Git -------------------------------------------------------------------------------------------------
  scene(58, 64, later(16, (add) => {
    add(rect(C.paper));
    const N = 230, r = rng(8), pal = ['#7BD62B', '#FF4A6E', '#5B7CFF', '#A55BFF', '#2A36FF', '#0F1016'];
    const bars = Array.from({ length: N }, () => { const m = rect(pal[Math.floor(r() ** 1.3 * 6)], 5, 10); add(m); return { m, h: 12 + r() ** 3 * 60, j: r() }; });
    const win = add(new Win(clip('git'), { shade: .55 }));
    const a1 = add(new Text('Every commit you made,', { size: 104, wght: 760, align: 'center' })), a2 = add(new Text('right above the files it broke', { size: 104, wght: 760, align: 'center', color: C.cobalt }));
    const b1 = add(new Text('See who broke it', { size: 124, wght: 800, align: 'center' }));
    const me = add(new Hand('it was me', { size: 116 })), ar = add(new Pen([[0, 0], [-10, 60], [-70, 118], [-150, 132]], { width: 9, seed: 6 })), at = add(new Pen([[40, 34], [0, 0], [46, -30]], { width: 9, seed: 8 }));
    return (now) => {
      // the scene has a clock of its own, a little faster than the video
      const t = keys(now, [[42, 32], [44.8, 35.5, (x) => x], [48, 39.18, (x) => x]]), ft = keys(t, [[32, 1.35], [32.4, 1.6, (x) => x], [35.7, 5.15, (x) => x], [36.3, 6.0, (x) => x], [36.95, 7.4, (x) => x], [37.75, 8.8, (x) => x], [39.15, 9.3, (x) => x], [40, 11.2, (x) => x]]);
      win.at(ft);
      const [px] = win.clip.pointer(ft), follow = lerp(700, clamp(px, 560, 960), .8);
      const [fy, s, sy, m] = keys(t, [[32, [165, 2.05, -212, 0]], [35.85, [167, 2.2, -246, 0]], [36.55, [360, 1.2, -165, 1], io], [40, [360, 1.3, -165, 1]]]), fx = lerp(follow, 640, m);
      win.focus(fx, fy, s, 0, sy - (1 - outExpo((t - 31.95) * 1.2)) * 900); win.rotation.y = lerp(.05, 0, m) * Math.sin(t * .9); win.rotation.x = lerp(-.09, 0, m);
      const topY = win.position.y + 360 * s, cxs = win.position.x + (px - 640) * s;
      bars.forEach((b, i) => {
        const x = lerp(-W * .52, W * .52, i / (N - 1)), g = Math.exp(-(((x - cxs) / 120) ** 2)), up = spring(t - 32.25 - Math.abs(x) / 2600 - b.j * .1, 2.2, .5), away = 1 - inExpo(inv(35.6 + b.j * .2, 36.1 + b.j * .2, t));
        const pulse = 1 + .35 * Math.exp(-(((t * 8) % 1) * 3)) * (hash(i + Math.floor(t * 8) * 13) > .7 ? 1 : 0), h = Math.max(.01, (b.h * pulse + g * 60) * up * away);
        b.m.scale.set(5 + g * 3, Math.min(h, 102), 1); b.m.position.set(x, topY + Math.min(h, 102) / 2 - 3, 0);
      });
      pop(a1, t, 32.05, { out: 35.55 }); pop(a2, t, 33.3, { out: 35.6 }); a1.position.set(0, 420, 0); a2.position.set(0, 306, 0); a1.visible = a2.visible = t < 36.1;
      pop(b1, t, 36.45); b1.position.set(0, 392, 0); b1.visible = t > 36.4;
      me.position.set(-262, -350, 0); me.rotation.z = .06; me.write(t, 37.85, 20); me.visible = t > 37.85 && t < 39.2;
      ar.position.set(-190, -262, 0); ar.draw(t < 39.2 ? inv(38.34, 38.54, t) : 0, t); at.position.set(-342, -130, 0); at.draw(t < 39.2 ? inv(38.52, 38.62, t) : 0, t);
    };
  }));
  wipe(64, C.cobalt, { from: [300, 0], seed: 44, n: 20 });

  // 11. 64 s: the short clips, one on each second -------------------------------------------------------------------
  const SHORT = [['zip', 'zips', C.cobalt, C.white, 1.55, 1.7], ['library', 'films', C.pink, C.ink, 1.15, 1.6], ['quick', 'photos', C.lime, C.ink, 2.5, 4.3], ['games', 'games', C.red, C.white, 1.05, 1.6],
    ['code', 'code', C.sky, C.ink, 2.9, 1.9], ['docs', 'words inside PDFs', C.cobalt, C.white, 3.3, 1.6], ['term', 'terminals', C.pink, C.ink, 3.2, 2.4], ['palette', 'dark mode, obviously', C.ink, C.white, 2.7, 1.5]];
  SHORT.forEach(([name, word, bg, fg, f0, sp], i) => scene(64 + i, 65 + i, later(24, (add) => {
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
  })));

  // 12. 72 s: the appearances -------------------------------------------------------------------------------------
  scene(72, 76, later(26, (add) => {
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
  }));

  // 13. 76 s: the question ----------------------------------------------------------------------------------------
  scene(76, 79, later(26, (add) => {
    add(rect(C.ink));
    const s = 'is it vibecoded slop?', q = add(new Text(s, { size: 128, wght: 500, color: C.white, align: 'center' })), tt = typing(s, 50.2, 19, 14), caret = add(rect(C.lime, 10, 126));
    return (t) => {
      const n = tt.filter((x) => x <= t).length;
      q.draw((i) => ({ hide: i >= n })); const z = 1 + (t - 50) * .018; q.scale.setScalar(z); q.position.set(0, -40, 0);
      caret.visible = n < s.length || Math.floor((t - 51.5) * 2.4) % 2 === 0; caret.position.set((n >= s.length ? q.width / 2 + 16 : q.ch[n].x + 8) * z, 4, 0);
    };
  }));
  scene(79, 80, later(26, (add) => {
    add(rect(C.red));
    const n = add(new Text('no.', { size: 1000, wdth: 125, wght: 900, color: C.ink, align: 'center', track: -.04 }));
    return (t) => { const e = spring(t - 53 + .03, 3, .5); n.draw((i) => ({ wdth: lerp(80, 122, e), y: noise(i + step(t), 3) * 5 })); n.scale.setScalar(lerp(1.7, 1, e) + (t - 53) * .05); n.position.set(0, -300, 0); };
  }));
  scene(80, 82, later(26, (add) => {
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
  }));
  scene(82, 84, later(26, (add) => {
    add(rect(C.lime));
    const win = add(new Win(clip('who'), { shade: .4, pointer: false })), h = add(new Text('The app scanned my PC. It says', { size: 92, wght: 720, align: 'center' }));
    const o = add(new Pen(loop(1250, 84, 6, 1.1), { width: 13, seed: 6 })), ok = add(new Hand('ok, 6%', { size: 128 }));
    return (t) => {
      const e = spring(t - 55.98, 1.7, .62), [fx, fy, s, sx, sy] = keys(t, [[56, [640, 235, 2.0, 0, -180]], [58, [640, 240, 2.08, 0, -206]]]);
      win.focus(fx, fy, s, sx, sy - (1 - e) * 900); win.at(3.0 + (t - 56) * .3);
      pop(h, t, 56.05); h.position.set(0, 408, 0);
      const put = (q, lx, ly) => q.position.set(sx + (lx - fx) * s, sy - (ly - fy) * s, 0);
      put(o, 640, 324); o.draw(inv(56.4, 56.72, t), t);
      ok.position.set(612, -300, 0); ok.rotation.z = .07; ok.write(t, 56.72, 24); ok.visible = t > 56.72;
    };
  }));
  wipe(84, C.cobalt, { from: [0, 0], seed: 51, n: 30, d: .42 });

  // 14. 84 s: the end card. One fly is still here ------------------------------------------------------------------
  scene(84, 92, later(26, (add) => {
    add(rect(C.cobalt));
    const swarm = add(new Swarm(420, 9));
    const pic = add(picture(icon, [.0755, .0765, .848, .822], .25));
    const mk = (c) => add(new Text('Conqueror', { size: 252, wdth: 118, wght: 900, color: c, align: 'center', track: -.03 })), ghost = mk(C.lime), title = mk(C.white);
    const l1 = add(new Text('Windows 11 first, Linux right behind.', { size: 58, wght: 560, color: C.white, align: 'center' }));
    const l2 = add(new Text('Coming soon. I keep adding things.', { size: 58, wght: 560, color: C.sky, align: 'center' }));
    const pill = add(new THREE.Group()), url = new Text('github.com/CoolNinja2009', { size: 40, wght: 680, align: 'center' });
    pill.add(round(C.lime, 620, 86, 43), url); url.position.y = -14;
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
      // the letter that got away at the start comes back and sits on the last r
      const tx = title.ch[8].x + title.ch[8].adv * .56, ty = -30 + 252 * .60 + 38, v = inv(60.2, 62, t), w = ioSoft(v);
      fly.visible = t > 60.2; fly.position.set(lerp(1150, tx, w) + Math.sin(t * 7) * 90 * (1 - v), lerp(480, ty, w) + Math.cos(t * 9) * 70 * (1 - v) - land * 5 - dip, 0); fly.rotation.z = Math.sin(t * 6) * .4 * (1 - v) - land * .06;
      fly.flap(t, 1, t < 62 || t > 64.5 ? 21 : t % 1.25 < .2 ? 12 : 0);
      if (end > 0) { fly.position.y += inExpo(end) * 760; fly.position.x += end * end * 420; }
    };
  }));

  for (const [cut, color, o] of wipes) { const d = o.d ?? .6; scene(cut - d, cut, (add) => { const m = add(new Territory(color, o)); return (t) => m.draw((t - cut + d) / (d - .02)); }); }
  return list;
}
