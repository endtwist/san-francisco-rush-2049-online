// web/test/human_e2e.mjs -- the deployed page's first minutes as a person plays them: a click, then the keyboard's Return (START) and
// arrows only, with the page's defaults (a Controller Pak, no test settings, real sound). Two checks:
//   1. ONLINE: Return on the MAIN MENU's ONLINE row opens the ONLINE screens (not the local game's PLAYERS / mode select / race); a
//      page with an invite creates a room with CREATE ROOM and a second one joins it from BROWSE ROOMS; a page without an invite stays
//      on the ONLINE screens with "YOU NEED AN INVITE LINK", and CREATE ROOM there starts nothing.
//   2. Sound: the page's AudioContext runs after the first press, and its output (an AnalyserNode on the mixer's worklet node) is not
//      silent. With the start gate (the default, --gate 1: ?RUSH_GATE=1, which automation otherwise skips) that first press is the
//      gate's own key: the context must run right after it, before any other click or key; with --gate 0 it is the first click. Headless Chromium lets every AudioContext run, so the page gets the browsers' autoplay rule here as a stand-in: a context
//      made outside a user gesture starts suspended, and its resume() outside a gesture stays pending (as Chrome's does).
//
//   web/serve.py &                                                                                  # the web build on :8049
//   (cd online && ONLINE_ALLOWED_ORIGINS=http://localhost:8049 ONLINE_DEV_INVITE=<code> npm run dev) &   # the lobby on :8787
//   node web/test/human_e2e.mjs --invite <code> [--url http://localhost:8049/] [--lobby http://localhost:8787] [--out DIR] [--timeout 600]
//                               [--gate 1|0]
//
// --url may be a deployment (its page defaults to its own origin's lobby; pass the same origin as --lobby). Needs Playwright
// (PLAYWRIGHT_DIR, default /tmp/online-tools/pw). Writes <out>/report.json, <out>/page<i>.log and screenshots. Exit 0 when every check holds.
import { createRequire } from 'node:module';
import fs from 'node:fs';
import path from 'node:path';
import { checkInviteTaken, inviteCodeFor, openInvite } from './invite_link.mjs';
import { audioTap } from './audio_tap.mjs';

const args = Object.fromEntries(process.argv.slice(2).reduce((acc, a, i, all) => (a.startsWith('--') ? [...acc, [a.slice(2), all[i + 1]]] : acc), []));
const webUrl = args.url || 'http://localhost:8049/';
const lobbyUrl = (args.lobby || 'http://localhost:8787').replace(/\/+$/, '');
const out = args.out || '/tmp/online-e2e/human';
const timeoutS = Number(args.timeout || 600);
const gateOn = args.gate !== '0';
process.env.PLAYWRIGHT_BROWSERS_PATH ||= '/tmp/online-tools/pw/browsers';
const require = createRequire(path.join(process.env.PLAYWRIGHT_DIR || '/tmp/online-tools/pw', 'package.json'));
const { chromium } = require('playwright');
fs.mkdirSync(out, { recursive: true });

const t0 = Date.now();
const deadline = t0 + timeoutS * 1000;
const say = (s) => console.log(`[human ${((Date.now() - t0) / 1000).toFixed(1)} s] ${s}`);
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

// the ONLINE screens (game/boot/online_link.h online_screens_where): screen * 16 + row; 512 + row: the MAIN MENU
const SC = { ONLINE: 0, CREATE: 1, BROWSE: 2, LOBBY: 3 };
const ONLINE_ROW = { BROWSE: 0, CREATE: 1 };
const CREATE_ROW_CREATE = 12;
const MAIN_MENU = 512, MAIN_MENU_ONLINE_ROW = 5;
// the game's state word: the local game's screens after the MAIN MENU (PLAYERS, the mode select, the track select), and the ONLINE screens
const LOCAL_GAME_STATES = [0x20, 0x40, 0x80, 0x100, 0x4000];
const ONLINE_SCREENS_STATE = 0x10000000;
const INVITE_TEXT = 'YOU NEED AN INVITE LINK';

