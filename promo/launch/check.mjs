// Checks that each text stays long enough to read.  node check.mjs [flashy]
// The plain version: 0.8 s to find the text, then 13 letters a second. The flashy version has large text: 0.6 s and 15 letters a second.
const flashy = process.argv[2] === 'flashy', S = await import(flashy ? './flashy/scenes.js' : './scenes.js');
let list;
if (flashy) {
  const real = (u) => (u + S.HOLDS.reduce((s, [a, b, , n]) => s + n * Math.min(1, Math.max(0, (u - a) / (b - a))), 0)) * S.SLOW;
  list = S.READ.map(([a, b, x]) => [real(a), real(b) - real(a), x, .6 + x.length / 15]);
} else list = S.SHOTS.flatMap((s) => (s.cap || []).map(([u, x], i) => [s.a + u, (s.cap[i + 1]?.[0] ?? s.d) - u, x, .8 + x.length / 13]));
const bad = list.filter(([, d, , need]) => d < need).length;
for (const [a, d, x, need] of list) console.log(`${d >= need ? 'ok ' : 'BAD'} ${a.toFixed(1).padStart(6)} s  ${d.toFixed(1)} s (needs ${need.toFixed(1)})  ${x}`);
console.log(`${S.DURATION.toFixed(2)} s, ${list.length} texts, ${bad} too short`);
process.exit(bad ? 1 : 0);
