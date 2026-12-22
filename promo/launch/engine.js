// The parts that the scenes of the launch video use. All of them are pure functions of the time, so each frame
// is the same on every run. One unit is one pixel of a 1920 x 1080 picture. The centre is 0,0 and y goes up.
import * as THREE from 'three';

export const W = 1920, H = 1080, DIST = 1700;
export const C = {
  cobalt: '#2A36FF', paper: '#E8ECF3', ink: '#0F1016', lime: '#A8FF2E', red: '#FF4A2B', white: '#FFFFFF', sky: '#A9CBFF',
  pink: '#FFB7DC', slate: '#7C8497',
};

// ---- numbers ------------------------------------------------------------------------------------------------
export const clamp = (x, a = 0, b = 1) => Math.min(b, Math.max(a, x));
export const lerp = (a, b, u) => a + (b - a) * u;
export const inv = (a, b, x) => clamp((x - a) / (b - a));
export const outExpo = (u) => (u >= 1 ? 1 : u <= 0 ? 0 : 1 - 2 ** (-10 * u));
export const inExpo = (u) => (u <= 0 ? 0 : u >= 1 ? 1 : 2 ** (10 * u - 10));
export const io = (u) => { u = clamp(u); return u < .5 ? 8 * u ** 4 : 1 - (-2 * u + 2) ** 4 / 2; };
export const ioSoft = (u) => { u = clamp(u); return u * u * u * (10 - 15 * u + 6 * u * u); };
/** A spring that starts at 0 at t = 0 and stops at 1. f: swings a second, d: damping (below 1 it goes past 1). */
export function spring(t, f = 2.4, d = .5) {
  if (t <= 0) return 0;
  const w = 2 * Math.PI * f, wd = w * Math.sqrt(1 - d * d);
  return 1 - Math.exp(-d * w * t) * (Math.cos(wd * t) + (d * w / wd) * Math.sin(wd * t));
}
export function rng(seed) {
  let a = seed >>> 0;
  return () => { a = (a + 0x6D2B79F5) | 0; let t = Math.imul(a ^ (a >>> 15), 1 | a); t = (t + Math.imul(t ^ (t >>> 7), 61 | t)) ^ t; return ((t ^ (t >>> 14)) >>> 0) / 4294967296; };
}
export const hash = (n) => { const s = Math.sin(n * 127.1 + 311.7) * 43758.5453; return s - Math.floor(s); };
export function noise(x, seed = 0) {
  const i = Math.floor(x), f = x - i, u = f * f * (3 - 2 * f);
  return lerp(hash(i + seed * 57.3), hash(i + 1 + seed * 57.3), u) * 2 - 1;
}
/** Mix keyframes: [[t, v], [t, v, ease], ...]. v is a number or an array. The ease belongs to the way to its key. */
export function keys(t, ks) {
  if (t <= ks[0][0]) return ks[0][1];
  for (let i = 1; i < ks.length; i++) {
    if (t < ks[i][0]) {
      const u = (ks[i][2] || ioSoft)((t - ks[i - 1][0]) / (ks[i][0] - ks[i - 1][0])), a = ks[i - 1][1], b = ks[i][1];
      return Array.isArray(a) ? a.map((v, k) => lerp(v, b[k], u)) : lerp(a, b, u);
    }
  }
  return ks[ks.length - 1][1];
}
/** The times at which a person presses the keys for this text. */
export function typing(text, t0, cps, seed) {
  const r = rng(seed), out = [];
  let t = t0;
  for (const c of text) { out.push(t); t += (1 / cps) * (.5 + r() * .95) * (c === ' ' ? 1.5 : ',.'.includes(c) ? 1.8 : 1); }
  out.push(t);
  return out;
}

// ---- type ---------------------------------------------------------------------------------------------------
let FONT = null;
const geoCache = new Map();
export const setGlyphs = (g) => { FONT = g; };

