// The script of the launch video. It must look like the work of one person with a screen recorder: one plain background,
// the app in one place, one line of text below it that never moves, hard cuts, and a red pen for the jokes.
// SHOTS is the whole video. A shot has a length (d), a recording (clip), its clock (at), its view and its captions (cap).
// The deliberate mistakes: the typed "flies", "100 MB" with a correction, the circle that misses and the deleted file.
import { C, clamp, clips, Hand, inv, io, keys, loop, Pen, picture, rect, Text, THREE, typing, W, Win } from './engine.js';

const BASE = [640, 360, 1.24];            // the full window: x and y of the app in the middle, and the scale
const TOP = 465, MID = 75;                // the place of the app: half of its height, and its middle

// ---- the text at the start, with its typing error ---------------------------------------------------------------
const BAD = 'there are 403,684 flies', L1 = 'there are 403,684 files on this pc.', L2 = 'i can find about twelve of them.', KEEP = 19;
const t1 = typing(BAD, .5, 16, 4), tb = [0, 1, 2, 3].map((i) => t1[BAD.length] + .65 + i * .14), t2 = typing(L1.slice(KEEP), tb[3] + .3, 15, 8), t3 = typing(L2, t2[t2.length - 1] + .35, 16, 6);
const ON = t3[t3.length - 1] + .3;

/** Places for the pen and the handwriting: a place in the app, in its own pixels. */
const at = (w, o, x, y) => o.position.set(w.position.x + (x - 640) * w.scale.x, w.position.y + (360 - y) * w.scale.x, 0);
const ring = (w, h, x, y, u0, o = {}) => ({ pen: loop(w, h, o.seed ?? 4, 1.14), x, y, u0, len: .45, ...o });

