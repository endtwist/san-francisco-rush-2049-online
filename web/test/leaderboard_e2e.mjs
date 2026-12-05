// web/test/leaderboard_e2e.mjs -- the leaderboards end to end, on this machine: two headless Chromium pages of the web build
// (?RUSH_LEADERBOARD=<lobby>), each its own browser context (its own storage, so its own player secret):
//   1. page A races TRACK 1 (--track) forward (the drone pilot's steering, gas held) and submits; the lobby replays the run and posts it;
//      the board shows A's entry (frame: board.png);
//   2. page B cannot take A's name (name_taken), then races A's ghost: the entry's input log replayed by a hidden second instance
//      in lockstep with B's own run, A's car drawn into B's view (frames at --shots ticks). B's run is submitted and verified too,
//      the ghost not in its log;
//   3. the ghost instance's car path must equal A's own run's, field by field (the pose of the car's model and its physics
//      position after every tick), and the cost of the ghost instance per display frame is reported.
//
//   web/serve.py --port 8149 &
//   (cd online && RUSH_MATCH_MODULE=../web/build/rush2049_match.mjs RUSH_RESOURCES=../Rush2049-Mac/Resources \
//      ONLINE_ALLOWED_ORIGINS=http://localhost:8149 ONLINE_DEV_INVITE=<code> PORT=8887 npm run dev) &
//   node web/test/leaderboard_e2e.mjs --url http://localhost:8149/ --lobby http://localhost:8887 --invite <code> --out /tmp/lb-e2e
//        [--gl metal] [--track T --car C]
//
// Every page opens the lobby's /i/<code> link first (web/test/invite_link.mjs), as a tester's browser does; the boards' writes need
// no invite since 2026-12-05 (online/lib/server/router.ts).
//
// Needs Playwright (PLAYWRIGHT_DIR, default /tmp/online-tools/pw) and its Chromium (PLAYWRIGHT_BROWSERS_PATH). --fast N runs page A
// N ticks a frame (default 8); page B races on the 60 Hz clock (its frame costs are the real ones). --baseline 1: page B then runs the
// same run without the ghost (its frame work for comparison; its result must equal the run with the ghost). Writes <out>/report.json and the
// frames. Exit 0 only when both runs were accepted, the name stayed A's and the ghost's path equals A's run on every tick.
import { createRequire } from 'node:module';
import fs from 'node:fs';
import path from 'node:path';
import { inviteCodeFor, openInvite } from './invite_link.mjs';

const args = Object.fromEntries(process.argv.slice(2).reduce((acc, a, i, all) => (a.startsWith('--') ? [...acc, [a.slice(2), all[i + 1]]] : acc), []));
const webUrl = args.url || 'http://localhost:8149/';
const lobbyUrl = args.lobby || 'http://localhost:8887';
const out = args.out || '/tmp/online-leaderboards/e2e';
const fast = Number(args.fast || 8);
const timeoutS = Number(args.timeout || 900);
const shots = String(args.shots || '250,600,2400').split(',').map(Number);
process.env.PLAYWRIGHT_BROWSERS_PATH ||= '/tmp/online-tools/pw/browsers';
const require = createRequire(path.join(process.env.PLAYWRIGHT_DIR || '/tmp/online-tools/pw', 'package.json'));
const { chromium } = require('playwright');
fs.mkdirSync(out, { recursive: true });

const t0 = Date.now();
const say = (s) => console.log(`[lb-e2e ${((Date.now() - t0) / 1000).toFixed(1)} s] ${s}`);
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const deadline = t0 + timeoutS * 1000;

const browser = await chromium.launch({
  headless: true,
  args: ['--autoplay-policy=no-user-gesture-required', ...(args.gl === 'metal' ? ['--use-angle=metal', '--ignore-gpu-blocklist', '--enable-gpu'] : ['--enable-unsafe-swiftshader', '--use-angle=swiftshader']),
         '--disable-background-timer-throttling', '--disable-renderer-backgrounding', '--disable-backgrounding-occluded-windows'],
});

const inviteCode = await inviteCodeFor(lobbyUrl, args);