function axis(list, v) {
  if (list.length === 1) return [0, 0, 0];
  v = clamp(v, list[0], list[list.length - 1]);
  const i = v < list[1] ? 0 : 1;
  return [i, i + 1, (v - list[i]) / (list[i + 1] - list[i])];
}
function mixGlyph(f, ch, wdth, wght) {
  const g = f.g[ch] || f.g['?'], n = f.wght.length;
  const [a, b, u] = axis(f.wdth, wdth), [c, d, v] = axis(f.wght, wght);
  const m = [[a * n + c, (1 - u) * (1 - v)], [a * n + d, (1 - u) * v], [b * n + c, u * (1 - v)], [b * n + d, u * v]].filter((x) => x[1] > 0);
  if (!m.length) m.push([0, 1]);
  const adv = m.reduce((s, [k, w]) => s + g[k][0] * w, 0);
  return [adv, () => g[m[0][0]][1].map((op, i) => op.map((x, j) => (j ? m.reduce((s, [k, w]) => s + g[k][1][i][j] * w, 0) : x)))];
}
function buildGeo(ops) {
  const contours = [];
  let cur = null, x = 0, y = 0;
  const quad = (cx, cy, ex, ey) => { const sx = x, sy = y; for (let i = 1; i <= 9; i++) { const u = i / 9, k = 1 - u; cur.push(new THREE.Vector2(k * k * sx + 2 * k * u * cx + u * u * ex, k * k * sy + 2 * k * u * cy + u * u * ey)); } x = ex; y = ey; };
  for (const o of ops) {
    if (o[0] === 'm') { cur = [new THREE.Vector2(o[1], o[2])]; x = o[1]; y = o[2]; contours.push(cur); }
    else if (o[0] === 'l') { x = o[1]; y = o[2]; cur.push(new THREE.Vector2(x, y)); }
    else if (o[0] === 'q') {
      const p = o.slice(1), n = p.length / 2;
      for (let i = 0; i < n - 1; i++) {
        const cx = p[i * 2], cy = p[i * 2 + 1], last = i === n - 2;
        quad(cx, cy, last ? p[2 * n - 2] : (cx + p[i * 2 + 2]) / 2, last ? p[2 * n - 1] : (cy + p[i * 2 + 3]) / 2);
      }
    }
  }
  const pos = [], idx = [];
  const clean = contours.map((c) => { const z = c.filter((p, i) => !i || p.distanceToSquared(c[i - 1]) > 1e-10); if (z.length > 1 && z[0].distanceToSquared(z[z.length - 1]) < 1e-10) z.pop(); return z; }).filter((c) => c.length > 2);
  const outer = clean.filter((c) => THREE.ShapeUtils.area(c) < 0), holes = clean.filter((c) => THREE.ShapeUtils.area(c) >= 0);
  const inside = (p, c) => { let r = false; for (let i = 0, j = c.length - 1; i < c.length; j = i++) if ((c[i].y > p.y) !== (c[j].y > p.y) && p.x < ((c[j].x - c[i].x) * (p.y - c[i].y)) / (c[j].y - c[i].y) + c[i].x) r = !r; return r; };
  for (const c of outer) {
    const hs = holes.filter((h) => inside(h[0], c)), base = pos.length / 3;
    for (const f of THREE.ShapeUtils.triangulateShape(c, hs)) idx.push(...f.map((k) => k + base));
    for (const p of [c, ...hs].flat()) pos.push(p.x, p.y, 0);
  }
  const g = new THREE.BufferGeometry();
  g.setAttribute('position', new THREE.Float32BufferAttribute(pos, 3));
  g.setIndex(idx);
  return g;
}
export function glyph(font, ch, wdth, wght) {
  const f = FONT[font];
  const w = f.wdth.length > 1 ? Math.round(clamp(wdth, 62, 125) * 2) / 2 : 100, g = f.wght.length > 1 ? Math.round(clamp(wght, 100, 900) / 10) * 10 : 600;
  const key = font + ch + w + '/' + g;
  let e = geoCache.get(key);
  if (!e) { const [adv, ops] = mixGlyph(f, ch, w, g); e = { adv, geo: ch === ' ' ? null : buildGeo(ops()) }; geoCache.set(key, e); }
  return e;
}
export const flat = (color, o = {}) => new THREE.MeshBasicMaterial({ color, transparent: true, depthTest: false, depthWrite: false, side: THREE.DoubleSide, ...o });

