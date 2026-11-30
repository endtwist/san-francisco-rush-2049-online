// web/test/records_e2e.mjs -- the online leaderboards in the game's own records screens, end to end on this machine: two headless
// Chromium pages of the web build, each its own browser context (its own storage, so its own player secret):
//   1. page A, the leaderboard page (?RUSH_LEADERBOARD), races TRACK 1 forward (the drone pilot's steering) and posts it as ALPHA;
//   2. page B, the online page (?RUSH_ONLINE_LOBBY, no Controller Pak), driven with keys from power-on through the game's own menus:
//      MAIN MENU -> RECORDS -> the record pages -> R: the online board of TRACK 1 (LOADING, then ALPHA's entry) -> down to the entry
//      -> A: the RACE GHOST prompt -> A: a board run in a fresh match instance with ALPHA's ghost (the drone pilot steering B's car,
//      held 200 ticks at the start so that the ghost is ahead in view)
//      -> at its end the run is posted by itself; the match instance plays on through the game's post-race screens, whose top-5
//      table shows the posting and the online board -> back at RECORDS, which shows the posting and the board with BRAVO on it.
// Frames (the game's own, web_capture_next): records_board, records_entry, records_prompt, ghost_race, ghost_race_2, postrace_posted,
// records_after, records_after_3s; and <out>/report.json.
//
//   web/serve.py --port 8149 &
//   (cd online && RUSH_MATCH_MODULE=../web/build/rush2049_match.mjs RUSH_RESOURCES=../Rush2049-Mac/Resources \
//      ONLINE_ALLOWED_ORIGINS=http://localhost:8149 PORT=8887 npm run dev) &
//   node web/test/records_e2e.mjs --url http://localhost:8149/ --lobby http://localhost:8887 --out /tmp/records-e2e [--gl metal] [--fast 4]
//
// Needs Playwright (PLAYWRIGHT_DIR, default /tmp/online-tools/pw) and its Chromium. --fast N: page A's run N ticks a frame (default 8),
// page B's board run --fast-b (default 2; 0 the 60 Hz clock). Exit 0 only when the board showed in RECORDS, the board run raced the ghost,
// was posted and accepted by itself, the post-race table showed the posting, and RECORDS showed BRAVO's entry afterwards.
import { createRequire } from 'node:module';
import fs from 'node:fs';
import path from 'node:path';

const args = Object.fromEntries(process.argv.slice(2).reduce((acc, a, i, all) => (a.startsWith('--') ? [...acc, [a.slice(2), all[i + 1]]] : acc), []));
const webUrl = args.url || 'http://localhost:8149/';
const lobbyUrl = args.lobby || 'http://localhost:8887';
const out = args.out || '/tmp/records-e2e';
const fastA = Number(args.fast || 8);
const fastB = Number(args['fast-b'] ?? 2);
const timeoutS = Number(args.timeout || 900);
process.env.PLAYWRIGHT_BROWSERS_PATH ||= '/tmp/online-tools/pw/browsers';
const require = createRequire(path.join(process.env.PLAYWRIGHT_DIR || '/tmp/online-tools/pw', 'package.json'));
const { chromium } = require('playwright');
fs.mkdirSync(out, { recursive: true });

const t0 = Date.now();
const say = (s) => console.log(`[records-e2e ${((Date.now() - t0) / 1000).toFixed(1)} s] ${s}`);
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const deadline = t0 + timeoutS * 1000;

const browser = await chromium.launch({
  headless: true,
  args: ['--autoplay-policy=no-user-gesture-required', ...(args.gl === 'metal' ? ['--use-angle=metal', '--ignore-gpu-blocklist', '--enable-gpu'] : ['--enable-unsafe-swiftshader', '--use-angle=swiftshader']),
         '--disable-background-timer-throttling', '--disable-renderer-backgrounding', '--disable-backgrounding-occluded-windows'],
});

