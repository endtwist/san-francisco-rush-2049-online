// web/test/trials_e2e.mjs -- TIME TRIAL end to end on this machine, against a local lobby (memory store, run verifier on): two headless
// Chromium pages of the online page, one after the other, each its own browser context (its own player secret), driven with keys from
// power-on through the game's own menus:
//   1. page A (ALPHA): MAIN MENU -> TIME TRIAL (row 8) -> the empty board of TRACK 1 forward (no ghost to race) -> CAR: the game's car
//      select -> START TRIAL: a plain run, posted at its end -> back at TIME TRIAL with the posting;
//   2. page B (BRAVO): MAIN MENU -> TIME TRIAL: the ghost is the board's #1 (ALPHA) -> START TRIAL: the run with ALPHA's ghost (held at
//      the start so that the ghost is ahead, in view) -> the post-race table with the posting and the run against the ghost -> back at
//      TIME TRIAL: the posting, the ghost line, the board with both -> RECORDS -> the online board -> an entry -> RACE GHOST: still a run
//      with that entry's ghost.
// Frames (the game's own, web_capture_next) in <out>; <out>/report.json.
//
//   ~/Source/rush-2049-online-lanes/trials/servers.sh   (web :8464, lobby :8794)
//   node web/test/trials_e2e.mjs --url http://localhost:8464/ --lobby http://localhost:8794 --out <dir> [--gl metal] [--fast 2] [--skip-records] [--stunt: only a stunt arena's two runs] [--offline: only a run with the boards unreachable]
//        [--invite-gate: the lobby requires invites (ONLINE_DEV_INVITE, invites on) and the pages hold none: the runs must post all the same]
//        [--remap: player 1's controls remapped (web/test/remap_keys.mjs): the menus are driven with the remapped keys; with --drive-key,
//         that key (default map name, e.g. ArrowUp: Gas) is held through each run's grid hold (RUSH_ONLINE_AUTOPILOT_DELAY: the
//         player's own pad until the drone pilot takes over), so the posted run's first ticks are the player's]
//
// Owner decisions 2026-12-05, checked on every run: a TIME TRIAL on a race track is the player's car alone (the cars in its race counted
// at tick 120: one car, no drones; the run's setup has drones false), and its posting needs no invite (--invite-gate).
//
// Needs Playwright (PLAYWRIGHT_DIR, PLAYWRIGHT_BROWSERS_PATH). Exit 0 only when every step above was seen.
import { createRequire } from 'node:module';
import fs from 'node:fs';
import path from 'node:path';
import { useRemap } from './remap_keys.mjs';

const args = Object.fromEntries(process.argv.slice(2).reduce((acc, a, i, all) => (a.startsWith('--') ? [...acc, [a.slice(2), all[i + 1] && !all[i + 1].startsWith('--') ? all[i + 1] : '1']] : acc), []));
const webUrl = args.url || 'http://localhost:8464/';
const lobbyUrl = args.lobby || 'http://localhost:8794';
const out = args.out || 'trials-e2e';
const fast = Number(args.fast ?? 2);
const timeoutS = Number(args.timeout || 2400);
const require = createRequire(path.join(process.env.PLAYWRIGHT_DIR || '/tmp/online-tools/pw', 'package.json'));
const { chromium } = require('playwright');
fs.mkdirSync(out, { recursive: true });

const t0 = Date.now();
const say = (s) => console.log(`[trials-e2e ${((Date.now() - t0) / 1000).toFixed(1)} s] ${s}`);
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const deadline = t0 + timeoutS * 1000;

const browser = await chromium.launch({
  headless: true,
  args: ['--autoplay-policy=no-user-gesture-required',
         ...(args.gl === 'metal' ? ['--use-angle=metal', '--ignore-gpu-blocklist', '--enable-gpu'] : ['--enable-unsafe-swiftshader', '--use-angle=swiftshader']),
         '--disable-background-timer-throttling', '--disable-renderer-backgrounding', '--disable-backgrounding-occluded-windows'],
});

const report = { webUrl, lobbyUrl, ok: false, frames: [], steps: {} };
// --drive-key K (default map name; with --remap pressed as the remapped key): held through page A's run's first DRIVE_TICKS ticks
const driveKey = args['drive-key'] && args['drive-key'] !== '1' ? args['drive-key'] : null;
const DRIVE_TICKS = 240;
let driving = false;
const failed = [];