/** One line of text. draw(fn): fn(i, n, ch) gives the state of each letter: x y r s sx sy wdth wght hide color. */
export class Text extends THREE.Group {
  constructor(text, { font = 'archivo', size = 100, wdth = 100, wght = 700, color = C.ink, track = -.012, align = 'left' } = {}) {
    super();
    Object.assign(this, { text, o: { font, size, wdth, wght, track, align }, mat: flat(color), width: 0 });
    this.ch = [...text].map((c) => { const m = new THREE.Mesh(undefined, this.mat); this.add(m); return { c, m }; });
    this.draw();
  }
  color(c) { this.mat.color.set(c); return this; }
  draw(fn) {
    const { font, size, track, align } = this.o, n = this.ch.length, st = [];
    let x = 0;
    for (let i = 0; i < n; i++) {
      const s = fn ? fn(i, n, this.ch[i].c) || {} : {}, g = glyph(font, this.ch[i].c, s.wdth ?? this.o.wdth, s.wght ?? this.o.wght);
      st.push([s, g, x]);
      if (!s.gone) x += (g.adv + track) * size * (s.adv ?? 1);
    }
    this.width = x - track * size;
    const off = align === 'center' ? -this.width / 2 : align === 'right' ? -this.width : 0;
    for (let i = 0; i < n; i++) {
      const [s, g, x0] = st[i], m = this.ch[i].m;
      m.visible = !!g.geo && !s.hide && !s.gone && (s.s ?? 1) > .001;
      this.ch[i].x = off + x0; this.ch[i].adv = g.adv * size;
      if (!m.visible) continue;
      m.geometry = g.geo;
      const k = size * (s.s ?? 1), kx = k * (s.sx ?? 1), ky = k * (s.sy ?? 1), hw = g.adv / 2, hh = .35, r = s.r ?? 0;
      // turn and scale around the middle of the letter
      m.rotation.z = r;
      m.scale.set(kx, ky, 1);
      const cx = off + x0 + hw * size, cy = hh * size;
      m.position.set(cx + (s.x ?? 0) - (Math.cos(r) * hw * kx - Math.sin(r) * hh * ky), cy + (s.y ?? 0) - (Math.sin(r) * hw * kx + Math.cos(r) * hh * ky), s.z ?? 0);
      if (s.color) { if (!m.own) m.own = flat(s.color); m.own.color.set(s.color); m.material = m.own; } else m.material = this.mat;
    }
    return this;
  }
}

// ---- shapes -------------------------------------------------------------------------------------------------
const unitQuad = new THREE.PlaneGeometry(1, 1);
export function rect(color, w = W * 1.5, h = H * 1.5) { const m = new THREE.Mesh(unitQuad, flat(color)); m.scale.set(w, h, 1); return m; }

const RR = `float rr(vec2 p, vec2 b, float r){ vec2 q = abs(p) - b + r; return length(max(q, 0.)) + min(max(q.x, q.y), 0.) - r; }`;
const VS = `varying vec2 u; void main(){ u = uv; gl_Position = projectionMatrix * modelViewMatrix * vec4(position, 1.); }`;
export function round(color, w, h, r) {
  const m = new THREE.Mesh(unitQuad, new THREE.ShaderMaterial({
    transparent: true, depthTest: false, depthWrite: false, side: THREE.DoubleSide, vertexShader: VS,
    uniforms: { c: { value: new THREE.Color(color) }, s: { value: new THREE.Vector2(w, h) }, r: { value: r }, a: { value: 1 } },
    fragmentShader: `varying vec2 u; uniform vec3 c; uniform vec2 s; uniform float r, a; ${RR}
      void main(){ float d = rr((u - .5) * s, s * .5, r); float w = max(fwidth(d), 1e-4); gl_FragColor = vec4(c, a * (1. - smoothstep(-w, w * .2, d))); }`,
  }));
  m.scale.set(w, h, 1);
  return m;
}
function shadow(w, h, r, blur, alpha, dy) {
  const pad = blur * 2.4, sw = w + pad * 2, sh = h + pad * 2;
  const m = new THREE.Mesh(unitQuad, new THREE.ShaderMaterial({
    transparent: true, depthTest: false, depthWrite: false, side: THREE.DoubleSide, vertexShader: VS,
    uniforms: { s: { value: new THREE.Vector2(sw, sh) }, b: { value: new THREE.Vector2(w / 2, h / 2) }, r: { value: r }, k: { value: blur }, a: { value: alpha }, c: { value: new THREE.Color('#04050C') } },
    fragmentShader: `varying vec2 u; uniform vec2 s, b; uniform vec3 c; uniform float r, k, a; ${RR}
      void main(){ float d = rr((u - .5) * s, b, r); float x = clamp(.5 - d / (k * 2.), 0., 1.); gl_FragColor = vec4(c, a * x * x * (3. - 2. * x)); }`,
  }));
  m.scale.set(sw, sh, 1); m.position.y = dy;
  return m;
}

