// node ctrace_long.mjs chrome_trace.json [minMs]: per renderer main thread and worker, what the tasks over minMs spent their time in
// (the events nested in them, by name: self-time not separated, each name's longest nested duration summed per task)
import fs from 'node:fs';
const t = JSON.parse(fs.readFileSync(process.argv[2], 'utf8'));
const min = Number(process.argv[3] || 30) * 1000;
const ev = (t.traceEvents || t).filter((e) => e.ph === 'X' && e.dur);
const names = new Map();
for (const e of (t.traceEvents || t)) if (e.ph === 'M' && e.name === 'thread_name') names.set(`${e.pid}:${e.tid}`, e.args.name);
const threads = new Map();
for (const e of ev) { const k = `${e.pid}:${e.tid}`; if (!threads.has(k)) threads.set(k, []); threads.get(k).push(e); }
for (const [k, list] of threads) {
  const th = names.get(k) || '?';
  if (!/CrRendererMain|DedicatedWorker|CrGpuMain/.test(th)) continue;
  list.sort((a, b) => a.ts - b.ts);
  const tasks = list.filter((e) => (e.name === 'RunTask' || e.name === 'ThreadControllerImpl::RunTask') && e.dur > min);
  const agg = new Map();
  for (const task of tasks) {
    const end = task.ts + task.dur;
    const inner = new Map();
    for (const e of list) {
      if (e.ts < task.ts) continue;
      if (e.ts > end) break;
      if (e === task || e.name === 'RunTask' || e.name === 'ThreadControllerImpl::RunTask') continue;
      inner.set(e.name, Math.max(inner.get(e.name) || 0, e.dur));
    }
    for (const [n, d] of inner) agg.set(n, (agg.get(n) || 0) + d / 1000);
  }
  console.log(`${k} ${th}: ${tasks.length} tasks over ${min / 1000} ms, ${(tasks.reduce((a, e) => a + e.dur, 0) / 1000).toFixed(0)} ms`);
  for (const [n, ms] of [...agg].sort((a, b) => b[1] - a[1]).slice(0, 18)) console.log(`   ${ms.toFixed(0).padStart(6)} ms  ${n}`);
}
