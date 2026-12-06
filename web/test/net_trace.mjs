// node web/test/net_trace.mjs <run dir>... [--json]: the race's start and frame pacing from each page's RUSH_NET_TRACE=1 trace
// (online_e2e writes <run>/page<i>_trace.json: worker-match.ts NetTrace). Per page, for the race's first 10 s after tick 0 ("start") and the
// rest ("later"):
//  - display frames: the interval's p50 / p95 / p99 / max (ms), frames over 20 ms and over 33 ms (a dropped frame at 60 Hz), the frame's own
//    work (p95 / max), the frame handoff (putPending) and the draw (p95 / max), main-thread GC (the JS heap shrinking over 1 MB in a frame)
//    and long tasks (over 50 ms);
//  - the camera (view 0's eye) and the cars on screen: per display frame, how far the eye's step strays from the constant-velocity step of
//    the two before (ft; net-stats.ts's jitter measure, on the wall clock the frames are shown at): p95, max, and the frames over 0.5 / 1 /
//    2 ft; the same for the local car and the first remote human's car;
//  - the worker: steps' time p50 / p95 / p99 / max, rollbacks and their depth (p95, max), deep ones (over 12 ticks), re-simulated ticks,
//    snapshot saves' time, holds (window), the time sync's lag at most.
// --seconds-table: also a per-second table of the first 15 s (page 1 first: the peer).
import fs from 'node:fs';
import path from 'node:path';

const argv = process.argv.slice(2);
const json = argv.includes('--json');
const perSecond = argv.includes('--seconds-table');
const dirs = argv.filter((a) => !a.startsWith('--'));
const START_S = 10;

const q = (xs, p) => {
  if (!xs.length) return NaN;
  const s = [...xs].sort((a, b) => a - b);
  return s[Math.min(s.length - 1, Math.max(0, Math.ceil(p * s.length) - 1))];
};
const r1 = (x) => (Number.isFinite(x) ? Math.round(x * 10) / 10 : '-');
const r2 = (x) => (Number.isFinite(x) ? Math.round(x * 100) / 100 : '-');

/** Per frame: how far a point's step strays from the constant-velocity step of the two before it, scaled to the frame's interval (ft). */
function jitterSeries(frames, xi, t) {
  const out = [];
  let trail = [];
  for (const f of frames) {
    const x = f[xi], y = f[xi + 1], z = f[xi + 2];
    if (!Number.isFinite(x)) { trail = []; out.push(NaN); continue; }
    trail.push({ x, y, z, t: f[t] });
    if (trail.length > 3) trail.shift();
    if (trail.length < 3) { out.push(NaN); continue; }
    const [a, b, p] = trail;
    const dt0 = b.t - a.t, dt1 = p.t - b.t;
    if (dt0 <= 0 || dt1 <= 0) { out.push(NaN); continue; }
    const k = dt1 / dt0;
    const step = Math.hypot(p.x - b.x, p.y - b.y, p.z - b.z);
    if (step > 50) { trail = [p]; out.push(NaN); continue; }   // placed (a respawn, the camera's cut), not moved
    out.push(Math.hypot(p.x - b.x - (b.x - a.x) * k, p.y - b.y - (b.y - a.y) * k, p.z - b.z - (b.z - a.z) * k));
  }
  return out;
}