const browser = await chromium.launch({ headless: true, args: ['--enable-unsafe-swiftshader', '--use-angle=swiftshader',
  '--disable-background-timer-throttling', '--disable-renderer-backgrounding', '--disable-backgrounding-occluded-windows'] });
const inviteCode = await inviteCodeFor(lobbyUrl, args);
const report = { ok: false, failures: [], pages: [] };
const fail = (what) => { report.failures.push(what); say('FAIL ' + what); };

async function openPage(i, invite) {
  const ctx = await browser.newContext({ viewport: { width: 900, height: 760 } });
  const page = await ctx.newPage();
  const log = [];
  page.on('console', (m) => log.push(m.text()));
  page.on('pageerror', (e) => { log.push('PAGEERROR ' + e.message); say(`page${i} error: ${e.message}`); });
  await page.addInitScript(audioTap, { gate: true });
  const query = invite ? await openInvite(page, lobbyUrl, inviteCode, invite) : {};
  // the deployed page's defaults: its RUSH_SITE_DEFAULTS give RUSH_ONLINE_LOBBY; a local page gets it in the address
  const u = new URL(webUrl);
  if (new URL(lobbyUrl).origin !== u.origin) u.searchParams.set('RUSH_ONLINE_LOBBY', lobbyUrl);
  for (const [k, v] of Object.entries(query)) u.searchParams.set(k, v);
  u.searchParams.set('RUSH_GATE', gateOn ? '1' : '0');
  await page.goto(u.href);
  if (invite === 'page') await checkInviteTaken(page, lobbyUrl, inviteCode);
  const p = { i, page, log, ctx };
  if (gateOn) await passGate(p);
  await page.waitForFunction(() => window.rushOnline && window.rushOnline.phase === 'screens', null, { timeout: 180000 });
  return p;
}

const tap = (page) => page.evaluate(() => (window.audioTap ? window.audioTap() : null));

/** The start gate (web/shell/site.js gate): shown once the game is loaded; one key passes it, and that key is the gesture the sound
 *  starts in. The context must be running right after it, with no other click or key. */
async function passGate(p) {
  await p.page.locator('#gate').waitFor({ state: 'visible', timeout: 180000 });
  p.beforeGate = await tap(p.page);
  if (p.beforeGate && p.beforeGate.state === 'running') fail(`page${p.i}: the AudioContext runs before the gate's press`);
  await p.page.screenshot({ path: path.join(out, `page${p.i}_gate.png`) });
  await p.page.keyboard.press('Enter');
  const started = await p.page.evaluate(() => Promise.race([window.RushApp.userStarted.then(() => true),
                                                           new Promise((r) => setTimeout(() => r(false), 5000))]));
  if (!started) fail(`page${p.i}: RushApp.userStarted did not resolve after the gate's key`);
  let t = null;
  const end = Date.now() + 3000;
  while (Date.now() < end) {
    t = await tap(p.page);
    if (t && t.state === 'running') break;
    await sleep(100);
  }
  p.afterGate = t;
  say(`page${p.i}: gate passed with Return; sound before ${p.beforeGate?.state ?? 'none'}, after ${t?.state ?? 'none'}`);
  if (!t || t.contexts === 0) fail(`page${p.i}: the gate's press made no AudioContext`);
  else if (t.state !== 'running') fail(`page${p.i}: the AudioContext is ${t.state} after the gate's press`);
}

async function state(p) {
  return p.page.evaluate(() => {
    const o = window.rushOnline;
    const l = o.lobby();
    return { phase: o.phase, where: o.where, field: o.field, gameState: o.gameState >>> 0, status: l.status, rooms: l.rooms.map((r) => r.id),
             room: l.room.in_room ? { id: l.room.id, code: l.room.code, humans: l.room.humans } : null, audio: window.audioTap ? window.audioTap() : null };
  });
}
const screenOf = (w) => (w < 0 || w >= 512 ? -1 : (w & 255) >> 4);
const rowOf = (w) => w & 15;
const fieldOf = (p) => p.page.evaluate(() => window.rushOnline.field);