async function openPage(label, name, extra = {}) {
  const ctx = await browser.newContext({ viewport: { width: 720, height: 900 }, acceptDownloads: false });
  const page = await ctx.newPage();
  await openInvite(page, lobbyUrl, inviteCode, 'link');
  const log = [];
  page.on('console', (m) => {
    log.push(m.text());
    if (/error|abort|RuntimeError|failed/i.test(m.text())) console.log(`${label}: ${m.text()}`);
  });
  page.on('pageerror', (e) => { log.push('PAGEERROR ' + e.message); console.log(`${label} error: ${e.message}`); });
  const q = new URLSearchParams({ RUSH_LEADERBOARD: lobbyUrl, RUSH_LB_NAME: name, RUSH_LB_AUTOPILOT: '1', RUSH_AUDIO_CAPTURE: '1', ...extra });
  await page.goto(`${webUrl}?${q}`);
  await page.waitForFunction(() => window.rushLeaderboard && window.rushLeaderboard.phase !== 'loading', null, { timeout: 120000 });
  const phase = await page.evaluate(() => window.rushLeaderboard.phase);
  if (phase === 'error') throw new Error(`${label}: ${await page.evaluate(() => window.rushLeaderboard.error)}`);
  return { page, log, label };
}

async function waitIdle(p, what) {
  for (;;) {
    const s = await p.page.evaluate(() => {
      const lb = window.rushLeaderboard;
      const r = lb.runs[lb.runs.length - 1];
      return { phase: lb.phase, error: lb.error, ticks: r ? r.ticks : 0 };
    });
    if (s.phase === 'idle') return;
    if (s.phase === 'error') throw new Error(`${p.label} ${what}: ${s.error}`);
    if (Date.now() > deadline) throw new Error(`${p.label} ${what}: timed out at tick ${s.ticks}`);
    await sleep(2000);
  }
}

