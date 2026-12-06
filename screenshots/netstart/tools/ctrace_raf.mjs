// node ctrace_raf.mjs chrome_trace.json: per renderer main thread, the animation frames (FireAnimationFrame): count, time, and the time
// spent in them waiting on the GPU process (CommandBufferHelper::Finish: a synchronous GL call) and in which GL calls
import fs from 'node:fs';
const t = JSON.parse(fs.readFileSync(process.argv[2], 'utf8'));
const all = t.traceEvents || t;
const names = new Map();
for (const e of all) if (e.ph === 'M' && e.name === 'thread_name') names.set(`${e.pid}:${e.tid}`, e.args.name);
const threads = new Map();
for (const e of all) if (e.ph === 'X' && e.dur) { const k = `${e.pid}:${e.tid}`; if (!threads.has(k)) threads.set(k, []); threads.get(k).push(e); }
for (const [k, list] of threads) {
  if (names.get(k) !== 'CrRendererMain') continue;
  list.sort((a, b) => a.ts - b.ts);
  const rafs = list.filter((e) => e.name === 'FireAnimationFrame');
  if (!rafs.length) continue;
  let total = 0, finish = 0, n = 0, over16 = 0, finishOver16 = 0;
  const byCall = new Map();
  let j = 0;
  for (const r of rafs) {
    const end = r.ts + r.dur;
    total += r.dur; n++;
    let f = 0;
    while (j < list.length && list[j].ts < r.ts) j++;
    for (let i = j; i < list.length && list[i].ts <= end; i++) {
      const e = list[i];
      if (e.name === 'CommandBufferHelper::Finish') f += e.dur;
      if (/^GLES2Implementation::|^GLES2::/.test(e.name)) {
        const c = byCall.get(e.name) || { n: 0, ms: 0 };
        c.n++; c.ms += e.dur / 1000; byCall.set(e.name, c);
      }
    }
    finish += f;
    if (r.dur > 16000) { over16++; if (f > r.dur / 2) finishOver16++; }
  }
  console.log(`${k}: ${n} animation frames, ${(total / 1000).toFixed(0)} ms (mean ${(total / n / 1000).toFixed(1)} ms), waiting on the GPU process ${(finish / 1000).toFixed(0)} ms (${(100 * finish / total).toFixed(0)} %); ${over16} over 16 ms, ${finishOver16} of them mostly waiting`);
  for (const [c, v] of [...byCall].sort((a, b) => b[1].ms - a[1].ms).slice(0, 8)) console.log(`   ${c}: ${v.n} calls (${(v.n / n).toFixed(1)} a frame), ${v.ms.toFixed(0)} ms`);
}
