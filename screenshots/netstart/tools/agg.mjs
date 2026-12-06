// node agg.mjs <runs dir> <pairs...>: the before (_b) and after (_a) runs of each pair, both pages: the median over runs and pages of each
// figure, for the race's first 10 s and the rest (net_trace.mjs --json)
import { execFileSync } from 'node:child_process';
const [dir, ...pairs] = process.argv.slice(2);
const json = (side) => JSON.parse(execFileSync('node', [new URL('../wt/web/test/net_trace.mjs', import.meta.url).pathname, '--json', ...pairs.map((p) => `${dir}/${p}_${side}`)]).toString());
const med = (xs) => { const s = xs.filter(Number.isFinite).sort((a, b) => a - b); return s.length ? s[Math.floor((s.length - 1) / 2)] : NaN; };
const r1 = (x) => (Number.isFinite(x) ? Math.round(x * 10) / 10 : '-');
const figs = [
  ['frame p50 ms', (w) => w.frame.p50], ['frame p95 ms', (w) => w.frame.p95], ['frame p99 ms', (w) => w.frame.p99], ['frame max ms', (w) => w.frame.max],
  ['frames over 20 ms', (w) => w.frame.over20], ['frames over 33 ms', (w) => w.frame.over33],
  ['frame work p95 / max ms', (w) => `${r1(w.work.p95)} / ${r1(w.work.max)}`], ['frame handoff p95 ms', (w) => w.put.p95],
  ['main-thread GC (heap drops > 1 MB)', (w) => w.gc], ['long tasks (> 50 ms)', (w) => w.longTasks],
  ['frames of a future tick (stale warm-up frames)', (w) => w.future], ['picture held max ms', (w) => w.heldMax],
  ['camera jumps > 2 ft (wall clock)', (w) => w.eye.over2], ['camera jumps > 1 ft (game time)', (w) => w.eyePath.over1],
  ['local car jumps > 1 ft (game time)', (w) => w.localPath.over1], ['remote car jumps > 1 ft (game time)', (w) => w.remotePath.over1],
  ['worker step p50 / p95 ms', (w) => `${r1(w.step.p50)} / ${r1(w.step.p95)}`], ['rollback depth p95 / max', (w) => `${w.depthP95} / ${w.depthMax}`],
  ['rollbacks deeper than 12', (w) => w.deep], ['time-sync lag max (ticks)', (w) => w.simLagMax],
];
const B = json('b'), A = json('a');
const cell = (rows, part, f) => {
  const v = rows.map((r) => f(r[part]));
  if (typeof v[0] === 'string') return v.join(', ');
  return `${r1(med(v))} (${r1(Math.min(...v))}-${r1(Math.max(...v))})`;
};
console.log(`Pairs ${pairs.join(', ')}: median (min-max) over ${B.length} before and ${A.length} after page runs\n`);
console.log('| figure | first 10 s before | first 10 s after | rest before | rest after |\n|---|---|---|---|---|');
for (const [name, f] of figs) console.log(`| ${name} | ${cell(B, 'start', f)} | ${cell(A, 'start', f)} | ${cell(B, 'later', f)} | ${cell(A, 'later', f)} |`);