async function newPage(label, name, delay) {
  const ctx = await browser.newContext({ viewport: { width: 1280, height: 960 } });
  const page = await ctx.newPage();
  // --remap: player 1's keys remapped (remap_keys.mjs); every key below is pressed as the remapped one
  if (args.remap) await useRemap(page, () => driving);
  const log = [];
  page.on('console', (m) => {
    log.push(m.text());
    if (/error|abort|RuntimeError|failed|\[records\]|TIME TRIAL/i.test(m.text())) console.log(`${label}: ${m.text()}`);
  });
  page.on('crash', () => { log.push('CRASH'); console.log(`${label}: the page crashed`); });
  page.on('close', () => console.log(`${label}: the page closed`));
  page.on('pageerror', (e) => { log.push('PAGEERROR ' + e.message); console.log(`${label} error: ${e.message}`); });
  const q = { RUSH_ONLINE_LOBBY: lobbyUrl, RUSH_ONLINE_NAME: name, RUSH_PAK: 'none', RUSH_ICE: 'none', RUSH_ONLINE_AUTOPILOT: '1',
              RUSH_ONLINE_AUTOPILOT_DELAY: String(delay), RUSH_LB_TICKS_PER_FRAME: String(fast) };
  await page.goto(`${webUrl}?${new URLSearchParams(q)}`);
  await page.waitForFunction(() => window.rushOnline && window.rushOnline.phase === 'screens', null, { timeout: 180000 });
  return { page, log, label };
}