export const SHOTS = [
  { name: 'typing', d: ON + 2.1, card: 'typing' },
  { name: 'title', d: 4.2, card: 'title' },
  // instant files. Do not cut between the click at 5.807 and the files at 7.1: the text says "about a second"
  { name: 'copy', d: 8.8, clip: 'instant', at: [[0, 4.95], [2.6, 4.95], [3.457, 5.807], [5.3, 7.65], [8.8, 7.9]], view: [[0, BASE]],
    cap: [[0, 'copying 100 GB of videos to another drive'], [4.9, '100 MB, ready in about a second']], unit: 6.1 },
  { name: 'rest', d: 4.6, clip: 'instant', at: [[0, 8.9], [4.6, 9.35]], view: [[0, [900, 480, 1.7]]], cap: [[0, 'the rest is still copying in the background']], pens: [ring(190, 40, 966, 567, 1.3)] },
  { name: 'plays', d: 6.6, clip: 'instant', at: [[0, 9.3], [.45, 9.75], [6.6, 9.8]], view: [[0, BASE]], cap: [[0, 'but i can already play the last one']], player: .8 },
  // seeds
  { name: 'someday', d: 4.6, clip: 'seeds', at: [[0, 1.3], [1, 2.04], [4.6, 2.04]], view: [[0, BASE]], cap: [[0, 'i might need these someday']], aside: [2, '(i won’t)'] },
  { name: 'shrink', d: 4.8, clip: 'seeds', at: [[0, 5.1], [1.8, 5.1], [3.14, 6.44], [4.8, 8.1]], view: [[0, [640, 360, 1.5]]], cap: [[0, 'so i shrink them to seeds']] },
  { name: 'names', d: 4.8, clip: 'seeded', at: [[0, 1.2], [4.8, 2.6]], view: [[0, [760, 330, 1.7]]], cap: [[0, 'same names, same sizes, no space used']] },
  { name: 'freed', d: 5.2, clip: 'seeded', at: [[0, 9.1], [5.2, 10.6]], view: [[0, [760, 280, 1.7]]], cap: [[0, 'open one and it comes back from the other copy']], pens: [ring(118, 36, 468, 81, 1.6, { seed: 5 })] },
  // the Tree view and Clean
  { name: 'tree', d: 5.4, clip: 'tree', at: [[0, 1.5], [3, 3.2], [3.4, 3.6], [5.4, 4.5]], view: [[0, [700, 260, 1.7]], [3.2, [700, 260, 1.7]], [4.2, BASE]], cap: [[0, 'type :view tree and see where 51 GB went']] },
  { name: 'modules', d: 3.6, clip: 'tree', at: [[0, 5.3], [1, 6.27], [3.6, 6.27]], view: [[0, BASE], [.5, BASE], [1.5, [1040, 480, 2]]], cap: [[0, 'oh look, node_modules']] },
  { name: 'clean', d: 5.8, clip: 'clean', at: [[0, 4.0], [5.8, 7.2]], view: [[0, [700, 380, 1.5]]], cap: [[0, '3 GB of code nobody here wrote']],
    pens: [ring(330, 60, 400, 372, 1.3, { seed: 3, end: 2.75 }), { pen: [[-150, -26], [-60, 22], [-90, -22], [20, 26], [0, -20], [100, 22], [150, -16]], x: 400, y: 372, u0: 1.95, len: .35, end: 2.75, seed: 5 }, ring(350, 72, 440, 411, 2.8, { seed: 9 })] },
  // undo
  { name: 'oops', d: 4.8, clip: 'undo', at: [[0, 2.0], [4.8, 5.35]], view: [[0, BASE]], cap: [[0, 'oops, i deleted the wrong file']] },
  { name: 'undo', d: 3.6, clip: 'undo', at: [[0, 5.35], [2, 7.35], [3.6, 7.5]], view: [[0, BASE]], cap: [[0, 'ctrl+z works on files too']] },
  // the storage graph
  { name: 'graph', d: 4.2, clip: 'storage', at: [[0, 1.7], [4.2, 3.5]], view: [[0, [860, 240, 1.8]]], cap: [[0, 'this graph shows when the space went']] },
  { name: 'week', d: 4.4, clip: 'storage', at: [[0, 5.2], [1.4, 6.6], [4.4, 6.9]], view: [[0, BASE]], cap: [[0, 'oh. that week.']], pens: [ring(110, 170, 776, 232, 1.9, { seed: 7 })] },
  // The disk manager is experimental, and the text says it. Keep its label "Experimental" in the picture. Keep the sidebar
  // (x below 254) and the lock icon of C: (y below 178) out of it: the app needs BitLocker off here.
  { name: 'disks', d: 4.2, clip: 'disks', at: [[0, 4.5], [.45, 4.95], [3.4, 6.9], [4.2, 7.2]], view: [[0, [690, 378, 2.36]]], cap: [[0, 'it can move space between drives']] },
  { name: 'careful', d: 4.2, clip: 'disks', at: [[0, 9.0], [4.2, 10.6]], view: [[0, [690, 354, 2.36]]], cap: [[0, 'it’s still experimental, so back up first']] },
  // Git and the small things
  { name: 'git', d: 5, clip: 'git', at: [[0, 1.6], [5, 5.2]], view: [[0, [760, 270, 1.7]]], cap: [[0, 'every commit, right above the files']] },
  { name: 'zip', d: 2.6, clip: 'zip', at: [[0, 1.3], [2.6, 3.2]], view: [[0, BASE]], cap: [[0, 'it also opens zips']] },
  { name: 'films', d: 2.8, clip: 'library', at: [[0, 2.4], [2.8, 4.6]], view: [[0, BASE]], cap: [[0, 'keeps films in one place']] },
  { name: 'words', d: 3.2, clip: 'docs', at: [[0, 2.0], [3.2, 5]], view: [[0, BASE]], cap: [[0, 'and finds words inside PDFs']] },
  { name: 'looks', d: 5.6, skins: ['light', 'nexus', 'ember', 'dark'], view: [[0, BASE]], cap: [[0, 'and you can change how it looks']] },
  { name: 'question', d: 8, card: 'question' },
  { name: 'who', d: 5.2, clip: 'who', at: [[0, 3.0], [5.2, 4.4]], view: [[0, [640, 260, 1.7]]], cap: [[0, 'the app scanned my pc and says 6% vibecoder']], pens: [ring(600, 40, 640, 324, 1.6, { seed: 6 })] },
  { name: 'end', d: 8, card: 'end' },
];
let sum = 0;
for (const s of SHOTS) { s.a = sum; sum = Math.round((sum + s.d) * 60) / 60; s.b = sum; }
export const DURATION = sum;
export const LOOK = { shutter: .5, grain: 0, drift: 0 };
export const warp = (t) => t;
const shot = (n) => SHOTS.find((s) => s.name === n);
/** music.py reads these times. */
export const CUES = {
  keys: [...t1.slice(0, -1), ...tb, ...t2.slice(0, -1), ...t3.slice(0, -1)].map((x) => +x.toFixed(4)),
  title: shot('title').a, quiet: shot('question').a, back: shot('question').a + 5, end: shot('end').a, dur: DURATION,
};

