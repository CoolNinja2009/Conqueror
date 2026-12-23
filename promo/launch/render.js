// Renders the launch video in headless Edge, frame by frame. The clock is the frame number, so nothing drops.
//   node render.js --work <folder> --times 1,2.5,9            stills in <work>/stills
//   node render.js --work <folder> --out a.mp4 [--from 0] [--to 20] [--size 1920x1080] [--sub 10] [--cut flashy]
// <work> has frames/<take>/00001.jpg, frames.json and glyphs.json (see README.md).
import { spawn } from 'node:child_process';
import fs from 'node:fs';
import http from 'node:http';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { chromium } from 'playwright-core';

const HERE = path.dirname(fileURLToPath(import.meta.url));
const A = {};
process.argv.slice(2).forEach((a, i, v) => { if (a.startsWith('--')) A[a.slice(2)] = v[i + 1] ?? '1'; });
const work = path.resolve(A.work), fps = 60, [W, H] = (A.size || '1920x1080').split('x').map(Number);
const TYPES = { '.html': 'text/html', '.js': 'text/javascript', '.json': 'application/json', '.jpg': 'image/jpeg', '.png': 'image/png' };

let sink = null;      // where the raw frames go
const server = http.createServer((q, r) => {
  const u = decodeURIComponent(q.url.split('?')[0]);
  if (q.method === 'POST') {
    const b = [];
    q.on('data', (d) => b.push(d));
    q.on('end', () => { const all = Buffer.concat(b); const done = () => r.end('ok'); sink(all, u, done); });
    return;
  }
  const f = u.startsWith('/frames') || u === '/glyphs.json' ? path.join(work, u) : u.startsWith('/res/') ? path.join(HERE, '..', '..', u) : path.join(HERE, u === '/' ? 'index.html' : u);
  fs.readFile(f, (e, d) => { r.writeHead(e ? 404 : 200, { 'content-type': TYPES[path.extname(f)] || 'application/octet-stream' }); r.end(e ? '' : d); });
});
await new Promise((ok) => server.listen(0, '127.0.0.1', ok));
const browser = await chromium.launch({ channel: 'msedge', headless: true, args: ['--js-flags=--expose-gc', '--use-angle=d3d11', '--enable-gpu', '--ignore-gpu-blocklist', '--force-color-profile=srgb'] });
const page = await browser.newPage({ viewport: { width: 960, height: 540 } });
let failed = false;
page.on('console', (m) => { if (m.type() === 'error' || m.text().startsWith('!')) console.log('[page]', m.text().slice(0, 600)); });
page.on('pageerror', (e) => { failed = true; console.log('[page error]', e.stack?.slice(0, 800)); });
await page.goto(`http://127.0.0.1:${server.address().port}/?w=${W}&h=${H}&sub=${A.sub || 10}&cut=${A.cut || 'plain'}`);
await page.waitForFunction(() => window.__ready, null, { timeout: 60000 });
fs.writeFileSync(path.join(work, `cues-${A.cut || 'plain'}.json`), JSON.stringify(await page.evaluate(() => window.__cues)));
const dur = await page.evaluate(() => window.__duration);

const times = A.times ? A.times.split(',').map(Number) : null;
const f0 = Math.round((A.from || 0) * fps), f1 = Math.round((A.to || dur) * fps);
let ff = null;
if (times) {
  fs.mkdirSync(path.join(work, 'stills'), { recursive: true });
  sink = (b, u, done) => {
    const p = spawn('ffmpeg', ['-v', 'error', '-y', '-f', 'rawvideo', '-pix_fmt', 'rgba', '-s', `${W}x${H}`, '-i', '-', '-vf', 'vflip', '-frames:v', '1', path.join(work, 'stills', u.slice(1) + '.png')], { stdio: ['pipe', 'inherit', 'inherit'] });
    p.on('close', done); p.stdin.end(b);
  };
} else {
  ff = spawn('ffmpeg', ['-v', 'error', '-y', '-f', 'rawvideo', '-pix_fmt', 'rgba', '-s', `${W}x${H}`, '-r', String(fps), '-i', '-', '-vf', 'vflip,scale=out_color_matrix=bt709:out_range=tv,format=yuv420p',
    '-c:v', 'libx264', '-preset', 'medium', '-crf', '19', '-colorspace', 'bt709', '-color_primaries', 'bt709', '-color_trc', 'bt709', A.out], { stdio: ['pipe', 'inherit', 'inherit'] });
  sink = (b, u, done) => { if (ff.stdin.write(b)) done(); else ff.stdin.once('drain', done); };
}
const t0 = Date.now(), list = times || Array.from({ length: f1 - f0 }, (_, i) => (f0 + i) / fps);
for (let i = 0; i < list.length && !failed; i++) {
  await page.evaluate(([t, n]) => window.__frame(t, n), [list[i], times ? 't' + list[i].toFixed(2).padStart(5, '0') : 'f']);
  if (!times && i % 120 === 119) console.log(`${i + 1}/${list.length} ${((Date.now() - t0) / (i + 1)).toFixed(0)} ms a frame`);
}
if (!failed) await page.evaluate(() => window.__flush());
if (ff) { ff.stdin.end(); await new Promise((ok) => ff.on('close', ok)); }
console.log(failed ? 'FAILED' : `done ${list.length} in ${((Date.now() - t0) / 1000).toFixed(1)} s`);
await browser.close();
server.close();
process.exit(failed ? 1 : 0);
