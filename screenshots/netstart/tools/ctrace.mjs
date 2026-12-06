// node ctrace.mjs chrome_trace.json: per thread (renderer main / worker), the GC events' count and time, the longest tasks
import fs from 'node:fs';
const t = JSON.parse(fs.readFileSync(process.argv[2], 'utf8'));
const ev = t.traceEvents || t;
const names = new Map();
for (const e of ev) if (e.ph === 'M' && e.name === 'thread_name') names.set(`${e.pid}:${e.tid}`, e.args.name);
const by = new Map();
for (const e of ev) {
  if (e.ph !== 'X' || !e.dur) continue;
  const th = names.get(`${e.pid}:${e.tid}`) || '?';
  if (!/CrRendererMain|DedicatedWorker|Compositor|VizCompositor|CrGpuMain/.test(th)) continue;
  const k = `${e.pid}:${th}`;
  if (!by.has(k)) by.set(k, { gc: new Map(), tasks: [] });
  const b = by.get(k);
  if (/GC|Scavenge|MarkCompact|MinorMS/i.test(e.name) && e.cat && /gc/.test(e.cat)) {
    const g = b.gc.get(e.name) || { n: 0, ms: 0, max: 0 };
    g.n++; g.ms += e.dur / 1000; g.max = Math.max(g.max, e.dur / 1000); b.gc.set(e.name, g);
  }
  if (e.name === 'RunTask' || e.name === 'ThreadControllerImpl::RunTask') b.tasks.push(e.dur / 1000);
}
for (const [k, b] of by) {
  const tasks = b.tasks.sort((x, y) => y - x);
  console.log(`${k}: tasks ${tasks.length}, over 16 ms ${tasks.filter((x) => x > 16).length}, top ${tasks.slice(0, 6).map((x) => x.toFixed(1)).join(' ')}`);
  for (const [n, g] of [...b.gc].sort((x, y) => y[1].ms - x[1].ms).slice(0, 8)) console.log(`   ${n}: ${g.n} x, ${g.ms.toFixed(1)} ms, max ${g.max.toFixed(1)} ms`);
}
