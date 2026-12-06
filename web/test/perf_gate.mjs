// The online race's performance gate: what the page and its worker cost, measured so that a busy GPU or a loaded machine does not move it.
//
//   node web/test/perf_gate.mjs run --url <build> --lobby <lobby> --out <dir> [--runs 3] [online_e2e args...]
//       2-page races on Metal over the NYC-Irvine link (15 ms + 0-10 ms jitter a hop, both ends: ~80 ms round trip, 0.5 % loss a hop),
//       each with RUSH_NET_TRACE=1, a Chromium trace of its first 32 s (from START RACE; its race window starts at the race) and the pages' heap usage for 20 s of racing;
//       the machine's load average before and after each run in <dir>/<run>.load. Then `check` on them.
//   node web/test/perf_gate.mjs check <run dir>... [--json]
//       the figures of each run (the worse page of the two) against the thresholds; exit 1 when any run fails.
//
// The figures (each a page's, the worse of the two pages):
//  - glBlockedMsPerFrame: main-thread time inside the page's animation frames waiting on the GPU process (CommandBufferHelper::Finish: a
//    synchronous GL call, glGet*, glReadPixels, glFinish), per animation frame. The time a wait takes grows with the GPU's load; whether
//    there is a wait does not, so the gate wants none.
//  - cpuWorkMs p50 / p95 / p99: the animation frames' thread CPU time (the trace's tdur of FireAnimationFrame): the main thread's own work,
//    not the time it waited for vsync, the GPU process or a core.
//  - allocMBps: bytes a second the page allocates or takes on for its garbage collector: the rises of its JS heap between samples 100 ms
//    apart (CDP Runtime.getHeapUsage; a floor: a collection between two samples hides what it freed) plus the ArrayBuffer bytes it takes
//    from its workers' messages and does not transfer back (buffersKeptMBps: external memory only a collection frees).
//  - fullGcPerMin: full (mark-compact) collections on the page's main thread a minute (MajorGC / V8.GC_MARK_COMPACTOR in the trace).
//  - longTasks: the page's main-thread tasks with over 50 ms of thread CPU time in the trace (RunTask tdur: a task's own work, not a
//    core it waited for). longTasksWall: the tasks over 50 ms of wall time in the whole race (PerformanceObserver 'longtask', RUSH_NET_TRACE),
//    reported, not gated: on a loaded machine a task that waits for a core runs long.
//  - stepP95Ms, resimP95Ms: the worker's steps' p95 (RUSH_NET_TRACE steps) and the re-simulation per step p95 (net stats bins). Worker
//    figures are reported, not gated: they are CPU time on a machine whose cores other jobs share.
//  - staleFrames: frames drawn at the race's start that show game time more than 10 ticks past the clock (the warm-up's frames of the
//    countdown's fly-in): must be 0.
import fs from 'node:fs';
import path from 'node:path';
import { spawnSync } from 'node:child_process';
import os from 'node:os';
import readline from 'node:readline';

// Set from the netstart build's three runs (2026-12-06, load average 22-42, the GPU ~99 % busy with another job) with margin; the racefix
// build's three runs fail five of them (gate/README in screenshots/netstart).
const THRESHOLDS = {
  glBlockedMsPerFrame: { max: 0.25, why: 'no synchronous GL wait in a frame (after 0.04-0.05; before 25-51 ms a frame)' },
  cpuWorkP95Ms: { max: 20, why: 'the main thread\'s own work a frame, p95 (after 14.3-15.4; before 60-77)' },
  cpuWorkP99Ms: { max: 35, why: 'the same, p99 (after 19-26 on this loaded machine; before 104-159)' },
  buffersKeptMBps: { max: 2, why: 'no frame buffers left to the GC (after 0-0.1; before 21-32 MB/s)' },
  allocMBps: { max: 12, why: 'all page allocation incl. the JS heap (after 7-8.6; before 25-39 MB/s)' },
  fullGcPerMin: { max: 15, why: 'full collections a minute (after 6-8.7; before 42-66)' },
  longTasks: { max: 1, why: 'main-thread tasks with over 50 ms of CPU a race, the tests\' own left out (after 0; before 0)' },
  staleFrames: { max: 0, why: 'no warm-up frame of a future tick at the start (after 0; before 3-16)' },
};