function summarise(trace) {
  const C = Object.fromEntries(trace.columns.map((c, i) => [c, i]));
  const t0 = trace.tick0At;
  const frames = trace.frames.filter((f) => f[C.cur] >= 0);
  // the game time a frame shows (the blend of its two frames' ticks): the path measures (a frame held or late moves nothing off them;
  // a corrected state does)
  const shownTick = frames.map((f) => (f[C.prev] >= 0 && f[C.factor] !== 1 ? f[C.prev] + (f[C.cur] - f[C.prev]) * f[C.factor] : f[C.cur]));
  const withShown = frames.map((f, i) => [...f, shownTick[i]]);
  const ST = trace.columns.length;
  const eyePath = jitterSeries(withShown, C.eyeX, ST);
  const localPath = jitterSeries(withShown, C.localX, ST);
  const remotePath = jitterSeries(withShown, C.remoteX, ST);
  const eye = jitterSeries(frames, C.eyeX, C.at);
  const local = jitterSeries(frames, C.localX, C.at);
  const remote = jitterSeries(frames, C.remoteX, C.at);
  const sec = (at) => (at - t0) / 1000;
  const win = (lo, hi) => {
    const idx = frames.map((f, i) => i).filter((i) => sec(frames[i][C.at]) >= lo && sec(frames[i][C.at]) < hi);
    const fr = idx.map((i) => frames[i]);
    const iv = fr.map((f) => f[C.intervalMs]).filter((x) => x > 0);
    const col = (c) => fr.map((f) => f[C[c]]);
    let gc = 0, gcMB = 0;
    for (let k = 1; k < fr.length; k++) {
      const d = fr[k][C.jsHeapMB] - fr[k - 1][C.jsHeapMB];
      if (fr[k][C.jsHeapMB] > 0 && d < -1) { gc++; gcMB += -d; }
    }
    const js = (s) => idx.map((i) => s[i]).filter(Number.isFinite);
    const jit = (s) => { const v = js(s); return { p95: q(v, 0.95), max: v.length ? Math.max(...v) : NaN, over05: v.filter((x) => x > 0.5).length, over1: v.filter((x) => x > 1).length, over2: v.filter((x) => x > 2).length }; };
    const st = trace.steps.filter((s) => sec(s.at) >= lo && sec(s.at) < hi);
    const sm = st.map((s) => s.stepMs);
    const deps = st.filter((s) => s.depth > 0).map((s) => s.depth);
    // the camera placed far off its path between two frames (over 50 ft: a cut the jitter measures leave out), and the longest wait for a
    // newer game frame (a held picture)
    let eyeSnaps = 0, held = 0, heldFrom = null;
    // frames showing game time far ahead of the clock (the warm-up's frames of the countdown's fly-in, ~110 ticks on, at the race's start)
    const future = fr.filter((f) => f[C.cur] - Math.max(f[C.present], 0) > 10).length;
    for (let k = 1; k < fr.length; k++) {
      const a = fr[k - 1], b = fr[k];
      if (Number.isFinite(a[C.eyeX]) && Number.isFinite(b[C.eyeX]) && Math.hypot(b[C.eyeX] - a[C.eyeX], b[C.eyeY] - a[C.eyeY], b[C.eyeZ] - a[C.eyeZ]) > 50) eyeSnaps++;
      if (b[C.cur] !== a[C.cur]) { if (heldFrom !== null) held = Math.max(held, b[C.at] - heldFrom); heldFrom = b[C.at]; }
    }
    const lt = (trace.longTasks || []).filter(([a]) => sec(a) >= lo && sec(a) < hi);
    return {
      frames: fr.length,
      frame: { p50: q(iv, 0.5), p95: q(iv, 0.95), p99: q(iv, 0.99), max: iv.length ? Math.max(...iv) : NaN, over20: iv.filter((x) => x > 20).length, over33: iv.filter((x) => x > 33.4).length,
               over50: iv.filter((x) => x > 50).length },
      work: { p95: q(col('workMs'), 0.95), max: Math.max(...col('workMs')) },
      put: { p95: q(col('putMs'), 0.95), max: Math.max(...col('putMs')) },
      draw: { p95: q(col('drawMs'), 0.95), max: Math.max(...col('drawMs')) },
      eyeSnaps, future, heldMax: held, gc, gcMB, longTasks: lt.length, longTaskMax: lt.length ? Math.max(...lt.map((x) => x[1])) : 0,
      eye: jit(eye), local: jit(local), remote: jit(remote), eyePath: jit(eyePath), localPath: jit(localPath), remotePath: jit(remotePath),
      steps: st.length,
      step: { p50: q(sm, 0.5), p95: q(sm, 0.95), p99: q(sm, 0.99), max: sm.length ? Math.max(...sm) : NaN, over16: sm.filter((x) => x > 16.7).length },
      post: { p95: q(st.map((s) => s.postMs), 0.95), max: Math.max(0, ...st.map((s) => s.postMs)) },
      rollbacks: deps.length, depthP95: q(deps, 0.95), depthMax: deps.length ? Math.max(...deps) : 0, deep: deps.filter((d) => d > 12).length,
      resimTicks: st.reduce((a, s) => a + s.resimTicks, 0), saveMs: { p95: q(st.map((s) => s.saveMs), 0.95), max: Math.max(0, ...st.map((s) => s.saveMs)) },
      restoreMax: Math.max(0, ...st.map((s) => s.restoreMs)),
      windowMax: Math.max(0, ...st.map((s) => s.window)), simLagMax: Math.max(0, ...st.map((s) => s.simLag)),
      behindMax: Math.max(0, ...st.map((s) => s.tickNow - s.simulated)),
      heapMB: Math.max(0, ...st.map((s) => s.heapMB)),
    };
  };
  const end = frames.length ? sec(frames[frames.length - 1][C.at]) : 0;
  const out = { start: win(0, START_S), later: win(START_S, end + 1), end: Math.round(end) };
  if (perSecond) {
    out.seconds = [];
    for (let s = -2; s < 15; s++) {
      const w = win(s, s + 1);
      out.seconds.push({ s, frameMax: r1(w.frame.max), over20: w.frame.over20, eyeMax: r2(w.eye.max), eyeOver1: w.eye.over1, eyePathMax: r2(w.eyePath.max), eyePathOver1: w.eyePath.over1,
                         localPathMax: r2(w.localPath.max), remotePathMax: r2(w.remotePath.max),
                         depthMax: w.depthMax, rollbacks: w.rollbacks, window: w.windowMax, stepMax: r1(w.step.max), simLag: r2(w.simLagMax), behind: r1(w.behindMax), gc: w.gc });
    }
  }
  return out;
}