const savePng = (name, bytes) => fs.writeFileSync(path.join(out, name), Buffer.from(bytes));
const report = { webUrl, lobbyUrl, gl: args.gl || 'swiftshader', ok: false };
let failed = [];
try {
  // --track T --car C: page A's run on that track (0-5) in that car (0-12); a fresh save has TRACK 5 / 6 and cars 6-12 locked, the
  // online version has them open ("Unlock all")
  const setup = { mode: 'race', track: Number(args.track ?? 0), direction: 'forward', car: Number(args.car ?? 2), paint: -1, seed: 0x2049 };
  // ---- 1. page A races and posts
  const a = await openPage('A', 'ALPHA', { RUSH_LB_TICKS_PER_FRAME: String(fast) });
  report.buildId = await a.page.evaluate(() => window.rushLeaderboard.buildId);
  say(`page A up (build ${report.buildId}); racing TRACK ${setup.track + 1} forward in car ${setup.car} at ${fast} ticks a frame`);
  await a.page.evaluate((s) => { void window.rushLeaderboard.startRun(s); }, setup);
  await sleep(1000);
  await waitIdle(a, 'run');
  const aRun = await a.page.evaluate(() => {
    const r = window.rushLeaderboard.runs[0];
    return { ticks: r.ticks, result: r.result, submit: r.submit };
  });
  report.runA = aRun;
  say(`page A: ${aRun.ticks} ticks, ${JSON.stringify(aRun.result)}; submit: ${JSON.stringify(aRun.submit).slice(0, 300)}`);
  if (!aRun.submit || !aRun.submit.accepted) failed.push('A: run not accepted');
  const board = await a.page.evaluate(() => window.rushLeaderboard.board);
  report.boardAfterA = board && { board: board.board.id, entries: board.entries.map((e) => [e.rank, e.name, e.value]), you: board.you && board.you.rank };
  if (!board || board.entries[0]?.name !== 'ALPHA') failed.push('A: the board does not show ALPHA');
  await a.page.screenshot({ path: path.join(out, 'board.png'), fullPage: true });
  const runId = aRun.submit && aRun.submit.runId;

  // ---- 2. page B: the name is A's; B races A's ghost on the 60 Hz clock
  const b = await openPage('B', 'BRAVO');
  const steal = await b.page.evaluate(() => window.rushLeaderboard.setName('ALPHA').then(() => 'taken over', (e) => e.code || String(e)));
  report.nameSteal = steal;
  if (steal !== 'name_taken') failed.push(`B could take A's name (${steal})`);
  await b.page.evaluate(() => window.rushLeaderboard.setName('BRAVO'));
  await b.page.evaluate((list) => { list.forEach((t, i) => window.rushLeaderboard.captureAt(t, `ghost_${t}.png`)); }, shots);
  say(`page B races ALPHA's ghost (run ${runId}) in real time; frames at ticks ${shots.join(', ')}`);
  await b.page.evaluate(([s, id]) => { void window.rushLeaderboard.startRun({ ...s, car: 5, paint: 1, seed: 77 }, id); }, [setup, runId]);
  await sleep(1000);
  await waitIdle(b, 'ghost run');
  const bRun = await b.page.evaluate(() => {
    const lb = window.rushLeaderboard;
    const r = lb.runs[0];
    return { ticks: r.ticks, result: r.result, submit: r.submit, ghostModelsDrawn: r.ghostModelsDrawn, costs: lb.costs(0), captures: r.captures };
  });
  report.runB = bRun;
  say(`page B: ${bRun.ticks} ticks, ${JSON.stringify(bRun.result)}, ghost models drawn ${bRun.ghostModelsDrawn}`);
  say(`page B frame work (player ticks + draw) ${JSON.stringify(bRun.costs.frameWork)}; ghost instance ${JSON.stringify(bRun.costs.ghost)}`);
  if (!bRun.submit || !bRun.submit.accepted) failed.push('B: run with a ghost not accepted');
  if (!(bRun.ghostModelsDrawn > 0)) failed.push('B: no ghost was drawn');
  const shotsB = await b.page.evaluate(() => window.rushShots.map((s) => ({ name: s.name, png: Array.from(s.png) })));
  for (const s of shotsB) savePng(s.name, s.png);
  report.frames = shotsB.map((s) => s.name);
  await b.page.screenshot({ path: path.join(out, 'board_b.png'), fullPage: true });

  // ---- the same run on page B without a ghost, on the 60 Hz clock (--baseline 1): the frame work a run costs without the ghost
  if (args.baseline === '1') {
    say('page B: the same run without a ghost (baseline)');
    await b.page.evaluate((s) => { void window.rushLeaderboard.startRun({ ...s, car: 5, paint: 1, seed: 77 }, null); }, setup);
    await sleep(1000);
    await waitIdle(b, 'baseline run');
    report.baselineB = await b.page.evaluate(() => {
      const lb = window.rushLeaderboard;
      const i = lb.runs.length - 1;
      return { ticks: lb.runs[i].ticks, result: lb.runs[i].result, costs: lb.costs(i), ghostModelsDrawn: lb.runs[i].ghostModelsDrawn };
    });
    say(`page B baseline frame work ${JSON.stringify(report.baselineB.costs.frameWork)}`);
    if (JSON.stringify(report.baselineB.result) !== JSON.stringify(bRun.result)) failed.push('B: the run without a ghost ended otherwise than with it');
  }

  // ---- 3. the ghost's path against A's own run, field by field
  const n = Math.min(aRun.ticks, bRun.ticks);
  let compared = 0, differ = 0, firstDiff = null;
  for (let from = 0; from < n; from += 2000) {
    const [pa, pg] = await Promise.all([
      a.page.evaluate(([f, t]) => window.rushLeaderboard.runs[0].poses.slice(f, t), [from, Math.min(n, from + 2000)]),
      b.page.evaluate(([f, t]) => window.rushLeaderboard.runs[0].ghostPoses.slice(f, t), [from, Math.min(n, from + 2000)]),
    ]);
    for (let i = 0; i < pa.length; i++) {
      compared++;
      const same = JSON.stringify(pa[i]) === JSON.stringify(pg[i]);
      if (!same) { differ++; if (!firstDiff) firstDiff = { tick: from + i, run: pa[i], ghost: pg[i] }; }
    }
  }
  report.ghostPath = { compared, differ, firstDiff, ghostTicksAfterA: bRun.ticks > aRun.ticks ? 'the ghost stays at its last pose after its run ends' : null };
  say(`ghost path: ${compared} ticks compared, ${differ} differ`);
  if (differ > 0 || compared < aRun.ticks - 1) failed.push(`ghost path: ${differ} of ${compared} ticks differ`);
  report.logs = { A: a.log.slice(-40), B: b.log.slice(-40) };
} catch (e) {
  failed.push(String(e && e.stack ? e.stack : e));
}
report.failed = failed;
report.ok = failed.length === 0;
fs.writeFileSync(path.join(out, 'report.json'), JSON.stringify(report, null, 2));
say(report.ok ? 'PASS' : `FAIL: ${failed.join('; ')}`);
await browser.close();
process.exit(report.ok ? 0 : 1);