// ---- footage ------------------------------------------------------------------------------------------------
export const clips = new Map();
/** Recorded frames of the real app, and the path of the pointer in the same take. */
export class Clip {
  constructor(name, info) {
    Object.assign(this, { name, info, want: -1, have: -1, pending: null });
    this.tex = new THREE.Texture();
    this.tex.colorSpace = THREE.NoColorSpace;
    this.tex.generateMipmaps = true; this.tex.minFilter = THREE.LinearMipmapLinearFilter; this.tex.anisotropy = 16;
    clips.set(name, this);
  }
  at(t) { this.want = clamp(Math.round(t * 60), this.info.first, this.info.last); }
  async load(renderer) {
    if (this.want === this.have || this.want < 0) return;
    const r = await fetch(`/frames/${this.name}/${String(this.want).padStart(5, '0')}.jpg`);
    if (!r.ok) throw new Error(`no frame ${this.name} ${this.want}`);
    const bmp = await createImageBitmap(await r.blob(), { imageOrientation: 'flipY', colorSpaceConversion: 'none' });
    this.tex.image?.close?.();
    this.tex.image = bmp; this.tex.flipY = false; this.tex.needsUpdate = true;
    renderer.initTexture(this.tex);
    this.have = this.want;
  }
  pointer(t) {
    const p = this.info.path;
    if (!p.length) return [794, 504];
    if (t <= p[0][0]) return [this.info.size[0] * .62, this.info.size[1] * .7];
    let a = 0, b = p.length - 1;
    while (b - a > 1) { const m = (a + b) >> 1; if (p[m][0] <= t) a = m; else b = m; }
    const u = clamp((t - p[a][0]) / Math.max(1e-4, p[b][0] - p[a][0]));
    return p[b][0] - p[a][0] > .05 ? [p[t >= p[b][0] ? b : a][1], p[t >= p[b][0] ? b : a][2]] : [lerp(p[a][1], p[b][1], u), lerp(p[a][2], p[b][2], u)];
  }
}
const arrowShape = () => { const s = new THREE.Shape(); [[0, 0], [0, -17.2], [4.1, -13.4], [6.7, -19.6], [9.7, -18.3], [7.1, -12.3], [12.6, -12.1]].forEach(([x, y], i) => (i ? s.lineTo(x, y) : s.moveTo(x, y))); return s; };

/** A window with footage. Its own units are the logical pixels of the app (1280 x 720). */
export class Win extends THREE.Group {
  constructor(clip, { shade = .5, pointer = true, radius = 11 } = {}) {
    super();
    this.clip = clip;
    this.add(shadow(1280, 720, 14, 70, shade, -34), shadow(1280, 720, 12, 14, shade * .7, -6));
    this.mat = new THREE.ShaderMaterial({
      transparent: true, depthTest: false, depthWrite: false, side: THREE.DoubleSide, vertexShader: VS,
      uniforms: { t: { value: clip.tex }, r: { value: radius }, a: { value: 1 }, lo: { value: 0 }, hi: { value: 1 } },
      fragmentShader: `varying vec2 u; uniform sampler2D t; uniform float r, a, lo, hi; ${RR}
        void main(){ vec2 s = vec2(1280., 720.); float d = rr((u - .5) * s, s * .5, r); float w = max(fwidth(d), 1e-4);
          if (u.x < lo || u.x > hi) discard;
          vec3 c = texture2D(t, u).rgb; c = mix(c, vec3(1.), .16 * (1. - smoothstep(0., 1.4, abs(d + .9))));
          gl_FragColor = vec4(c, a * (1. - smoothstep(-w, w * .2, d))); }`,
    });
    this.face = new THREE.Mesh(new THREE.PlaneGeometry(1280, 720), this.mat);
    this.add(this.face);
    this.cur = new THREE.Group();
    const big = new THREE.Mesh(new THREE.ShapeGeometry(arrowShape()), flat('#FFFFFF')), small = new THREE.Mesh(new THREE.ShapeGeometry(arrowShape()), flat('#0B0B10'));
    big.scale.setScalar(1.24); big.position.set(-1.3, 2.7, 0);
    this.ring = new THREE.Mesh(new THREE.RingGeometry(.86, 1, 48), flat(C.lime));
    this.cur.add(this.ring, big, small);
    this.cur.visible = pointer;
    this.add(this.cur);
    this.k = 1.55;
  }
  at(ft) {
    this.clip.at(ft);
    if (!this.cur.visible) return this;
    const [x, y] = this.clip.pointer(ft);
    this.cur.position.set(x - 640, 360 - y, 0);
    let press = 0, ring = 0;
    for (const c of this.clip.info.clicks) { const d = ft - c; if (d > -.06 && d < .5) { press = Math.max(press, d < 0 ? 1 + d / .06 : Math.exp(-d * 16)); if (d >= 0) ring = Math.max(ring, 1 - d / .5); } }
    this.cur.scale.setScalar(this.k * (1 - press * .2));
    this.ring.visible = ring > 0; this.ring.scale.setScalar(6 + outExpo(1 - ring) * 22); this.ring.material.opacity = ring * .9;
    return this;
  }
  /** Puts the app pixel (lx, ly) at the screen place (sx, sy), at the scale s. */
  focus(lx, ly, s, sx = 0, sy = 0) { this.scale.setScalar(s); this.position.set(sx - (lx - 640) * s, sy - (360 - ly) * s, this.position.z); return this; }
}

