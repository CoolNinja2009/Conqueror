// Checks that each caption stays long enough to read: 0.8 s to find it, then 13 letters a second.  node check.mjs
import { DURATION, SHOTS } from './scenes.js';
let bad = 0;
for (const s of SHOTS) (s.cap || []).forEach(([u, x], i) => {
  const d = (s.cap[i + 1]?.[0] ?? s.d) - u, need = .8 + x.length / 13, ok = d >= need;
  bad += !ok; console.log(`${ok ? 'ok ' : 'BAD'} ${(s.a + u).toFixed(1).padStart(6)} s  ${d.toFixed(1)} s (needs ${need.toFixed(1)})  ${x}`);
});
console.log(`${DURATION.toFixed(2)} s, ${SHOTS.length} shots, ${bad} too short`);
process.exit(bad ? 1 : 0);