/** A key press as a person makes one: down for at least 120 ms and until the game has run 3 fields with it, then up. */
async function press(p, key) {
  await p.page.keyboard.down(key);
  const from = await fieldOf(p), end = Date.now() + 10000;
  await sleep(120);
  while (Date.now() < end && (await fieldOf(p)) < from + 3) await sleep(30);
  await p.page.keyboard.up(key);
  await sleep(250);
}

async function waitFor(p, what, cond, ms = 15000) {
  const end = Math.min(deadline, Date.now() + ms);
  let s = null;
  while (Date.now() < end) {
    s = await state(p);
    if (cond(s)) return s;
    await sleep(100);
  }
  throw new Error(`page${p.i}: ${what} (where ${s?.where}, game state 0x${(s?.gameState ?? 0).toString(16)}, status "${s?.status}")`);
}

/** Up or down to `row` of whatever the screen is, the way a person does it: watching the highlight. */
async function toRow(p, row, rowNow) {
  for (let n = 0; n < 24; n++) {
    const s = await state(p);
    const r = rowNow(s.where);
    if (r === row) return;
    await press(p, r < row ? 'ArrowDown' : 'ArrowUp');
    await waitFor(p, 'the highlight moved', (t) => t.where !== s.where, 5000).catch(() => {});
  }
  throw new Error(`page${p.i}: row ${row} not reached`);
}

/** The first click, Return through the title, the MAIN MENU's ONLINE row, Return: the ONLINE screens, never the local game. */
async function toOnline(p) {
  const box = await p.page.locator('canvas').first().boundingBox();
  await p.page.mouse.click(box.x + box.width / 2, box.y + box.height / 2);
  for (let n = 0; n < 12 && (await state(p)).where < MAIN_MENU; n++) {
    await press(p, 'Enter');
    await sleep(1200);
  }
  await waitFor(p, 'the MAIN MENU', (s) => s.where >= MAIN_MENU, 20000);
  await toRow(p, MAIN_MENU_ONLINE_ROW, (w) => (w >= MAIN_MENU ? w - MAIN_MENU : -1));
  await press(p, 'Enter');
  const end = Date.now() + 10000;
  while (Date.now() < end) {
    const s = await state(p);
    if (LOCAL_GAME_STATES.includes(s.gameState)) throw new Error(`page${p.i}: Return on ONLINE started the local game (game state 0x${s.gameState.toString(16)})`);
    if (s.gameState === ONLINE_SCREENS_STATE && screenOf(s.where) === SC.ONLINE) { say(`page${p.i}: Return on ONLINE -> the ONLINE screen`); return s; }
    await sleep(100);
  }
  throw new Error(`page${p.i}: the ONLINE screen did not open`);
}

/** The sound: suspended before any gesture (the autoplay stand-in is in force), running and not silent after the first press. */
async function checkSound(p, before) {
  if (!gateOn && (!before || before.contexts === 0)) { fail(`page${p.i}: no AudioContext was made`); return; }
  let max = 0, s = null;
  const end = Date.now() + 8000;
  while (Date.now() < end) {
    s = (await state(p)).audio;
    if (s.state === 'running') max = Math.max(max, s.rms);
    if (max > 0.005) break;
    await sleep(150);
  }
  p.sound = { beforeGesture: before?.state ?? 'none', afterGate: p.afterGate?.state ?? null, after: s.state, maxRms: Number(max.toFixed(4)) };
  say(`page${p.i}: sound ${JSON.stringify(p.sound)}`);
  if (s.state !== 'running') fail(`page${p.i}: the AudioContext is ${s.state} after the first click and keys`);
  else if (!(max > 0.005)) fail(`page${p.i}: the sound output is silent (RMS ${max})`);
}