async function newPage(label, query) {
  const ctx = await browser.newContext({ viewport: { width: 720, height: 900 }, acceptDownloads: false });
  const page = await ctx.newPage();
  const log = [];
  page.on('console', (m) => {
    log.push(m.text());
    if (/error|abort|RuntimeError|failed|\[records\]/i.test(m.text())) console.log(`${label}: ${m.text()}`);
  });
  page.on('pageerror', (e) => { log.push('PAGEERROR ' + e.message); console.log(`${label} error: ${e.message}`); });
  await page.goto(`${webUrl}?${new URLSearchParams(query)}`);
  return { page, log, label };
}

const report = { webUrl, lobbyUrl, gl: args.gl || 'swiftshader', ok: false, frames: [] };
const failed = [];

// ---- page B's state and its keys (the game polls keys once a field: a press is held until the game has run fields with it)
const stateB = (b) => b.page.evaluate(() => {
  const o = window.rushOnline;
  if (!o) return null;
  const r = o.records();
  const run = o.boardRuns[o.boardRuns.length - 1] || null;
  return {
    phase: o.phase, error: o.error, where: o.where, gameState: o.gameState, field: o.field, recordsWhere: o.recordsWhere,
    records: { status: r.status, count: r.count, key: r.key, entries: r.entries.map((e) => [e.rank, e.name, e.value, e.ghost]),
               you: r.has_you ? [r.you.rank, r.you.value] : null, post: r.post, boardRun: r.board_run, player: r.player_name },
    run: run && { ticks: run.ticks, resultsMode: run.resultsMode, result: run.result, submit: run.submit, error: run.error,
                  postRaceModes: run.postRaceModes, postRaceTicks: run.postRaceTicks, ghostModelsDrawn: run.ghostModelsDrawn },
  };
});

async function fieldsPass(b, n, ms = 15000) {
  const from = (await stateB(b)).field;
  const end = Date.now() + ms;
  while (Date.now() < end && (await stateB(b)).field < from + n) await sleep(30);
}
async function press(b, key) {
  await b.page.keyboard.down(key);
  await fieldsPass(b, 3);
  await sleep(60);
  await b.page.keyboard.up(key);
  await fieldsPass(b, 3);
}
async function waitFor(b, what, cond, ms = 120000) {
  const end = Math.min(deadline, Date.now() + ms);
  let s = null;
  let seen = '';
  while (Date.now() < end) {
    s = await stateB(b);
    if (s && s.phase === 'error') throw new Error(`${what}: ${s.error}`);
    // the course of a board run, as it changes: the page's phase, the post-race screen's mode, the posting
    const now = s && s.run ? `phase ${s.phase}, results mode ${s.run.resultsMode}, post ${s.records.post.state}, board_run ${s.records.boardRun}, ticks ${s.run.ticks}` : '';
    if (s && s.run && now.replace(/, ticks \d+/, '') !== seen.replace(/, ticks \d+/, '')) { say(`  ${now}`); seen = now; }
    if (s && cond(s)) return s;
    await sleep(100);
  }
  throw new Error(`timed out waiting for ${what} (${JSON.stringify(s)?.slice(0, 1500)})`);
}
/** Press until the condition holds (a busy page can miss a press). */
async function act(b, key, what, cond, tries = 4, ms = 8000) {
  for (let k = 0; k < tries; k++) {
    await press(b, key);
    try { return await waitFor(b, what, cond, ms); } catch (e) { if (k === tries - 1) throw e; }
  }
}
async function capture(b, name) {
  await b.page.evaluate((n) => window.rushOnline.captureNext(n), name);
  const end = Date.now() + 15000;
  while (Date.now() < end) {
    const png = await b.page.evaluate((n) => {
      const c = (window.rushShots || []).find((x) => x.name === n + '.png');
      return c ? Array.from(c.png) : null;
    }, name);
    if (png) {
      fs.writeFileSync(path.join(out, `${name}.png`), Buffer.from(png));
      report.frames.push(`${name}.png`);
      say(`frame ${name}.png`);
      return;
    }
    await sleep(100);
  }
  failed.push(`no frame ${name}`);
}