const argv = process.argv.slice(2);
const mode = argv[0];
const opt = (k, d) => { const i = argv.indexOf(`--${k}`); return i >= 0 ? argv[i + 1] : d; };
const q = (xs, p) => { const s = xs.filter(Number.isFinite).sort((a, b) => a - b); return s.length ? s[Math.min(s.length - 1, Math.ceil(p * s.length) - 1)] : NaN; };
const r2 = (x) => (Number.isFinite(x) ? Math.round(x * 100) / 100 : x);

/** The trace's events the figures read (one event a line, as the trace file is written; it runs to several hundred MB). */
const KEEP = /"name":"(FireAnimationFrame|CommandBufferHelper::Finish|RunTask|ThreadControllerImpl::RunTask|MajorGC|V8\.GC_MARK_COMPACTOR|thread_name|rush-race|GLES2::ReadPixels|Receive mojo message)"/;
async function chromeFigures(file) {
  const all = [];
  const rl = readline.createInterface({ input: fs.createReadStream(file), crlfDelay: Infinity });
  for await (const line of rl) {
    if (!KEEP.test(line)) continue;
    try { all.push(JSON.parse(line.replace(/,\s*$/, ''))); } catch { /* the array's brackets */ }
  }
  const names = new Map();
  for (const e of all) if (e.ph === 'M' && e.name === 'thread_name') names.set(`${e.pid}:${e.tid}`, e.args.name);
  const threads = new Map();
  for (const e of all) {
    if (e.ph !== 'X' && e.name !== 'rush-race') continue;
    const k = `${e.pid}:${e.tid}`;
    if (names.get(k) !== 'CrRendererMain') continue;
    if (!threads.has(k)) threads.set(k, []);
    threads.get(k).push(e);
  }
  const pages = [];
  for (const [k, all] of threads) {
    all.sort((a, b) => a.ts - b.ts);
    // the race: from online_e2e's 'rush-race' mark (every page racing, tick ~0) to the trace's end; the warm-up before it draws its frames
    // from worker messages, with the textures' uploads and the shaders' builds
    const mark = all.find((e) => e.name === 'rush-race');
    if (!mark) continue;
    const list = all.filter((e) => e.ts >= mark.ts && e.ph === 'X');
    const callbacks = list.filter((e) => e.name === 'FireAnimationFrame');
    if (callbacks.length < 100) continue;   // not a race page
    // one display frame: the animation frame callbacks run together (the page's frame, the tests' watchers)
    const frames = [];
    for (const c of callbacks) {
      const f = frames[frames.length - 1];
      if (f && c.ts - f.end < 2000) { f.list.push(c); f.end = Math.max(f.end, c.ts + c.dur); } else frames.push({ start: c.ts, end: c.ts + c.dur, list: [c] });
    }
    let blocked = 0, j = 0;
    const cpu = [];
    for (const fr of frames) {
      while (j < list.length && list[j].ts < fr.start) j++;
      let f = 0;
      for (let i = j; i < list.length && list[i].ts <= fr.end; i++) if (list[i].name === 'CommandBufferHelper::Finish') f += list[i].dur;
      blocked += f;
      cpu.push(fr.list.reduce((a, c) => a + (c.tdur ?? c.dur), 0) / 1000 - (fr.list.every((c) => c.tdur !== undefined) ? 0 : f / 1000));
    }
    const span = (list[list.length - 1].ts - list[0].ts) / 6e7;   // minutes
    const major = list.filter((e) => e.name === 'MajorGC').length || list.filter((e) => e.name === 'V8.GC_MARK_COMPACTOR').length;
    // tasks of over 50 ms of thread CPU time; the tests' own ones left out: a capture's glReadPixels, a DevTools command (screenshot, evaluate)
    const inTask = (t, name) => list.some((e) => e.name === name && e.ts >= t.ts && e.ts < t.ts + t.dur);
    const long = list.filter((e) => (e.name === 'RunTask' || e.name === 'ThreadControllerImpl::RunTask') && (e.tdur ?? e.dur) > 50000);
    const longTasks = long.filter((t) => !inTask(t, 'GLES2::ReadPixels') && !inTask(t, 'Receive mojo message')).length;
    pages.push({ thread: k, frames: frames.length, longTasks, longTasksTests: long.length - longTasks, glBlockedMsPerFrame: blocked / 1000 / frames.length,
                 cpuWorkP50Ms: q(cpu, 0.5), cpuWorkP95Ms: q(cpu, 0.95), cpuWorkP99Ms: q(cpu, 0.99), fullGcPerMin: major / span,
                 tdur: callbacks.some((r) => r.tdur !== undefined), raceSeconds: span * 60 });
  }
  return pages;
}