const pages = [];
try {
  const host = await openPage(0, 'link');
  const guest = await openPage(1, 'page');
  const outsider = await openPage(2, null);
  pages.push(host, guest, outsider);
  const before = gateOn ? { audio: host.beforeGate } : await state(host);
  if (before.audio && before.audio.state === 'running') fail('page0: the AudioContext runs before any gesture: the autoplay stand-in is not in force');

  // the host: ONLINE, CREATE ROOM, CREATE
  await toOnline(host);
  await checkSound(host, before.audio);
  await toRow(host, ONLINE_ROW.CREATE, (w) => (screenOf(w) === SC.ONLINE ? rowOf(w) : -1));
  await press(host, 'Enter');
  await waitFor(host, 'the CREATE ROOM screen', (s) => screenOf(s.where) === SC.CREATE);
  await toRow(host, CREATE_ROW_CREATE, (w) => (screenOf(w) === SC.CREATE ? rowOf(w) : -1));
  await press(host, 'Enter');
  const made = await waitFor(host, 'the room lobby of the new room', (s) => screenOf(s.where) === SC.LOBBY && s.room, 20000);
  say(`page0: CREATE ROOM -> room ${made.room.code}`);
  await host.page.screenshot({ path: path.join(out, 'page0_room.png') });

  // the guest: ONLINE, BROWSE ROOMS, the host's room
  await toOnline(guest);
  await toRow(guest, ONLINE_ROW.BROWSE, (w) => (screenOf(w) === SC.ONLINE ? rowOf(w) : -1));
  await press(guest, 'Enter');
  await waitFor(guest, 'the host\'s room in BROWSE ROOMS', (s) => screenOf(s.where) === SC.BROWSE && s.rooms.includes(made.room.id), 20000);
  await press(guest, 'Enter');
  const joined = await waitFor(guest, 'the host\'s room lobby', (s) => screenOf(s.where) === SC.LOBBY && s.room, 20000);
  if (joined.room.id !== made.room.id) fail(`page1 joined room ${joined.room.id}, not the host's ${made.room.id}`);
  await waitFor(host, 'two players in the room', (s) => s.room && s.room.humans === 2, 15000);
  say(`page1: joined room ${joined.room.code}; the host sees 2 players`);
  await guest.page.screenshot({ path: path.join(out, 'page1_room.png') });

  // no invite: the ONLINE screens say so, and CREATE ROOM starts nothing
  await toOnline(outsider);
  await waitFor(outsider, `"${INVITE_TEXT}"`, (s) => s.status === INVITE_TEXT, 15000);
  await toRow(outsider, ONLINE_ROW.CREATE, (w) => (screenOf(w) === SC.ONLINE ? rowOf(w) : -1));
  await press(outsider, 'Enter');
  await sleep(3000);
  const after = await state(outsider);
  if (LOCAL_GAME_STATES.includes(after.gameState) || after.gameState !== ONLINE_SCREENS_STATE)
    fail(`page2 (no invite): CREATE ROOM left the ONLINE screens (game state 0x${after.gameState.toString(16)})`);
  if (after.room) fail('page2 (no invite): it is in a room');
  say(`page2: no invite -> "${after.status}", still on the ONLINE screens (where ${after.where})`);
  await outsider.page.screenshot({ path: path.join(out, 'page2_no_invite.png') });
} catch (e) {
  fail(String(e.message || e));
}

for (const p of pages) {
  fs.writeFileSync(path.join(out, `page${p.i}.log`), p.log.join('\n') + '\n');
  report.pages.push({ page: p.i, sound: p.sound ?? null, final: await state(p).catch(() => null) });
  if (report.failures.length) await p.page.screenshot({ path: path.join(out, `page${p.i}_end.png`) }).catch(() => {});
}
report.ok = report.failures.length === 0;
fs.writeFileSync(path.join(out, 'report.json'), JSON.stringify(report, null, 2));
say(report.ok ? 'PASS' : `FAIL: ${report.failures.join('; ')}`);
await browser.close();
process.exit(report.ok ? 0 : 1);