// ---- the pen ------------------------------------------------------------------------------------------------
/** A line by hand: it has a changing width, and it "boils" at ten drawings a second. */
export class Pen extends THREE.Mesh {
  constructor(pts, { width = 9, color = C.red, seed = 1, wobble = 2.2 } = {}) {
    const N = 170, g = new THREE.BufferGeometry();
    g.setAttribute('position', new THREE.BufferAttribute(new Float32Array(N * 6), 3));
    const ix = []; for (let i = 0; i < N - 1; i++) ix.push(i * 2, i * 2 + 1, i * 2 + 2, i * 2 + 1, i * 2 + 3, i * 2 + 2);
    g.setIndex(ix);
    super(g, flat(color));
    this.frustumCulled = false;
    this.p = new THREE.CatmullRomCurve3(pts.map(([x, y]) => new THREE.Vector3(x, y, 0)), false, 'centripetal').getSpacedPoints(N - 1);
    Object.assign(this, { N, w: width, seed, wob: wobble });
  }
  draw(u, t) {
    this.visible = u > .004;
    if (!this.visible) return this;
    const s = this.seed + Math.floor(t * 10) * 3.7, a = this.geometry.attributes.position, { N, p } = this;
    const q = (i) => { const v = p[clamp(i, 0, N - 1)]; return [v.x + noise(i * .11, s) * this.wob, v.y + noise(i * .11 + 40, s) * this.wob]; };
    for (let i = 0; i < N; i++) {
      const [x, y] = q(i), [x1, y1] = q(i + 1), [x0, y0] = q(i - 1), dx = x1 - x0, dy = y1 - y0, l = Math.hypot(dx, dy) || 1;
      const e = i / (N - 1), w = this.w * .5 * (.72 + .3 * noise(i * .06, this.seed) + .1 * noise(i * .4, s)) * Math.min(1, .35 + e * 14, .25 + Math.max(0, u - e) * 26);
      a.setXYZ(i * 2, x - dy / l * w, y + dx / l * w, 0); a.setXYZ(i * 2 + 1, x + dy / l * w, y - dx / l * w, 0);
    }
    a.needsUpdate = true;
    this.geometry.setDrawRange(0, Math.floor(clamp(u) * (N - 1)) * 6);
    return this;
  }
}
/** An ellipse as a person draws it: the two ends do not meet. */
export function loop(w, h, seed = 1, turns = 1.12) {
  const r = rng(seed), out = [], a0 = 2.3 + r() * .5;
  for (let i = 0; i <= 22; i++) { const u = i / 22, a = a0 - u * turns * Math.PI * 2, k = 1 + (u - .5) * .11 + (r() - .5) * .035; out.push([Math.cos(a) * w / 2 * k, Math.sin(a) * h / 2 * (k + u * .05)]); }
  return out;
}
/** Handwriting: the letters appear one after another, and each drawing is a little different. */
export class Hand extends Text {
  constructor(text, o = {}) { super(text, { font: 'caveat', size: 66, color: C.red, track: .004, ...o }); }
  write(t, t0, cps = 26) {
    const d = Math.floor(t * 8);
    return this.draw((i) => { const u = clamp((t - t0) * cps - i); return { hide: u <= 0, s: .8 + .2 * u, r: noise(i * 3 + d * 7.1, 3) * .022, y: noise(i * 5 + d * 3.3, 9) * 1.3 + Math.sin(i * 1.3) * 1.4 }; });
  }
}