function allocFigures(file) {
  if (!fs.existsSync(file)) return [];
  const s = JSON.parse(fs.readFileSync(file, 'utf8'));
  const out = [];
  for (const page of [...new Set(s.map((x) => x[1]))]) {
    const xs = s.filter((x) => x[1] === page).sort((a, b) => a[0] - b[0]);
    let rise = 0;
    for (let i = 1; i < xs.length; i++) if (xs[i][2] > xs[i - 1][2]) rise += xs[i][2] - xs[i - 1][2];
    const secs = (xs[xs.length - 1][0] - xs[0][0]) / 1000;
    const kept = xs[0][3] !== null ? (xs[xs.length - 1][3] - xs[0][3]) / 1048576 / secs : NaN;
    out.push({ page, jsHeapAllocMBps: rise / 1048576 / secs, buffersKeptMBps: kept, allocMBps: rise / 1048576 / secs + (Number.isFinite(kept) ? kept : 0) });
  }
  return out;
}

function traceFigures(dir) {
  const out = [];
  for (const f of fs.readdirSync(dir).filter((x) => /^page\d+_trace\.json$/.test(x)).sort()) {
    const t = JSON.parse(fs.readFileSync(path.join(dir, f), 'utf8'));
    const C = Object.fromEntries(t.columns.map((c, i) => [c, i]));
    const startFrames = t.frames.filter((fr) => (fr[C.at] - t.tick0At) / 1000 < 10);
    out.push({ page: Number(/\d+/.exec(f)[0]), longTasksWall: (t.longTasks || []).length,
               staleFrames: startFrames.filter((fr) => fr[C.cur] - Math.max(fr[C.present], 0) > 10).length,
               stepP95Ms: q(t.steps.map((s) => s.stepMs), 0.95) });
  }
  return out;
}

async function figures(dir) {
  const rep = JSON.parse(fs.readFileSync(path.join(dir, 'report.json'), 'utf8'));
  const chrome = fs.existsSync(path.join(dir, 'chrome_trace.json')) ? await chromeFigures(path.join(dir, 'chrome_trace.json')) : [];
  const alloc = allocFigures(path.join(dir, 'heap_usage.json'));
  const tr = traceFigures(dir);
  const worst = (xs, k) => Math.max(...xs.map((x) => x[k]).filter(Number.isFinite));
  const load = fs.existsSync(`${dir}.load`) ? fs.readFileSync(`${dir}.load`, 'utf8').trim().split('\n').join('; ') : '';
  const out = fs.existsSync(`${dir}.out`) ? fs.readFileSync(`${dir}.out`, 'utf8') : '';
  const mm = /(\d+) mismatches/.exec(out);
  return {
    run: path.basename(dir), load, mismatches: mm ? Number(mm[1]) : null, chromePages: chrome.length, cpuFromThreadTime: chrome.every((c) => c.tdur),
    glBlockedMsPerFrame: worst(chrome, 'glBlockedMsPerFrame'), cpuWorkP50Ms: worst(chrome, 'cpuWorkP50Ms'), cpuWorkP95Ms: worst(chrome, 'cpuWorkP95Ms'),
    cpuWorkP99Ms: worst(chrome, 'cpuWorkP99Ms'), fullGcPerMin: worst(chrome, 'fullGcPerMin'), allocMBps: worst(alloc, 'allocMBps'),
    jsHeapAllocMBps: worst(alloc, 'jsHeapAllocMBps'), buffersKeptMBps: worst(alloc, 'buffersKeptMBps'),
    longTasks: worst(chrome, 'longTasks'), longTasksWall: worst(tr, 'longTasksWall'), staleFrames: worst(tr, 'staleFrames'), stepP95Ms: worst(tr, 'stepP95Ms'),
    resimP95Ms: Math.max(...(rep.netStats || []).map((n) => n.resimMs?.p95 ?? NaN).filter(Number.isFinite)),
  };
}