const rows = [];
for (const dir of dirs) {
  const files = fs.readdirSync(dir).filter((f) => /^page\d+_trace\.json$/.test(f)).sort();
  for (const f of files) {
    const trace = JSON.parse(fs.readFileSync(path.join(dir, f), 'utf8'));
    if (trace.tick0At === null || !trace.frames.length) continue;
    rows.push({ run: path.basename(dir), page: Number(/\d+/.exec(f)[0]), ...summarise(trace) });
  }
}
if (json) {
  console.log(JSON.stringify(rows, null, 1));
  process.exit(0);
}
const head = ['run', 'page', 'part', 'frame p50/p95/p99/max ms', '>20 / >33 ms', 'work p95/max', 'put p95/max', 'GC / long tasks',
  'frames of a future tick', 'camera snaps >50 ft', 'picture held max ms', 'eye jit p95/max ft', 'eye >0.5/>1/>2', 'eye path p95/max', 'eye path >0.5/>1/>2', 'local path >1/>2', 'remote path >1/>2', 'step p50/p95/p99/max', 'rollbacks (p95/max, >12)', 'saves p95/max ms', 'window max', 'simLag max'];
console.log(`| ${head.join(' | ')} |`);
console.log(`|${head.map(() => '---').join('|')}|`);
for (const row of rows) {
  for (const part of ['start', 'later']) {
    const w = row[part];
    console.log(`| ${[row.run, row.page, part,
      `${r1(w.frame.p50)}/${r1(w.frame.p95)}/${r1(w.frame.p99)}/${r1(w.frame.max)}`, `${w.frame.over20} / ${w.frame.over33}`,
      `${r1(w.work.p95)}/${r1(w.work.max)}`, `${r1(w.put.p95)}/${r1(w.put.max)}`, `${w.gc} / ${w.longTasks}`,
      w.future, w.eyeSnaps, r1(w.heldMax), `${r2(w.eye.p95)}/${r2(w.eye.max)}`, `${w.eye.over05}/${w.eye.over1}/${w.eye.over2}`, `${r2(w.eyePath.p95)}/${r2(w.eyePath.max)}`,
      `${w.eyePath.over05}/${w.eyePath.over1}/${w.eyePath.over2}`, `${w.localPath.over1}/${w.localPath.over2}`, `${w.remotePath.over1}/${w.remotePath.over2}`,
      `${r1(w.step.p50)}/${r1(w.step.p95)}/${r1(w.step.p99)}/${r1(w.step.max)}`, `${w.rollbacks} (${w.depthP95}/${w.depthMax}, ${w.deep})`,
      `${r1(w.saveMs.p95)}/${r1(w.saveMs.max)}`, w.windowMax, r2(w.simLagMax)].join(' | ')} |`);
  }
  if (row.seconds) {
    console.log(`\n${row.run} page ${row.page}, per second:`);
    for (const s of row.seconds) console.log(JSON.stringify(s));
    console.log('');
  }
}