export const camera = () => ({ x: 0, y: 0, z: 0, r: 0 });

/** Puts the app pixel (x, y) in the middle of the place of the app. The window never leaves a gap when it is larger. */
function look(win, [x, y, s]) {
  const px = 640 * s > W / 2 ? clamp((640 - x) * s, -(640 * s - W / 2), 640 * s - W / 2) : 0, room = 360 * s - TOP;
  win.scale.setScalar(s); win.position.set(px, MID + (room > 0 ? clamp((y - 360) * s, -room, room) : 0), 0);
}

export function buildScenes(world, { icon }) {
  const list = [];
  const line = (text, o = {}) => new Text(text, { size: 60, wght: 560, wdth: 100, align: 'center', ...o });
  const big = { size: 92, wght: 560, align: 'left' }, X = -790;

  const cards = {
    typing(add) {
      const bad = add(line(BAD, big)), a = add(line(L1, big)), b = add(line(L2, big)), caret = add(rect(C.ink, 6, 96)), note = add(new Hand('on a good day', { size: 84 }));
      return (u) => {
        const n = (l) => l.filter((x) => x <= u).length, wrong = u < t2[0], k = wrong ? n(t1.slice(0, -1)) - n(tb) : KEEP + n(t2.slice(0, -1)), m = n(t3.slice(0, -1));
        for (const [q, y, c] of [[bad, 60, wrong ? k : 0], [a, 60, wrong ? 0 : k], [b, -90, m]]) { q.position.set(X, y, 0); q.draw((i) => ({ hide: i >= c })); }
        const q = m ? b : wrong ? bad : a, c = m || k; caret.visible = Math.floor(u * 1.9) % 2 === 0 || (u > .5 && u < ON - .3 && !(u > t1[BAD.length] && u < tb[0]));
        caret.position.set(X + (c === 0 ? 0 : c >= q.ch.length ? q.width : q.ch[c].x) + 8, (m ? -90 : 60) + 31, 0);
        note.position.set(X + b.width - 380, -240, 0); note.rotation.z = .04; note.write(u, ON, 20);
      };
    },
    title(add) {
      const pic = add(picture(icon, [.0755, .0765, .848, .822], .25)), a = add(line('Conqueror', { ...big, size: 150, wght: 700 })), b = add(line('a file manager i’m making for windows', { ...big, size: 66 }));
      return (u) => { pic.scale.setScalar(250); pic.position.set(-640, 20, 0); a.position.set(-460, 30, 0); b.position.set(-452, -80, 0); b.visible = u > .9; };
    },
    question(add) {
      const s = 'is it vibecoded slop?', tt = typing(s, .6, 14, 14), q = add(line(s, big)), no = add(line('no.', big)), it = add(line('it’s rage-prompted craft.', big)), under = add(new Pen([[0, 0], [80, 9], [170, -3], [250, 6]], { width: 8, seed: 12 }));
      return (u) => {
        q.position.set(X, 150, 0); q.draw((i) => ({ hide: u < tt[i] })); no.position.set(X, 0, 0); no.visible = u > 3.7; it.position.set(X, -150, 0); it.visible = u > 5;
        under.position.set(X + it.ch[19].x, -178, 0); under.draw(inv(6, 6.4, u), u);
      };
    },
    end(add) {
      const pic = add(picture(icon, [.0755, .0765, .848, .822], .25)), a = add(line('Conqueror', { ...big, size: 150, wght: 700 }));
      const l = ['coming soon. windows 11 first, then linux', 'made by one person and way too many prompts', 'github.com/CoolNinja2009'].map((x, i) => add(line(x, { ...big, size: 60, color: i === 2 ? C.cobalt : C.ink })));
      return (u) => { pic.scale.setScalar(250); pic.position.set(-665, 230, 0); a.position.set(-485, 180, 0); l.forEach((x, i) => { x.position.set(X, -30 - i * 105, 0); x.visible = u > [.6, 1.6, 2.8][i]; }); };
    },
  };

  for (const s of SHOTS) {
    const g = new THREE.Group(), add = (o) => { g.add(o); return o; };
    world.add(g); add(rect(C.paper));
    if (s.card) { const f = cards[s.card](add); list.push({ a: s.a, b: s.b, g, draw: (t) => f(t - s.a) }); continue; }
    const wins = (s.skins ? s.skins.map((n) => 'skin_' + n) : [s.clip]).map((n) => add(new Win(clips.get(n), { shade: .3, pointer: !s.skins })));
    const pl = s.player && add(new Win(clips.get('player'), { pointer: false, shade: .7 }));
    const pens = (s.pens || []).map((p) => ({ ...p, o: add(new Pen(p.pen, { width: 7, seed: p.seed ?? 4 })) }));
    add(rect(C.paper, W * 1.2, 300)).position.set(0, MID - TOP - 150, 0);   // the strip for the text
    const caps = s.cap.map(([u, x]) => ({ u, x: add(line(x)) }));
    const aside = s.aside && add(new Hand(s.aside[1], { size: 78 }));
    const fix = s.unit && { a: add(new Pen([[-6, 12], [34, 34], [66, 14], [104, 36]], { width: 8, seed: 5 })), b: add(new Hand('GB', { size: 92 })) };
    list.push({ a: s.a, b: s.b, g, draw(t) {
      const u = t - s.a, k = s.skins ? Math.min(wins.length - 1, Math.floor(u / s.d * wins.length)) : 0, w = wins[k];
      wins.forEach((x, i) => { x.visible = i === k; });
      look(w, keys(u, s.view.map(([a, v]) => [a, v, io]))); w.at(s.skins ? 2.4 : keys(u, s.at.map(([a, v]) => [a, v, (x) => x])));
      if (pl) { pl.visible = u > s.player; pl.scale.setScalar(1.06); pl.position.set(0, MID - 10, 0); pl.at(Math.max(0, u - s.player)); }
      for (const p of pens) { at(w, p.o, p.x, p.y); p.o.scale.setScalar(w.scale.x); p.o.draw(u < (p.end ?? 99) ? inv(p.u0, p.u0 + p.len, u) : 0, t); }
      caps.forEach((c, i) => { c.x.visible = u >= c.u && u < (caps[i + 1]?.u ?? 99); c.x.position.set(0, -486, 0); });
      if (aside) { aside.position.set(caps[0].x.width / 2 + 34, -484, 0); aside.rotation.z = .04; aside.write(u, s.aside[0], 14); }
      if (fix) { const c = caps[1].x.ch[4]; fix.a.position.set(c.x, -486, 0); fix.a.draw(inv(s.unit, s.unit + .3, u), t); fix.b.position.set(c.x - 4, -440, 0); fix.b.rotation.z = .06; fix.b.write(u, s.unit + .55, 8); }
    } });
  }
  return list;
}