const STATE_MAIN_MENU = 0x10;
const STATE_RECORDS = 0x2000;
const MAIN_MENU_WHERE = 512; // online_screens_where on the MAIN MENU: 512 + the selected row
const RECORDS_ROW = 1;
const POSTED = 2;

try {
  // ---- 1. page A posts ALPHA's run on TRACK 1 forward
  const a = await newPage('A', { RUSH_LEADERBOARD: lobbyUrl, RUSH_LB_NAME: 'ALPHA', RUSH_LB_AUTOPILOT: '1', RUSH_LB_TICKS_PER_FRAME: String(fastA) });
  await a.page.waitForFunction(() => window.rushLeaderboard && window.rushLeaderboard.phase === 'idle', null, { timeout: 120000 });
  say(`page A races TRACK 1 forward at ${fastA} ticks a frame`);
  await a.page.evaluate(() => { void window.rushLeaderboard.startRun({ mode: 'race', track: 0, direction: 'forward', car: 2, paint: -1, seed: 0x2049 }); });
  await sleep(1000);
  await a.page.waitForFunction(() => window.rushLeaderboard.phase === 'idle' || window.rushLeaderboard.phase === 'error', null, { timeout: timeoutS * 1000 });
  report.runA = await a.page.evaluate(() => { const r = window.rushLeaderboard.runs[0]; return { ticks: r.ticks, result: r.result, accepted: !!(r.submit && r.submit.accepted), runId: r.submit && r.submit.runId }; });
  say(`page A: ${JSON.stringify(report.runA)}`);
  if (!report.runA.accepted) throw new Error('page A: the run was not accepted');
  await a.page.context().close();

  // ---- 2. page B: power-on -> MAIN MENU -> RECORDS -> the record pages
  const b = await newPage('B', { RUSH_ONLINE_LOBBY: lobbyUrl, RUSH_ONLINE_NAME: 'BRAVO', RUSH_PAK: 'none', RUSH_ICE: 'none', RUSH_ONLINE_AUTOPILOT: '1',
                                 RUSH_ONLINE_AUTOPILOT_DELAY: '200', RUSH_LB_TICKS_PER_FRAME: String(fastB), RUSH_AUDIO_CAPTURE: '1' });
  await b.page.waitForFunction(() => window.rushOnline && window.rushOnline.phase === 'screens', null, { timeout: 120000 });
  for (let n = 0; n < 60; n++) {
    const s = await stateB(b);
    if (s.where >= MAIN_MENU_WHERE) break;
    await press(b, 'Enter'); // the title, the attract demo: START
    await sleep(1200);
  }
  await waitFor(b, 'the MAIN MENU', (s) => s.where >= MAIN_MENU_WHERE);
  for (let n = 0; n < 10 && (await stateB(b)).where - MAIN_MENU_WHERE !== RECORDS_ROW; n++) {
    const row = (await stateB(b)).where - MAIN_MENU_WHERE;
    await press(b, row < RECORDS_ROW ? 'ArrowDown' : 'ArrowUp');
    await sleep(200);
  }
  await act(b, 'KeyX', 'RECORDS', (s) => (s.gameState & STATE_RECORDS) !== 0);
  await sleep(1500);
  say('RECORDS; A: the record pages; R: the online board');
  // A on the records list opens the record pages; R then switches to the online board (recordsWhere 0: its header rows)
  await press(b, 'KeyX');
  await sleep(1500);
  await act(b, 'KeyE', 'the online board', (s) => s.recordsWhere === 0, 4, 4000);
  const loading = await stateB(b);
  report.loadingSeen = loading.records.status === 1;
  const ready = await waitFor(b, 'the board of TRACK 1', (s) => s.records.status === 2 && s.records.count > 0, 30000);
  report.boardBefore = ready.records;
  say(`the online board: ${JSON.stringify(ready.records.entries)}; you ${JSON.stringify(ready.records.you)}`);
  if (ready.records.entries[0]?.[1] !== 'ALPHA') failed.push('RECORDS: ALPHA is not first on the board');
  if (ready.records.entries[0]?.[3] !== 1) failed.push("RECORDS: ALPHA's ghost is not offered");
  await sleep(800);
  await capture(b, 'records_board');

  // ---- 3. the entry, RACE GHOST
  await act(b, 'ArrowDown', 'the first entry', (s) => s.recordsWhere === 1);
  await sleep(400);
  await capture(b, 'records_entry');
  await act(b, 'KeyX', 'the RACE GHOST prompt', (s) => s.recordsWhere === 17);
  await sleep(400);
  await capture(b, 'records_prompt');
  // the A that starts the run: the screens' instance stops being stepped at once, so the key is not held until it has run fields
  for (let k = 0; k < 4 && (await stateB(b)).phase !== 'board-run'; k++) {
    await b.page.keyboard.down('KeyX');
    await sleep(150);
    await b.page.keyboard.up('KeyX');
    await sleep(3000);
  }
  say('RACE GHOST: the board run is on');
  await waitFor(b, 'the run under way', (s) => s.run && s.run.ticks > 400, timeoutS * 1000);
  await capture(b, 'ghost_race');
  await waitFor(b, 'the run further on', (s) => s.run && s.run.ticks > 700, timeoutS * 1000);
  await capture(b, 'ghost_race_2');

  // ---- 4. the run's end: posted by itself; the post-race table shows it
  const posted = await waitFor(b, 'the posting in the post-race table', (s) => s.run && s.run.resultsMode === 5 && s.records.post.state === POSTED, timeoutS * 1000);
  report.post = posted.records.post;
  say(`posted: ${JSON.stringify(posted.records.post)}`);
  await sleep(600);
  await capture(b, 'postrace_posted');

  // ---- 5. back at RECORDS
  const back = await waitFor(b, 'RECORDS again', (s) => s.phase === 'screens' && s.recordsWhere >= 0 && s.records.status === 2, 180000);
  const after = await waitFor(b, 'BRAVO on the board', (s) => s.records.entries.some((e) => e[1] === 'BRAVO'), 30000).catch(() => back);
  await sleep(800);
  await capture(b, 'records_after');
  await b.page.screenshot({ path: path.join(out, 'records_after_page.png') });
  // the screens' canvas has its size again (a run's instances must not leave it resized)
  report.screensCanvas = await b.page.evaluate(() => [document.getElementById('canvas').width, document.getElementById('canvas').height]);
  if (report.screensCanvas[0] < 320) failed.push(`the screens' canvas is ${report.screensCanvas.join('x')} after the run`);
  await sleep(3000);
  await capture(b, 'records_after_3s');
  report.boardAfter = after.records;
  report.runB = after.run;
  say(`the board run: ${JSON.stringify(after.run)}`);
  if (!after.run?.submit?.accepted) failed.push('the board run was not accepted');
  if (!(after.run?.ghostModelsDrawn > 0)) failed.push('no ghost was drawn');
  if (!after.run?.postRaceModes?.includes(5)) failed.push('the post-race top-5 table was not shown');
  if (!after.records.entries.some((e) => e[1] === 'BRAVO')) failed.push("RECORDS: BRAVO's entry is not on the board after the run");
  if (after.records.post.state !== POSTED) failed.push('RECORDS: the posting is not shown after the run');
  report.logB = b.log.filter((l) => l.includes('[records]')).slice(-20);
} catch (e) {
  failed.push(String(e && e.stack ? e.stack : e));
}
report.failed = failed;
report.ok = failed.length === 0;
fs.writeFileSync(path.join(out, 'report.json'), JSON.stringify(report, null, 2));
say(report.ok ? 'PASS' : `FAIL: ${failed.join('; ')}`);
await browser.close();
process.exit(report.ok ? 0 : 1);