// ---- territory: the transition is a tree map that fills the screen --------------------------------------------
function split(x, y, w, h, n, r, out) {
  if (n <= 1) { out.push([x, y, w, h]); return; }
  const k = .32 + r() * .36, a = Math.max(1, Math.round(n * k));
  if (w > h) { split(x, y, w * k, h, a, r, out); split(x + w * k, y, w * (1 - k), h, n - a, r, out); }
  else { split(x, y, w, h * k, a, r, out); split(x, y + h * k, w, h * (1 - k), n - a, r, out); }
}
export class Territory extends THREE.Group {
  constructor(color, { n = 26, seed = 3, from = [0, 0], shades = .1 } = {}) {
    super();
    const r = rng(seed), list = [];
    split(-W / 2 - 60, -H / 2 - 60, W + 120, H + 120, n, r, list);
    const base = new THREE.Color(color);
    this.base = base;
    this.tiles = list.map(([x, y, w, h]) => {
      const m = rect(color, w + 1.5, h + 1.5), tint = (r() - .5) * 2 * shades;
      const c2 = base.clone().lerp(new THREE.Color(tint > 0 ? '#FFFFFF' : '#000000'), Math.abs(tint) + .02);
      this.add(m);
      return { m, x: x + w / 2, y: y + h / 2, w: w + 1.5, h: h + 1.5, c2, dir: Math.floor(r() * 4), d: Math.hypot(x + w / 2 - from[0], y + h / 2 - from[1]) / 1200 + r() * .16 };
    });
  }
  /** u from 0 (nothing) to 1 (the screen is full). */
  draw(u) {
    this.visible = u > 0;
    if (!this.visible) return this;
    for (const k of this.tiles) {
      const e = outExpo(clamp((u * 1.9 - k.d * .8) / .62));
      k.m.visible = e > .002;
      const vert = k.dir > 1, sg = k.dir % 2 ? 1 : -1;
      k.m.scale.set(vert ? k.w : k.w * e, vert ? k.h * e : k.h, 1);
      k.m.position.set(k.x + (vert ? 0 : sg * k.w * (1 - e) / 2), k.y + (vert ? sg * k.h * (1 - e) / 2 : 0), 0);
      k.m.material.color.copy(k.c2).lerp(this.base, ioSoft(inv(.62, 1, u)));
    }
    return this;
  }
}

// ---- the swarm of files --------------------------------------------------------------------------------------
export class Swarm extends THREE.InstancedMesh {
  constructor(n, seed = 5) {
    const s = new THREE.Shape(); [[-.36, -.5], [.36, -.5], [.36, .26], [.12, .5], [-.36, .5]].forEach(([x, y], i) => (i ? s.lineTo(x, y) : s.moveTo(x, y)));
    super(new THREE.ShapeGeometry(s), new THREE.MeshBasicMaterial({ side: THREE.DoubleSide, transparent: true, depthTest: false }), n);
    this.frustumCulled = false;
    const r = rng(seed), pal = ['#2A36FF', '#0F1016', '#FF4A2B', '#A8FF2E', '#FFFFFF', '#A9CBFF', '#FFB7DC'], wt = [.24, .2, .14, .14, .14, .08, .06];
    this.k = [];
    for (let i = 0; i < n; i++) {
      let q = r(), c = 0; while (q > wt[c]) { q -= wt[c]; c++; }
      this.setColorAt(i, new THREE.Color(pal[c]));
      this.k.push([r(), r(), r(), r(), r(), r()]);
    }
    this.o = new THREE.Object3D();
  }
  /** fn(i, k, o): put the object o at the place of file i. Return false to hide it. */
  draw(fn) {
    for (let i = 0; i < this.count; i++) { const o = this.o; o.scale.setScalar(1); if (fn(i, this.k[i], o) === false) o.scale.setScalar(0); o.updateMatrix(); this.setMatrixAt(i, o.matrix); }
    this.instanceMatrix.needsUpdate = true;
    return this;
  }
}
export { THREE };

/** A part of a picture with round corners. box is [left, top, width, height] in parts of the picture. The size is 1. */
export function picture(map, [l, t, w, h], r) {
  return new THREE.Mesh(unitQuad, new THREE.ShaderMaterial({
    transparent: true, depthTest: false, depthWrite: false, vertexShader: VS,
    uniforms: { t: { value: map }, b: { value: new THREE.Vector4(l, 1 - t - h, w, h) }, r: { value: r } },
    fragmentShader: `varying vec2 u; uniform sampler2D t; uniform vec4 b; uniform float r; ${RR}
      void main(){ float d = rr(u - .5, vec2(.5), r); float w = max(fwidth(d), 1e-5); gl_FragColor = vec4(texture2D(t, b.xy + u * b.zw).rgb, 1. - smoothstep(-w, w * .2, d)); }`,
  }));
}
