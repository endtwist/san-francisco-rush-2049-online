// node jumps.mjs trace.json [ft]: display frames whose eye (or local car) leaves its game-time path by more than ft, with the steps
// just before them (rollbacks) and the frame's own times
import fs from 'node:fs';
const t = JSON.parse(fs.readFileSync(process.argv[2], 'utf8'));
const lim = Number(process.argv[3] || 1);
const C = Object.fromEntries(t.columns.map((c, i) => [c, i]));
const fr = t.frames.filter((f) => f[C.cur] >= 0);
const shown = (f) => (f[C.prev] >= 0 && f[C.factor] !== 1 ? f[C.prev] + (f[C.cur] - f[C.prev]) * f[C.factor] : f[C.cur]);
const dev = (i, x) => {
  if (i < 2) return 0;
  const [a, b, p] = [fr[i - 2], fr[i - 1], fr[i]];
  const ta = shown(a), tb = shown(b), tp = shown(p);
  if (tb <= ta || tp <= tb) return 0;
  const k = (tp - tb) / (tb - ta);
  return Math.hypot(...[0, 1, 2].map((c) => p[x + c] - b[x + c] - (b[x + c] - a[x + c]) * k));
};
for (let i = 2; i < fr.length; i++) {
  const e = dev(i, C.eyeX), l = dev(i, C.localX), r = dev(i, C.remoteX);
  if (e < lim && l < lim) continue;
  const at = fr[i][C.at];
  const steps = t.steps.filter((s) => s.at <= at && s.at > at - 120).map((s) => `${s.depth ? 'RB' + s.depth : ''}${s.ticks}t/${s.stepMs}ms`).join(' ');
  console.log(`${((at - t.tick0At) / 1000).toFixed(2)} s tick ${shown(fr[i]).toFixed(1)} eye ${e.toFixed(2)} local ${l.toFixed(2)} remote ${r.toFixed(2)} | frames ${fr[i - 1][C.cur]}/${fr[i - 1][C.prev]}->${fr[i][C.cur]}/${fr[i][C.prev]} iv ${fr[i][C.intervalMs]} | steps: ${steps}`);
}
