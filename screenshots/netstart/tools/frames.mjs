// node frames.mjs trace.json fromS toS: the display frames and worker steps between those seconds after tick 0, in time order
import fs from 'node:fs';
const t = JSON.parse(fs.readFileSync(process.argv[2], 'utf8'));
const lo = Number(process.argv[3]), hi = Number(process.argv[4]);
const C = Object.fromEntries(t.columns.map((c, i) => [c, i]));
const rows = [];
let pe = null;
for (const f of t.frames) {
  const s = (f[C.at] - t.tick0At) / 1000;
  const shown = f[C.prev] >= 0 && f[C.factor] !== 1 ? f[C.prev] + (f[C.cur] - f[C.prev]) * f[C.factor] : f[C.cur];
  const e = [f[C.eyeX], f[C.eyeY], f[C.eyeZ]];
  const de = pe ? Math.hypot(e[0] - pe[0], e[1] - pe[1], e[2] - pe[2]) : 0;
  pe = e;
  if (s < lo || s > hi) continue;
  rows.push([s, `F iv ${f[C.intervalMs]} work ${f[C.workMs]} put ${f[C.putMs]}/${f[C.putFrames]} draw ${f[C.drawMs]} cur ${f[C.cur]} prev ${f[C.prev]} fac ${f[C.factor]} shown ${shown.toFixed(2)} present ${f[C.present]} behind ${(f[C.present] - shown).toFixed(2)} eye step ${de.toFixed(2)} cam ${f[C.camera]} heap ${f[C.jsHeapMB]}`]);
}
for (const st of t.steps) {
  const s = (st.at - t.tick0At) / 1000;
  if (s < lo || s > hi) continue;
  rows.push([s, `   S ${st.stepMs}ms post ${st.postMs} sim ${st.simulated} canon ${st.canonical} now ${st.tickNow} ticks ${st.ticks} resim ${st.resimTicks} depth ${st.depth} saves ${st.saves}/${st.saveMs} restore ${st.restoreMs} win ${st.window} lag ${st.simLag} late ${st.maxLate} rtt ${st.rttMs} off ${st.clockOffsetMs}`]);
}
rows.sort((a, b) => a[0] - b[0]);
for (const [s, l] of rows) console.log(s.toFixed(3), l);