const state = (b) => b.page.evaluate(() => {
  const o = window.rushOnline;
  if (!o) return null;
  const r = o.records();
  const run = o.boardRuns[o.boardRuns.length - 1] || null;
  return {
    phase: o.phase, error: o.error, where: o.where, gameState: o.gameState, field: o.field, recordsWhere: o.recordsWhere, runs: o.boardRuns.length,
    records: { status: r.status, count: r.count, key: r.key, entries: r.entries.map((e) => [e.rank, e.name, e.value, e.ghost]),
               you: r.has_you ? [r.you.rank, r.you.value] : null, post: r.post, boardRun: r.board_run, trials: r.trials, message: r.message },
    run: run && { kind: run.request.kind, runId: run.request.runId, ghost: run.ghost, setup: run.setup, ticks: run.ticks, resultsMode: run.resultsMode,
                  result: run.result, submit: run.submit && { accepted: run.submit.accepted, boards: run.submit.boards, error: run.submit.error },
                  error: run.error, postRaceModes: run.postRaceModes, ghostModelsDrawn: run.ghostModelsDrawn, carsInRace: run.carsInRace },
  };
});
async function fieldsPass(b, n, ms = 15000) {
  const from = (await state(b)).field;
  const end = Date.now() + ms;
  while (Date.now() < end && (await state(b)).field < from + n) await sleep(30);
}
async function press(b, key) {
  await b.page.keyboard.down(key);
  await fieldsPass(b, 3);
  await sleep(60);
  await b.page.keyboard.up(key);
  await fieldsPass(b, 3);
}
async function tap(b, key) {
  await b.page.keyboard.down(key);
  await fieldsPass(b, 1);
  await b.page.keyboard.up(key);
  await fieldsPass(b, 3);
}
async function waitFor(b, what, cond, ms = 120000) {
  const end = Math.min(deadline, Date.now() + ms);
  let s = null;
  let seen = '';
  while (Date.now() < end) {
    s = await state(b);
    if (s && s.phase === 'error') throw new Error(`${what}: ${s.error}`);
    const now = s && s.run ? `phase ${s.phase}, results mode ${s.run.resultsMode}, post ${s.records.post.state}` : '';
    if (now && now !== seen) { say(`  ${b.label}: ${now}, ticks ${s.run.ticks}`); seen = now; }
    if (s && cond(s)) return s;
    await sleep(150);
  }
  throw new Error(`timed out waiting for ${what} (${JSON.stringify(s)?.slice(0, 1500)})`);
}
async function act(b, key, what, cond, tries = 4, ms = 8000) {
  for (let k = 0; k < tries; k++) {
    await press(b, key);
    try { return await waitFor(b, what, cond, ms); } catch (e) { if (k === tries - 1) throw e; }
  }
}
async function capture(b, name) {
  await b.page.evaluate((n) => window.rushOnline.captureNext(n), name);
  const end = Date.now() + 20000;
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

const MAIN_MENU_WHERE = 512; // online_screens_where on the MAIN MENU: 512 + the selected row
const TRIAL_ROW = 8, RECORDS_ROW = 1;
const SC_TRIAL = 5; // online_screens_where: screen * 16 + row
const TR = { TRACK: 0, DIR: 1, CAR: 2, GHOST: 3, START: 4 };
const STATE_RECORDS = 0x2000, STATE_CAR_SELECT = 0x100;
const POSTED = 2;
const trialRow = (s) => (s.where >= 0 && s.where < 256 && Math.floor(s.where / 16) === SC_TRIAL ? s.where % 16 : -1);

async function toMainMenu(b) {
  for (let n = 0; n < 60; n++) {
    if ((await state(b)).where >= MAIN_MENU_WHERE) break;
    await press(b, 'Enter');
    await sleep(1200);
  }
  await waitFor(b, 'the MAIN MENU', (s) => s.where >= MAIN_MENU_WHERE);
}
async function menuRow(b, row) {
  for (let n = 0; n < 12 && (await state(b)).where - MAIN_MENU_WHERE !== row; n++) {
    await press(b, (await state(b)).where - MAIN_MENU_WHERE < row ? 'ArrowDown' : 'ArrowUp');
    await sleep(200);
  }
  if ((await state(b)).where - MAIN_MENU_WHERE !== row) throw new Error(`the MAIN MENU's row ${row} cannot be reached`);
}
async function trialSel(b, row) {
  for (let n = 0; n < 16 && trialRow(await state(b)) !== row; n++) {
    const s = await state(b);
    // a loaded machine runs several fields per page frame and repeats a held key: a short tap, one field held (a longer press
    // when a tap was not seen)
    say(`  ${b.label}: TIME TRIAL row ${trialRow(s)}, want ${row}`);
    // always down: the five rows wrap, so a press that moves two rows on a busy machine still gets there
    await (n % 3 === 2 ? press : tap)(b, 'ArrowDown');
    await sleep(300);
    await sleep(150);
  }
  if (trialRow(await state(b)) !== row) throw new Error(`TIME TRIAL row ${row} cannot be reached`);
}
/** A press that starts a run: the screens' instance stops being stepped at once, so the key is not held until fields pass. */
async function startRun(b, runsBefore) {
  for (let k = 0; k < 4 && (await state(b)).runs === runsBefore; k++) {
    await b.page.keyboard.down('KeyX');
    await sleep(150);
    await b.page.keyboard.up('KeyX');
    await sleep(3000);
  }
  if ((await state(b)).runs === runsBefore) throw new Error('the run did not start');
}
async function runToEnd(b, prefix, shots) {
  // the car is held on the grid for its page's delay (B: 90 ticks): the ghost is just ahead, in view, soon after
  await waitFor(b, 'the run under way', (s) => s.run && s.run.ticks > (shots ? 200 : 450), timeoutS * 1000);
  if (shots) await capture(b, `${prefix}_race`);
  if (shots) {
    await waitFor(b, 'the run further on', (s) => s.run && s.run.ticks > 330, timeoutS * 1000);
    await capture(b, `${prefix}_race_2`);
  }
  // a race: the post-race top-5 table with the posting; a stunt arena (no top-5 table): the posting, before the run hands the screen back
  const posted = await waitFor(b, 'the post-race table with the posting', (s) => s.run && s.records.post.state >= POSTED &&
    (s.run.resultsMode === 5 || (s.run.setup?.mode === 'stunt' && s.phase === 'board-run')), timeoutS * 1000);
  await sleep(700);
  await capture(b, `${prefix}_postrace`);
  return posted;
}

/** A TIME TRIAL run's race: the player's car alone (a race track: no drones, setup.drones false; a stunt arena is one car anyway). */
function checkAlone(what, run) {
  const c = run && run.carsInRace;
  if (!c) { failed.push(`${what}: the cars in the race were not counted`); return; }
  if (c.cars !== 1 || c.drones !== 0) failed.push(`${what}: ${c.cars} car(s) in the race, ${c.drones} of them drones (want the player's car alone)`);
  if (run.setup?.mode === 'race' && run.setup.drones !== false) failed.push(`${what}: the race's setup does not leave the drones out (${JSON.stringify(run.setup)})`);
  say(`  ${what}: ${c.cars} car(s) in the race, ${c.drones} drone(s)`);
}
/** --invite-gate: the lobby requires invites and this browser holds none (GET /api/invite, the page's own check). */
async function checkNoInvite(b) {
  const j = await b.page.evaluate((lobby) => fetch(lobby + '/api/invite', { credentials: 'include' }).then((r) => r.json()), lobbyUrl);
  report.steps[`invite_${b.label}`] = j;
  if (!(j.required === true && j.invited === false)) failed.push(`${b.label}: --invite-gate, but the lobby says ${JSON.stringify(j)} (want required, not invited)`);
  else say(`  ${b.label}: the lobby requires invites and this browser holds none`);
}

async function stuntOnly() {
  // ---- --stunt: a stunt arena's board: a plain run on the empty board, then a run with that run's ghost (YOUR BEST)
  const a = await newPage('S', 'STUNTER', 90);
  if (args['invite-gate']) await checkNoInvite(a);
  await toMainMenu(a);
  await menuRow(a, TRIAL_ROW);
  await act(a, 'KeyX', 'TIME TRIAL', (s) => trialRow(s) >= 0);
  await waitFor(a, 'the board of TRACK 1', (s) => s.records.status === 2, 30000);
  await tap(a, 'ArrowLeft'); // TRACK 1 -> the last stunt arena (or the one before it, when the key repeats)
  await waitFor(a, 'a stunt board', (s) => s.records.status === 2 && s.records.key.metric === 2, 30000);
  await sleep(800);
  await capture(a, 's1_trial_stunt_empty');
  await trialSel(a, TR.START);
  await startRun(a, (await state(a)).runs);
  const first = await runToEnd(a, 's2', false);
  report.steps.stuntPlain = first.run;
  await waitFor(a, 'TIME TRIAL again', (s) => s.phase === 'screens' && trialRow(s) >= 0 && s.records.status === 2 && s.records.count > 0, 180000);
  await sleep(1500);
  await capture(a, 's3_trial_stunt_after_plain');
  await trialSel(a, TR.START);
  await startRun(a, (await state(a)).runs);
  const second = await runToEnd(a, 's4', true);
  report.steps.stuntGhost = second.run;
  report.steps.stuntPost = second.records.post;
  if (!second.run.ghost) failed.push('stunt: the second run raced no ghost');
  const back = await waitFor(a, 'TIME TRIAL again', (s) => s.phase === 'screens' && trialRow(s) >= 0 && s.records.status === 2, 180000);
  await sleep(1500);
  await capture(a, 's5_trial_stunt_after_ghost');
  if (!(back.run.ghostModelsDrawn > 0)) failed.push('stunt: no ghost was drawn');
  if (!back.run.submit?.accepted) failed.push('stunt: the run was not accepted');
  checkAlone('stunt: the run with the ghost', back.run);
}

async function boardsOffline() {
  // ---- --offline: the boards cannot be reached (every leaderboards call fails in the page): TIME TRIAL says so and still races a
  // plain run, which is not posted
  const o = await newPage('O', 'OFFLINE', 0);
  await o.page.route((u) => u.pathname.startsWith('/api/leaderboards'), (route) => route.abort('connectionrefused'));
  await toMainMenu(o);
  await menuRow(o, TRIAL_ROW);
  await act(o, 'KeyX', 'TIME TRIAL', (s) => trialRow(s) >= 0);
  const err = await waitFor(o, 'the board error', (s) => s.records.status === 3, 30000);
  report.steps.offlineBoard = err.records;
  await sleep(800);
  await capture(o, 'o1_trial_boards_unreachable');
  await trialSel(o, TR.START);
  await startRun(o, (await state(o)).runs);
  const FAILED = 3;
  await waitFor(o, 'the run under way', (s) => s.run && s.run.ticks > 450, timeoutS * 1000);
  const end = await waitFor(o, 'the run not posted', (s) => s.run && s.records.post.state === FAILED && s.run.resultsMode === 5, timeoutS * 1000);
  report.steps.offlineRun = end.run;
  await sleep(700);
  await capture(o, 'o2_postrace_not_posted');
  await waitFor(o, 'TIME TRIAL again', (s) => s.phase === 'screens' && trialRow(s) >= 0, 180000);
  await sleep(1500);
  await capture(o, 'o3_trial_after_not_posted');
  if (end.run.ghost !== null) failed.push('offline: a ghost was raced');
}

try {
  if (args.stunt) { await stuntOnly(); throw null; }
  if (args.offline) { await boardsOffline(); throw null; }
  // ---- 1. page A: the empty board, a plain run
  const a = await newPage('A', 'ALPHA', driveKey ? DRIVE_TICKS : 0);
  if (args['invite-gate']) await checkNoInvite(a);
  await toMainMenu(a);
  const menu = await state(a);
  report.steps.trialsPublished = menu.records.trials;
  // RECORDS on the empty board first: its hint points at TIME TRIAL
  await menuRow(a, RECORDS_ROW);
  await act(a, 'KeyX', 'RECORDS', (s) => (s.gameState & STATE_RECORDS) !== 0);
  await sleep(1500);
  await press(a, 'KeyX');
  await sleep(1500);
  await act(a, 'KeyE', 'the online board', (s) => s.recordsWhere === 0, 4, 4000);
  await waitFor(a, 'the empty board of TRACK 1', (s) => s.records.status === 2 && s.records.count === 0, 30000);
  await sleep(800);
  await capture(a, 'a0_records_empty_board');
  for (let k = 0; k < 6 && (await state(a)).where < MAIN_MENU_WHERE; k++) { await press(a, 'Escape'); await sleep(1500); }
  await waitFor(a, 'the MAIN MENU again', (s) => s.where >= MAIN_MENU_WHERE, 20000);
  await menuRow(a, TRIAL_ROW);
  await sleep(600);
  await capture(a, 'a1_main_menu_time_trial');
  await act(a, 'KeyX', 'TIME TRIAL', (s) => trialRow(s) >= 0);
  const empty = await waitFor(a, 'the empty board of TRACK 1', (s) => s.records.status === 2 && s.records.count === 0, 30000);
  report.steps.emptyBoard = empty.records;
  await sleep(800);
  await capture(a, 'a2_trial_empty_board');
  // the pickers: DIRECTION over its three values and back, GHOST (NONE only), CAR through the game's car select
  await trialSel(a, TR.DIR);
  await tap(a, 'ArrowRight');
  await sleep(500);
  await capture(a, 'a3_trial_direction_mirror');
  await tap(a, 'ArrowLeft');
  await trialSel(a, TR.CAR);
  await act(a, 'KeyX', "the game's car select", (s) => (s.gameState & STATE_CAR_SELECT) !== 0);
  await sleep(2500);
  await capture(a, 'a4_car_select');
  for (let k = 0; k < 8 && trialRow(await state(a)) < 0; k++) { await press(a, 'KeyX'); await sleep(1500); }
  await waitFor(a, 'TIME TRIAL after the car select', (s) => trialRow(s) >= 0, 20000);
  await sleep(800);
  await capture(a, 'a5_trial_car_picked');
  await trialSel(a, TR.START);
  if (driveKey) {
    // held from before the run starts (startRun waits seconds after its press): the drive key presses nothing in the menus
    driving = true;
    await a.page.keyboard.down(driveKey);
  }
  await startRun(a, (await state(a)).runs);
  say('page A: a plain run (no ghost)');
  if (driveKey) {
    // the player's own pad for the run's first ticks: the drive key held, and what the race's pad read from it
    await waitFor(a, 'the drive key held through the grid hold', (s) => s.run && s.run.ticks > DRIVE_TICKS - 20, 120000);
    const pads = await a.page.evaluate(() => window.rushControls.racePads());
    await a.page.keyboard.up(driveKey);
    driving = false;
    const counts = {};
    for (const p of pads) counts[p] = (counts[p] || 0) + 1;
    report.steps.drive = { key: driveKey, pads: counts };
    say(`page A: ${driveKey} held for the run's first ${DRIVE_TICKS} ticks; the pads read: ${JSON.stringify(counts)}`);
    // Gas: A with the stick up (packInput(0x8000, 0, 80) = 2147483728)
    if (driveKey === 'ArrowUp' && !counts[2147483728]) failed.push(`drive key ${driveKey}: the race never read gas from it`);
  }
  const aPosted = await runToEnd(a, 'a6', false);
  report.steps.runA = aPosted.run;
  if (aPosted.run.ghost !== null) failed.push('page A: a ghost was raced on the empty board');
  const aBack = await waitFor(a, 'TIME TRIAL again with the posting', (s) => s.phase === 'screens' && trialRow(s) >= 0 && s.records.status === 2 && s.records.count > 0, 180000);
  await sleep(1500);
  await capture(a, 'a7_trial_after_plain_run');
  report.steps.boardAfterA = aBack.records;
  if (!aBack.run.submit?.accepted) failed.push("page A: the plain run was not accepted");
  checkAlone('page A: the plain run', aBack.run);
  await a.page.context().close();

  // ---- 2. page B: ALPHA's ghost
  const b = await newPage('B', 'BRAVO', 90);
  if (args['invite-gate']) await checkNoInvite(b);
  await toMainMenu(b);
  await menuRow(b, TRIAL_ROW);
  await act(b, 'KeyX', 'TIME TRIAL', (s) => trialRow(s) >= 0);
  const withGhost = await waitFor(b, "the board with ALPHA's entry", (s) => s.records.status === 2 && s.records.count > 0, 30000);
  report.steps.boardB = withGhost.records;
  await trialSel(b, TR.GHOST);
  await sleep(800);
  await capture(b, 'b1_trial_ghost_alpha');
  // the ghost row steps: NONE, and back to #1
  await tap(b, 'ArrowRight');
  await sleep(500);
  await capture(b, 'b2_trial_ghost_none');
  await tap(b, 'ArrowRight');
  await trialSel(b, TR.START);
  await sleep(500);
  await startRun(b, (await state(b)).runs);
  say("page B: the run with ALPHA's ghost");
  const bPosted = await runToEnd(b, 'b3', true);
  report.steps.runB = bPosted.run;
  report.steps.postB = bPosted.records.post;
  if (bPosted.run.kind !== 'trial' || !bPosted.run.ghost || bPosted.run.ghost.name !== 'ALPHA') failed.push("page B: the trial did not race ALPHA's ghost");
  if (bPosted.records.post.has_ghost !== 1) failed.push('page B: the posting has no ghost line');
  const bBack = await waitFor(b, 'TIME TRIAL again', (s) => s.phase === 'screens' && trialRow(s) >= 0 && s.records.status === 2 && s.records.entries.some((e) => e[1] === 'BRAVO'), 180000);
  await sleep(1500);
  await capture(b, 'b4_trial_after_ghost_run');
  report.steps.boardAfterB = bBack.records;
  if (!(bBack.run.ghostModelsDrawn > 0)) failed.push('page B: no ghost was drawn');
  if (!bBack.run.submit?.accepted) failed.push('page B: the run was not accepted');
  checkAlone("page B: the run with ALPHA's ghost", bBack.run);

  // ---- 3. RECORDS -> RACE GHOST still works
  if (!args['skip-records']) {
    await act(b, 'Escape', 'the MAIN MENU', (s) => s.where >= MAIN_MENU_WHERE);
    await sleep(1500);
    await menuRow(b, RECORDS_ROW);
    await act(b, 'KeyX', 'RECORDS', (s) => (s.gameState & STATE_RECORDS) !== 0);
    await sleep(1500);
    await press(b, 'KeyX');
    await sleep(1500);
    await act(b, 'KeyE', 'the online board', (s) => s.recordsWhere === 0, 4, 4000);
    await waitFor(b, 'the board of TRACK 1', (s) => s.records.status === 2 && s.records.count > 1, 30000);
    await sleep(800);
    await capture(b, 'c1_records_board_hint');
    await act(b, 'ArrowDown', 'the first entry', (s) => s.recordsWhere === 1);
    await sleep(400);
    await capture(b, 'c2_records_entry_hint');
    await act(b, 'KeyX', 'the RACE GHOST prompt', (s) => s.recordsWhere === 17);
    await sleep(400);
    await capture(b, 'c3_records_prompt');
    await startRun(b, (await state(b)).runs);
    say('RECORDS -> RACE GHOST');
    const c = await runToEnd(b, 'c4', false);
    report.steps.runRecords = c.run;
    if (c.run.kind !== 'ghost' || !c.run.ghost) failed.push('RECORDS -> RACE GHOST: no ghost run');
    const cBack = await waitFor(b, 'RECORDS again', (s) => s.phase === 'screens' && s.recordsWhere >= 0 && s.records.status === 2, 180000);
    await sleep(1500);
    await capture(b, 'c5_records_after');
    if (!cBack.run.submit?.accepted) failed.push('RECORDS -> RACE GHOST: the run was not accepted');
    report.steps.recordsCarsInRace = cBack.run.carsInRace;   // RACE GHOST keeps the entry's own setup (here a trial's: alone)
  }
  report.logB = b.log.filter((l) => /\[records\]|TIME TRIAL/.test(l)).slice(-30);
} catch (e) {
  if (e !== null) failed.push(String(e && e.stack ? e.stack : e));
}
report.failed = failed;
report.ok = failed.length === 0;
fs.writeFileSync(path.join(out, 'report.json'), JSON.stringify(report, null, 2));
say(report.ok ? 'PASS' : `FAIL: ${failed.join('; ')}`);
await browser.close();
process.exit(report.ok ? 0 : 1);