async function check(dirs) {
  const rows = [];
  for (const d of dirs) rows.push(await figures(d));
  let failed = false;
  for (const r of rows) {
    r.fails = [];
    for (const [k, t] of Object.entries(THRESHOLDS)) if (!(r[k] <= t.max)) r.fails.push(`${k} ${r2(r[k])} > ${t.max}`);
    if (r.mismatches !== 0) r.fails.push(`mismatches ${r.mismatches}`);
    if (r.chromePages < 2) r.fails.push(`the Chromium trace has ${r.chromePages} race pages, not 2`);
    r.pass = r.fails.length === 0;
    if (!r.pass) failed = true;
  }
  if (argv.includes('--json')) console.log(JSON.stringify(rows, null, 1));
  else {
    const cols = ['run', 'glBlockedMsPerFrame', 'cpuWorkP50Ms', 'cpuWorkP95Ms', 'cpuWorkP99Ms', 'allocMBps', 'jsHeapAllocMBps', 'buffersKeptMBps', 'fullGcPerMin', 'longTasks', 'longTasksWall', 'staleFrames',
                  'stepP95Ms', 'resimP95Ms', 'mismatches', 'load', 'pass'];
    console.log(`| ${cols.join(' | ')} |\n|${cols.map(() => '---').join('|')}|`);
    for (const r of rows) console.log(`| ${cols.map((c) => (c === 'pass' ? (r.pass ? 'PASS' : `FAIL: ${r.fails.join('; ')}`) : r2(r[c]))).join(' | ')} |`);
    console.log('\nThresholds: ' + Object.entries(THRESHOLDS).map(([k, t]) => `${k} <= ${t.max} (${t.why})`).join('; ') + '; 0 mismatches.');
  }
  return failed;
}

if (mode === 'run') {
  const url = opt('url'), lobby = opt('lobby'), outDir = opt('out'), runs = Number(opt('runs', 3)), name = opt('name', 'gate');
  const passthrough = [];
  for (let i = 1; i < argv.length; i++) {
    if (['--url', '--lobby', '--out', '--runs', '--name'].includes(argv[i])) { i++; continue; }
    passthrough.push(argv[i]);
  }
  fs.mkdirSync(outDir, { recursive: true });
  const dirs = [];
  for (let k = 1; k <= runs; k++) {
    const dir = path.join(outDir, `${name}_${k}`);
    const load = () => os.loadavg().map((x) => x.toFixed(2)).join(' ');
    let lines = [`load before: ${load()}`];
    const res = spawnSync('node', [new URL('./online_e2e.mjs', import.meta.url).pathname, '--pages', '2', '--url', url, '--lobby', lobby, '--out', dir, '--gl', 'metal',
      '--delay', '15', '--jitter', '10', '--loss', '0.005', '--race-seconds', '30', '--chrome-trace', '32',
      '--chrome-trace-cats', 'toplevel,devtools.timeline,gpu,v8.gc,blink.user_timing', '--heap-usage', '20',
      '--settings', 'RUSH_AUDIO_CAPTURE=0,RUSH_NET_TRACE=1,RUSH_SLOW_DEVICE_BENCH_MS=1000', ...passthrough], { encoding: 'utf8', maxBuffer: 1 << 28 });
    lines.push(`load after: ${load()}`);
    fs.writeFileSync(`${dir}.out`, (res.stdout || '') + (res.stderr || '') + `exit ${res.status}\n`);
    fs.writeFileSync(`${dir}.load`, lines.join('\n') + '\n');
    console.log(`${dir}: exit ${res.status}; ${lines.join('; ')}`);
    dirs.push(dir);
  }
  process.exit((await check(dirs)) ? 1 : 0);
} else if (mode === 'check') {
  process.exit((await check(argv.slice(1).filter((a) => !a.startsWith('--')))) ? 1 : 0);
} else {
  console.error('usage: perf_gate.mjs run --url U --lobby L --out DIR [--runs N] [--name N] | check <run dir>...');
  process.exit(2);
}
