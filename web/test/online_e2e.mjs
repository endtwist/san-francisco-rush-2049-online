// web/test/online_e2e.mjs -- an online match of the browser app, end to end, on this machine: N headless Chromium pages, each running
// the web build, meet in the local lobby through the in-game ONLINE screens (driven with keys: NAME, CREATE ROOM or BROWSE ROOMS,
// READY, START RACE), race over WebRTC (host candidates on localhost) with a conditioned link so that rollbacks really happen, and must
// end at ONLINE RESULTS with the same results and the same state hash at every tick two pages both reported.
//
//   web/serve.py &                                                      # the web build on :8049
//   (cd online && ONLINE_ALLOWED_ORIGINS=http://localhost:8049 ONLINE_DEV_INVITE=<code> npm run dev) &   # the lobby on :8787
//   node web/test/online_e2e.mjs --pages 2 --invite <code> --out /tmp/online-e2e/run [--delay 40 --jitter 30 --loss 0] [--laps 1]
//        [--mode stunt --minutes 1] [--track T] [--car C] [--timeout 900]
//
// The lobby needs an invite (online/lib/server/invites.ts; <code>: 32 base64url characters, e.g. from
// `node -e "console.log(require('crypto').randomBytes(24).toString('base64url'))"`). Even pages open the lobby's /i/<code> link,
// odd pages load with ?invite=<code> (the page takes it and drops it from the address bar); a session without the invite is refused.
//
// Needs Playwright (PLAYWRIGHT_DIR, default /tmp/online-tools/pw) and its Chromium (PLAYWRIGHT_BROWSERS_PATH). Every page is its own
// browser context (its own IndexedDB, its own renderer process). The cars drive themselves (RUSH_ONLINE_AUTOPILOT=1: gas and the
// drone pilot's steering through the page's readLocalPad). Writes <out>/report.json, <out>/page<i>.log and the captured frames
// (<out>/page<i>_<name>.png: lobby, mid-race, results). Exit 0 only when the match finished on every page with no desync verdict,
// equal hashes and equal results.
import { createRequire } from 'node:module';
import { execFileSync } from 'node:child_process';
import fs from 'node:fs';
import path from 'node:path';
import { packFiles, storePack } from './pack_store.mjs';
import { checkInviteTaken, inviteCodeFor, openInvite } from './invite_link.mjs';
import { audioRecord, audioTap, loudest } from './audio_tap.mjs';
import { useRemap } from './remap_keys.mjs';

const args = Object.fromEntries(process.argv.slice(2).reduce((acc, a, i, all) => (a.startsWith('--') ? [...acc, [a.slice(2), all[i + 1]]] : acc), []));
const N = Number(args.pages || 2);
const webUrl = args.url || 'http://localhost:8049/';
const lobbyUrl = args.lobby || 'http://localhost:8787';
const out = args.out || '/tmp/online-e2e/run';
const timeoutS = Number(args.timeout || 900);
const delay = Number(args.delay ?? 40), jitter = Number(args.jitter ?? 30), loss = Number(args.loss ?? 0);
const laps = Number(args.laps || 1);
// --track T: the room's track (the CREATE ROOM screen's TRACK row, race 0-5; default: the screen's own). The room races MAX PLAYERS cars
// with AI FILL on.
const track = args.track !== undefined ? Number(args.track) : null;
// --max-players N: the room's MAX PLAYERS (2-16; default: the screen's 8), by side presses checked on the screen and in the room's
// settings: with AI FILL on the race and ONLINE RESULTS have N cars
const maxPlayers = args['max-players'] !== undefined ? Number(args['max-players']) : null;
// --mode M: the room's mode, race (default), circuit, battle or stunt (the CREATE ROOM screen's MODE row; --track is then that mode's
// track or arena, and LAPS is only set for race). --minutes N: a battle or stunt room's MINUTES row (default: the screen's 3).
const ROOM_MODES = ['race', 'circuit', 'battle', 'stunt'];
const mode = args.mode || 'race';
if (!ROOM_MODES.includes(mode)) throw new Error(`--mode ${mode}: not one of ${ROOM_MODES.join(', ')}`);
const minutes = args.minutes !== undefined ? Number(args.minutes) : null;
// --car C: every page picks car C (0-12) with CHANGE CAR in the room lobby, the game's own car select, before READY. The cars 6-12 are
// the ones a fresh profile has locked: the app's "Unlock all" (on by default) lists them.
const car = args.car !== undefined ? Number(String(args.car).split(',')[0]) : null;
// --car C1,C2,..: page i picks car C_i (the last one for the pages after it)
const carList = args.car !== undefined ? String(args.car).split(',').map(Number) : null;
const carOf = (i) => (carList ? carList[Math.min(i, carList.length - 1)] : null);
// --close-page I --close-at T: page I's tab closes once it reaches tick T; the host takes its seat over, and the race must still
// finish on the other pages with equal hashes and results. Page 0 is the host: closing it moves the host term (the lobby's
// host-lost arbiter) to another page, which then takes page 0's seat over.
const closePage = args['close-page'] !== undefined ? Number(args['close-page']) : -1;
const closeAt = Number(args['close-at'] || 1500);
// --rejoin-page I: once every page is ready, page I reloads its tab and joins the room again from BROWSE ROOMS. The browser is the
// same lobby player (its stored identity), so the room lobby must show exactly N humans on every page, each name once
// (<out>/page0_lobby_rejoined.png, page<I>_lobby_rejoined.png), and the race runs as usual.
const rejoinPage = args['rejoin-page'] !== undefined ? Number(args['rejoin-page']) : -1;
// --link-cut-page I --link-cut-at T --link-cut-ms MS: page I's datagrams stop both ways once it reaches tick T, for MS ms (default 12000),
// while both pages keep their lobby (window.rushOnline.cutNetwork(true / false), no offline context): a failed link, not a gone page.
// The host term must not move; every page must finish with equal hashes and results.
const linkCutPage = args['link-cut-page'] !== undefined ? Number(args['link-cut-page']) : -1;
const linkCutAt = Number(args['link-cut-at'] || 1500);
const linkCutMs = Number(args['link-cut-ms'] || 12000);
// --stall-page I --stall-at T --stall-ms MS: page I's main thread is held for MS ms once it reaches tick T (a frozen tab), then it
// runs on; every page must still finish with equal hashes and results
const stallPage = args['stall-page'] !== undefined ? Number(args['stall-page']) : -1;
// --stall-at T1,T2,..: a stall at each of those ticks in turn (a page busy now and then: a tab switch, a GC, another app)
const stallAts = String(args['stall-at'] || 1500).split(',').map(Number);
const stallAt = stallAts[0];
const stallMs = Number(args['stall-ms'] || 3000);
// --cut-page I --cut-at T: page I loses its network once it reaches tick T (its browser context goes offline and its datagrams stop
// both ways, window.rushOnline.cutNetwork). The other pages must finish the race (with page 0 cut, the host term moves); page I must
// show the "connection lost" notice (<out>/page<i>_connection_lost.png), offer the way back after 15 s (<out>/page<i>_leave.png),
// and be back on the ONLINE screens after Escape. Its results are not compared.
const cutPage = args['cut-page'] !== undefined ? Number(args['cut-page']) : -1;
const cutAt = Number(args['cut-at'] || 600);
// --desync-page I --desync-at T: page I flips one hashed byte of its state at its first canonical tick from T on (the forced desync:
// RUSH_TEST_DESYNC_TICK). That page must be found outside the majority, go back to the newest tick every page agreed on, re-simulate
// and agree again; its re-sync time is reported, and the desync notices of that one seat are expected
const desyncPage = args['desync-page'] !== undefined ? Number(args['desync-page']) : -1;
const desyncAt = Number(args['desync-at'] || 9000);
// --viewports 720x560,1280x600: each page's window size, in page order (the last one for the pages after it); default 720x560 for all.
// With high quality the drawing follows the window's shape (web/shell/shell.js sizeCanvas): peers then draw at different aspects.
const viewports = (args.viewports || '720x560').split(',').map((v) => v.split('x').map(Number)).map(([width, height]) => ({ width, height }));
// --sound 1: the pages play their sound through a real AudioContext (not RUSH_AUDIO_CAPTURE's hash), and mid-race every page's output
// must not be silent (an AnalyserNode on the mixer's worklet node: web/test/audio_tap.mjs)
const sound = args.sound === '1';
// --random-names 1: the pages keep the names a fresh browser gets (a random adjective + animal: online/lib/names/racer-names.ts) in
// place of P0, P1, ... and no NAME entry; the names must differ, be the stored CamelCase name upper-cased, and show in the room lobby
const randomNames = args['random-names'] === '1';
const debugTick = args['debug-tick'];   // digests of the state in 4 KB blocks after that tick on every page: where they differ
// --park 0,1: those pages do not drive (no autopilot, no input): their cars stay on the grid, as a player who stops
const parkPages = String(args.park ?? '').split(',').filter(Boolean).map(Number);
// --remap 1: player 1's controls remapped on every page (web/test/remap_keys.mjs); the pages in a race (pageInRace) press the race map
const pageInRace = new Set();
// --throttle I:R[,I:R]: page I's CPU runs R times slower (DevTools Emulation.setCPUThrottlingRate; Chromium only), a weaker laptop; its
// simulation worker gets RUSH_SIM_SLOWDOWN=R (the throttle does not reach workers)
// --race-wait S: how long a page may take from START RACE to racing (default 120 s; a starved page on a loaded machine takes longer)
const raceWaitS = Number(args['race-wait'] || 120);
const throttles = new Map(String(args.throttle ?? '').split(',').filter(Boolean).map((t) => t.split(':').map(Number)));
// --clock-skew I:MS[,I:MS]: page I's machine clock (Date.now, on the page and in its simulation worker) runs MS ms off the others' (two
// players' machines' clocks differ: a second or two is common); the lobby, the clock sync and the match must not care
const clockSkews = new Map(String(args['clock-skew'] ?? '').split(',').filter(Boolean).map((t) => t.split(':').map(Number)));
// Every page's net stats (web/online/src/net-stats.ts) and sound queue (shell.js window.rushAudioStats) are in the report (netStats).
// --keys-page I --keys-at T --keys K1,K2,..: keys page I presses mid-race (see the race below); hold<ms>:<K>[+<K>]: keys held together
// --join-how code|link: how pages 1.. join page 0's room (default: BROWSE ROOMS). code: JOIN BY CODE, typing the code the room lobby
// shows (ROOM CODE) on the game's letter grid. link: page 0's "Copy invite" link (web/online browser/room-invite.ts), opened in a fresh
// browser context that never had the site's invite: the page must be let in by the link, join the room, and land on its lobby by itself
// (no key pressed: the game goes from its title through the MAIN MENU to the room lobby, online_link.h online_link_request_open).
const joinHow = args['join-how'] || 'browse';
// --link-only 1 (with --join-how link): stop once the pages are in the room by the link; then one more fresh page opens a link with a room
// code no room has (?room=ZZZZZZ) and must land, with no key pressed, on ONLINE with "NO ROOM WITH THAT CODE" on its status line
// (<out>/page<N>_link_bad_code.png). No race.
const linkOnly = args['link-only'] === '1';
// --countdown-keys 1: during the countdown after START RACE every page presses the room lobby's keys (A, B, R, Z, up, down): none may
// act (the rows are off), the room keeps every player, and the race starts as usual (<out>/page<i>_countdown.png)
const countdownKeys = args['countdown-keys'] === '1';
// --resize-mid-race WxH: 5 s into the race every page's window becomes WxH (the screens' canvas is resized while the race has the
// screen); after the results every page goes back to the room lobby with B (<out>/page<i>_lobby_after.png and _lobby_after_page.png)
const resizeMidRace = args['resize-mid-race'] ? args['resize-mid-race'].split('x').map(Number) : null;
// --lobby-after 1: after ONLINE RESULTS, B back to the room lobby and capture it (on with --resize-mid-race)
const lobbyAfter = args['lobby-after'] === '1' || resizeMidRace !== null;
// --late-join-page I: page I joins page 0's room only once page 0's first race is running (BROWSE ROOMS, the room listed as racing). Its
// room lobby must show the race in progress (the room racing, no match for this page, its seat WAITING, WATCH RACE first, START RACE / READY
// off: Up / Down never select it, and no lobby request is sent while its keys are pressed: <out>/page<I>_lobby_race_in_progress.png). Page 0 races on
// alone; after its results both are in the room lobby, page I READY, START RACE: the race the hashes and results are compared on.
const lateJoinPage = args['late-join-page'] !== undefined ? Number(args['late-join-page']) : -1;
// --spectate-page I [--spectate-at T]: page I joins page 0's room once its race reaches tick T (default 600; BROWSE ROOMS) and watches it.
// WATCH RACE must be the room lobby's first row, selected (<out>/page<I>_lobby_watch_row.png); A takes the page into the race as a
// spectator (the host's snapshot, then the canonical ticks: online/lib/protocol/spectate.ts). Its frames of three cars in turn, right
// switching (<out>/page<I>_spectate_car<k>.png: the SPECTATING banner with the car's name, place and lap), and every page's frames at tick
// 900 as usual. Its hashes from the snapshot on are compared with the racers' as any page's (at least 10 hash ticks), its results and race
// end must be theirs, and the snapshot's size and times are reported (report.spectate). After ONLINE RESULTS it goes back to the room
// lobby, which has it seated for the next race: READY runs. The race the others race is the one compared (no second race).
const spectatePage = args['spectate-page'] !== undefined ? Number(args['spectate-page']) : -1;
const spectateAt = Number(args['spectate-at'] || 600);
// --settings-mode M: once every page is ready, page 0 changes the room's MODE to M in ROOM SETTINGS (the host's ROOM SETTINGS row in the
// room lobby: <out>/page0_lobby_settings_row.png, <out>/page0_room_settings_mode.png), SAVE SETTINGS; every page's room lobby must show
// mode M, the others READY again, and the race started is M's (with --track unset: its first track or arena)
const settingsMode = args['settings-mode'] || null;
if (settingsMode && !['race', 'circuit', 'battle', 'stunt'].includes(settingsMode)) throw new Error(`--settings-mode ${settingsMode}: not a mode`);
// --team-change 1 (a battle room): the battle car select's TEAM row (CHANGE CAR in the room lobby, the game's own car select, row kind 10)
// is stepped through every team (0-3, D-right; then one D-left) by page 0 before the others join, by every other page after it joined and by
// page 0 again once everyone is in the room; after each press the page must still run its fields (the owner's report: the page hung there,
// fe10_car.c option_team with one local player). Each team's frame is <out>/page<i>_team_<when>_<team>.png; report.teamChanges.
const teamChange = args['team-change'] === '1';
if (teamChange && mode !== 'battle' && settingsMode !== 'battle') throw new Error('--team-change needs a battle room (--mode battle)');
// --team-pick T0,T1,..: a battle room with TEAMS on in which page i picks team T_i (0 BLUE, 1 RED, 2 YELLOW, 3 GREEN) in CHANGE CAR's TEAM
// row (page 0 before the others join, the others after joining). Every page's room lobby must show every player's team (the seat list's
// swatch: <out>/page<i>_lobby_teams.png), the match request must carry them, and the race runs as usual (each page's own car in its team's
// colour: page<i>_race.png). The CREATE ROOM screen of the battle room must have no CATCH UP row (<out>/page0_create_battle.png).
const teamPicks = args['team-pick'] !== undefined ? String(args['team-pick']).split(',').map(Number) : null;
if (teamPicks && mode !== 'battle') throw new Error('--team-pick needs --mode battle');
const keysPage = args['keys-page'] !== undefined ? Number(args['keys-page']) : -1;
const keysAt = Number(args['keys-at'] || 600);
const keyList = String(args.keys ?? 'Enter').split(',').filter(Boolean);

// The game's blink of a car in its grace period (cars/blink_resurrecting_cars.c, render/car_draw_cb.c), one step per frame of the N64's
// (24 a second): the blink's flag is set on 3 steps of 4 before 2 s, 2 of 3 before 4 s, then 1 of 2; car_draw_cb toggles the body's hidden
// bit on each step with the flag set and shows it on a step without. Whether the body shows on step `step` of the grace period:
const N64_FRAMES_PER_SECOND = 24;
function gameBlinkShown(step) {
  let state = -1, count = -1, flag = false, hidden = false;
  for (let k = 0; k <= step; k++) {
    if (--state < 0) {
      count++;
      flag = count % 2 === 0;
      const at = k / N64_FRAMES_PER_SECOND;
      state = !flag ? 0 : at < 2 ? 2 : at < 4 ? 1 : 0;
    }
    hidden = flag ? !hidden : false;
  }
  return !hidden;
}
// web_car_bodies' grace bands (render/ghost_car.h GRACE_BANDS): the times into the grace period they count, and the share of the 60 Hz
// fields in each that the game's blink shows the body in (field n of the car's clock is on step floor(n * 24 / 60): 2 or 3 fields a step)
const GRACE_BAND_SECONDS = [[0, 2], [2, 4], [4, 8], [8, 16]];
const GRACE_BAND_SHARE = GRACE_BAND_SECONDS.map(([from, to]) => {
  let shown = 0;
  for (let field = from * 60; field < to * 60; field++) shown += gameBlinkShown(Math.floor((field * 2) / 5)) ? 1 : 0;
  return shown / ((to - from) * 60);
});
const GRACE_SHARE_TOLERANCE = 0.08;   // the shown share within 8 percentage points of the game's pattern's
/** The share of the grace frames the game's blink shows, weighted by the frames counted in each band; null with no bands. */
function expectedGraceShare(bands) {
  if (!Array.isArray(bands) || bands.length !== GRACE_BAND_SHARE.length) return null;
  const frames = bands.reduce((n, b) => n + b.frames, 0);
  return frames > 0 ? bands.reduce((n, b, i) => n + b.frames * GRACE_BAND_SHARE[i], 0) / frames : null;
}
process.env.PLAYWRIGHT_BROWSERS_PATH ||= '/tmp/online-tools/pw/browsers';
const require = createRequire(path.join(process.env.PLAYWRIGHT_DIR || '/tmp/online-tools/pw', 'package.json'));
const { chromium } = require('playwright');
fs.mkdirSync(out, { recursive: true });

const t0 = Date.now();
const elapsed = () => ((Date.now() - t0) / 1000).toFixed(1) + ' s';
const deadline = t0 + timeoutS * 1000;
const say = (s) => console.log(`[e2e ${elapsed()}] ${s}`);
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

// the ONLINE screens (game/boot/online_link.h online_screens_where): screen * 16 + row, + 256 with a name entry open
const SC = { ONLINE: 0, CREATE: 1, BROWSE: 2, LOBBY: 3, RESULTS: 4 };
const ONLINE_ROW = { BROWSE: 0, CREATE: 1, CODE: 2, QUICK: 3, NAME: 4 };
const CREATE_ROW = { MAX: 2, MODE: 3, TRACK: 4, LAPS: 5, TEAMS: 6, MINUTES: 8, CATCH_UP: 11, CREATE: 12 };   // CR_* (where reports them)
// --race-seconds S: compare the hashes after S s of racing instead of awaiting the results (a battle's drone pilots never score)
const raceSeconds = Number(args['race-seconds'] || 0);

// each page's CPU profile for --profile-s seconds (default 8): the functions with the most self time, and the whole profile in
// <out>/page<i><label>.cpuprofile (Chromium's DevTools format)
// and each page's simulation worker's (page<i>_worker<label>.cpuprofile): a worker is a target of its own, reached through the page's
// session (workerSessions)
// ---- RUSH_DESYNC_PROBE=1: where the pages' states differ at a desync verdict's tick (web/online/src/browser/sim-worker.ts probe) ----
// Each page's worker takes the state after the tick of each of its first desync verdicts (its own or another page's): the bytes the sim
// hash covers and their 4 KB digests. Once every page has taken a tick (or 10 s after the first did), the pages whose digests differ
// from the host's (page 0, else the largest group) are compared with it block by block: the differing bytes, and what the game holds
// there (web_describe_address). report.probes; a line each.
const probeOn = /(^|,)RUSH_DESYNC_PROBE=1(,|$)/.test(args.settings || '');
const probeDone = new Set();
const probeSeen = new Map();
let probeBusy = false;
async function compareProbes(final) {
  const live = pages.filter((p) => !p.closed);
  const all = await Promise.all(live.map((p) => p.page.evaluate(() => window.rushOnline.probes && window.rushOnline.probes()).catch(() => null)));
  const ticks = new Set();
  for (const m of all) for (const t of Object.keys(m || {})) ticks.add(Number(t));
  for (const tick of [...ticks].sort((a, b) => a - b)) {
    if (probeDone.has(tick)) continue;
    if (!probeSeen.has(tick)) probeSeen.set(tick, Date.now());
    const have = all.map((m, k) => (m && Array.isArray(m[tick]) ? k : -1)).filter((k) => k >= 0);
    if (have.length < live.length && !final && Date.now() - probeSeen.get(tick) < 10000) continue;
    probeDone.add(tick);
    const key = (k) => all[k][tick].map((r) => `${r.start}:${r.digests.join(',')}`).join('|');
    const groups = new Map();
    for (const k of have) { const g = groups.get(key(k)) || []; g.push(k); groups.set(key(k), g); }
    const entry = { tick, pages: have.map((k) => live[k].i), groups: [...groups.values()].map((g) => g.map((k) => live[k].i)), why: {}, diffs: [] };
    for (let k = 0; k < live.length; k++) if (all[k] && typeof all[k][tick] === 'string') entry.why[live[k].i] = all[k][tick];
    (report.probes ||= []).push(entry);
    if (groups.size < 2) { say(`desync probe tick ${tick}: ${have.length} pages' states identical (groups ${JSON.stringify(entry.groups)})`); continue; }
    const sorted = [...groups.values()].sort((a, b) => b.length - a.length);
    const ref = (sorted.find((g) => g.some((k) => live[k].i === 0)) || sorted[0])[0];
    for (const g of sorted) {
      const k = g[0];
      if (g.includes(ref)) continue;
      const blocks = [];
      all[ref][tick].forEach((r, ri) => {
        const mine = all[k][tick][ri];
        if (!mine || mine.start !== r.start) return;
        r.digests.forEach((d, b) => { if (mine.digests[b] !== d && blocks.length < 64) blocks.push(r.start + b * 4096); });
      });
      const ask = (q, ranges) => live[q].page.evaluate(([t, rs]) => window.rushOnline.probeBytes(t, rs), [tick, ranges]).catch((e) => ({ bytes: [], what: [], error: String(e) }));
      const ranges = blocks.map((a) => [a - (a % 4096) === a ? a : a, 4096]);
      const [rb, mb] = await Promise.all([ask(ref, ranges), ask(k, ranges)]);
      const runs = [];
      blocks.forEach((a, bi) => {
        const x = rb.bytes[bi] || [], y = mb.bytes[bi] || [];
        for (let i = 0; i < Math.max(x.length, y.length); i++) {
          if (x[i] === y[i]) continue;
          const last = runs[runs.length - 1];
          if (last && last.addr + last.len + 8 >= a + i) last.len = a + i - last.addr + 1;
          else if (runs.length < 48) runs.push({ addr: a + i, len: 1 });
        }
      });
      for (const r of runs) {
        const off = (q) => { const bi = blocks.findIndex((a) => r.addr >= a && r.addr < a + 4096); const b = (q === ref ? rb : mb).bytes[bi] || []; const o = r.addr - blocks[bi]; return b.slice(o, o + Math.min(r.len, 32)).map((v) => v.toString(16).padStart(2, '0')).join(''); };
        r.ref = off(ref); r.mine = off(k);
      }
      const what = await ask(k, runs.map((r) => [r.addr, 0]));
      runs.forEach((r, i) => { r.what = what.what[i]; r.addr = '0x' + r.addr.toString(16); });
      entry.diffs.push({ ref: live[ref].i, page: live[k].i, group: g.map((q) => live[q].i), blocks: blocks.length, runs });
      say(`desync probe tick ${tick}: pages ${g.map((q) => live[q].i).join(',')} differ from page ${live[ref].i} in ${blocks.length} blocks: ` +
        runs.slice(0, 12).map((r) => `${r.what} @${r.addr} (${r.len} B: ${r.ref} vs ${r.mine})`).join('; '));
    }
  }
}

async function profilePages(label) {
  const targets = pages.flatMap((p) => [{ i: p.i, name: `page${p.i}`, send: (m, q) => p.cdp.send(m, q) },
    ...[...(p.workers || [])].map((w) => ({ i: p.i, name: `page${p.i}_worker`, send: w.send }))]);
  await Promise.all(targets.map(async (p) => {
    await p.send('Profiler.enable');
    await p.send('Profiler.setSamplingInterval', { interval: 200 });
    await p.send('Profiler.start');
    await sleep(1000 * Number(args['profile-s'] || 8));
    const { profile } = await p.send('Profiler.stop');
    fs.writeFileSync(path.join(out, `${p.name}${label}.cpuprofile`), JSON.stringify(profile));
    const self = new Map();
    const dt = profile.timeDeltas || [];
    const byId = new Map(profile.nodes.map((n) => [n.id, n]));
    profile.samples.forEach((id, k) => {
      const n = byId.get(id);
      const name = `${n.callFrame.functionName || '(anon)'} ${n.callFrame.url.split('/').pop()}:${n.callFrame.lineNumber}`;
      self.set(name, (self.get(name) || 0) + (dt[k] || 0) / 1000);
    });
    const top = [...self].sort((a, b) => b[1] - a[1]).slice(0, 15);
    say(`${p.name}${label} profile:\n` + top.map(([n, ms]) => `   ${ms.toFixed(0)} ms  ${n}`).join('\n'));
  }));
}

// The page's workers as DevTools targets (Target.setAutoAttach on the page's session, not flattened: each worker's commands go through
// Target.sendMessageToTarget). A set of { send(method, params) } that fills as the page starts workers.
async function workerSessions(cdp) {
  const workers = new Set();
  const waiting = new Map();
  let nextId = 1;
  cdp.on('Target.attachedToTarget', ({ sessionId, targetInfo }) => {
    if (targetInfo.type !== 'worker') return;
    workers.add({
      url: targetInfo.url,
      send: (method, params = {}) => new Promise((resolve, reject) => {
        const id = nextId++;
        waiting.set(id, { resolve, reject });
        cdp.send('Target.sendMessageToTarget', { sessionId, message: JSON.stringify({ id, method, params }) }).catch(reject);
      }),
    });
  });
  cdp.on('Target.receivedMessageFromTarget', ({ message }) => {
    const m = JSON.parse(message);
    const w = m.id !== undefined && waiting.get(m.id);
    if (!w) return;
    waiting.delete(m.id);
    if (m.error) w.reject(new Error(m.error.message)); else w.resolve(m.result);
  });
  await cdp.send('Target.setAutoAttach', { autoAttach: true, waitForDebuggerOnStart: false, flatten: false });
  return workers;
}

/** --chrome-trace: settles once the trace is written (the browser stays open until then: a loaded machine takes a while to flush it). */
let chromeTraceDone = null;
const browser = await chromium.launch({
  headless: true,
  // --gl metal: the GPU (ANGLE on Metal) instead of SwiftShader
  args: ['--autoplay-policy=no-user-gesture-required', ...(args.gl === 'metal' ? ['--use-angle=metal', '--ignore-gpu-blocklist', '--enable-gpu'] : ['--enable-unsafe-swiftshader', '--use-angle=swiftshader']), '--enable-precise-memory-info',
         '--disable-background-timer-throttling', '--disable-renderer-backgrounding', '--disable-backgrounding-occluded-windows',
         // --chrome-flags 'A B': more Chromium switches (an experiment's, e.g. --js-flags=--no-wasm-dynamic-tiering)
         ...String(args['chrome-flags'] || '').split(' ').filter(Boolean)],
});

// --ice relay: TURN relay candidates only (RUSH_ICE=relay; the lobby must hand out TURN servers)
// --remote-page I: page I runs in a remote Chromium (a cloud browser) reached over CDP at $RUSH_E2E_REMOTE_CDP (an environment variable:
// the URL carries the session's credentials); --url and --lobby must then be public (a tunnel), and --ice stun lets WebRTC cross NATs
const remotePage = args['remote-page'] !== undefined ? Number(args['remote-page']) : -1;
const remoteBrowser = remotePage >= 0 ? await chromium.connectOverCDP(process.env.RUSH_E2E_REMOTE_CDP) : null;

const pack = args.pack ? packFiles(args.pack) : null;
const inviteCode = await inviteCodeFor(lobbyUrl, args);
if (inviteCode) {
  // without the invite cookie the lobby makes no session
  const refused = await fetch(`${lobbyUrl}/api/session`, { method: 'POST', headers: { 'content-type': 'application/json' }, body: '{"name":"OUTSIDER"}' });
  if (refused.status !== 403) throw new Error(`a session without an invite: ${refused.status}, not 403`);
}

const pages = [];
const glRenderers = [];
const recordings = [];   // --video 1: when each page's video (and sound) recording began (report.recordings)
for (let i = 0; i < N; i++) {
  // --video 1: each page's whole run recorded (Playwright's recordVideo, ~25 fps, no sound): <out>/video_page<i>/*.webm
  const viewport = viewports[Math.min(i, viewports.length - 1)];
  const recordVideo = args.video === '1' ? { recordVideo: { dir: path.join(out, `video_page${i}`), size: viewport } } : {};
  const ctx = await (i === remotePage ? remoteBrowser : browser).newContext({ viewport, ...recordVideo });
  const page = await ctx.newPage();
  const log = [];
  page.on('console', (m) => {
    const t = m.text();
    log.push(t);
    if (/\[online\]|DESYNC|error|abort|RuntimeError|failed/i.test(t)) console.log(`page${i}: ${t}`);
  });
  page.on('pageerror', (e) => { log.push('PAGEERROR ' + e.message); console.log(`page${i} error: ${e.message}`); });
  page.on('crash', () => { log.push('CRASH'); console.log(`page${i}: the page crashed`); });
  // the page's one DevTools session: the throttle, the heap probe and the profiler all use it. A session's detach resets the renderer's
  // CPU throttling (Blink's emulation agent sets the rate back to 1 when its session goes): a probe that opened and detached a session
  // of its own mid-race once left a "4x" page at full speed from 20 s on
  const cdp = await ctx.newCDPSession(page);
  const workers = await workerSessions(cdp);
  if (throttles.has(i)) {
    await cdp.send('Emulation.setCPUThrottlingRate', { rate: throttles.get(i) });
    say(`page${i}: CPU throttled ${throttles.get(i)}x`);
  }
  // --pack DIR: the pack in every page's store (view only: the match must hash the same with it); --pack-pages 0,1 for some only
  if (args.pack && (!args['pack-pages'] || args['pack-pages'].split(',').map(Number).includes(i))) await storePack(page, webUrl, pack);
  if (sound) await page.addInitScript(audioTap, { gate: false });
  // --heap-usage S: the ArrayBuffer bytes the page takes from its workers' messages and those it transfers back (window.__rushChurn): what
  // it keeps is left to its garbage collector (external memory, which drives full collections)
  if (args['heap-usage']) await page.addInitScript(() => {
    const churn = { received: 0, returned: 0 };
    window.__rushChurn = churn;
    const bytesIn = (v, depth = 0) => {
      if (!v || typeof v !== 'object' || depth > 2) return 0;
      if (v instanceof ArrayBuffer) return v.byteLength;
      if (ArrayBuffer.isView(v)) return 0;   // a view's buffer counts where the buffer itself is listed (or not at all: a copy)
      let n = 0;
      for (const k of Object.keys(v)) n += bytesIn(v[k], depth + 1);
      return n;
    };
    const post = Worker.prototype.postMessage;
    Worker.prototype.postMessage = function (msg, transfer) {
      const list = Array.isArray(transfer) ? transfer : transfer?.transfer;
      if (list) for (const t of list) if (t instanceof ArrayBuffer) churn.returned += t.byteLength;
      return post.call(this, msg, transfer);
    };
    const desc = Object.getOwnPropertyDescriptor(Worker.prototype, 'onmessage');
    Object.defineProperty(Worker.prototype, 'onmessage', {
      configurable: true,
      get() { return desc.get.call(this); },
      set(fn) {
        desc.set.call(this, fn && ((e) => {
          const d = e.data;
          if (d && typeof d === 'object') {
            if (d.bytes instanceof ArrayBuffer) churn.received += d.bytes.byteLength;
            else churn.received += bytesIn(d);
          }
          return fn.call(this, e);
        }));
      },
    });
  });
  // --video 1 with --sound 1: the page's sound recorded too (audio_tap.mjs audioRecord): <out>/audio_page<i>_<k>.webm, and in
  // report.recordings the Date.now() its recording and the page's video began (their offset lines the two up)
  if (sound && args.video === '1') await page.addInitScript(audioRecord);
  recordings[i] = { videoStartedAt: Date.now() };
  if (clockSkews.has(i)) {
    await page.addInitScript((skew) => {
      const realNow = Date.now.bind(Date);
      Date.now = () => realNow() + skew;
    }, clockSkews.get(i));
    say(`page${i}: clock ${clockSkews.get(i)} ms off`);
  }
  // --remap 1: player 1's keys remapped on every page (remap_keys.mjs); every key the test presses is pressed as the remapped one (in a
  // race: the arrows as Gas / Brake)
  if (args.remap === '1') await useRemap(page, () => pageInRace.has(i));
  const inviteHow = i % 2 ? 'page' : 'link';
  const inviteQuery = await openInvite(page, lobbyUrl, inviteCode, inviteHow);
  const q = new URLSearchParams({
    ...inviteQuery,
    RUSH_ONLINE_LOBBY: lobbyUrl, ...(randomNames ? {} : { RUSH_ONLINE_NAME: `P${i}` }), ...(args.ice === 'stun' ? {} : args.ice === 'relay' ? { RUSH_ICE: 'relay' } : { RUSH_ICE: 'none' }), RUSH_ONLINE_AUTOPILOT: parkPages.includes(i) ? '0' : '1',
    // the sample hash's capture simulates the race on the page; a spectator's machine runs in a worker, as every page's does by default, and
    // a page's state matches only machines of its own kind (the page's renderer takes its view memory first): with --spectate-page none captures
    ...(sound || spectatePage >= 0 ? {} : { RUSH_AUDIO_CAPTURE: '1' }), RUSH_PAK: 'none',
    RUSH_NET_DELAY_MS: String(delay), RUSH_NET_JITTER_MS: String(jitter), RUSH_NET_LOSS: String(loss),
    ...(debugTick ? { RUSH_DEBUG_DIGEST_TICK: debugTick } : {}),
    ...(args['debug-stacks'] ? { RUSH_DEBUG_STACKS: '1' } : {}),   // --debug-stacks 1: the compare keeps the fiber stacks' live frames
    ...(i === desyncPage ? { RUSH_TEST_DESYNC_TICK: String(desyncAt) } : {}),
    // a throttled page's simulation worker is slowed as much (DevTools' CPU throttle slows the page's thread, not its workers)
    ...(throttles.has(i) ? { RUSH_SIM_SLOWDOWN: String(throttles.get(i)) } : {}),
    ...(clockSkews.has(i) ? { RUSH_TEST_CLOCK_MS: String(clockSkews.get(i)) } : {}),
    // --settings K=V,K=V: more page settings for every page (RUSH_MAX_TICKS_PER_FRAME=6, ...)
    ...Object.fromEntries((args.settings || '').split(',').filter(Boolean).map((kv) => kv.split('='))),
    // --page-settings I:K=V[,I:K=V]: more page settings for page I only (RUSH_VIEW_WARMUP=0 on one page, ...)
    ...Object.fromEntries((args['page-settings'] || '').split(',').filter(Boolean).map((e) => e.split(':')).filter(([p]) => Number(p) === i)
      .map(([, kv]) => kv.split('='))),
  });
  await page.goto(webUrl + '?' + q.toString());
  // the GPU the page's WebGL runs on (a cloud browser must not fall back to software GL: SwiftShader, llvmpipe)
  const glRenderer = await page.evaluate(() => {
    const gl = document.createElement('canvas').getContext('webgl2');
    const ext = gl && gl.getExtension('WEBGL_debug_renderer_info');
    return gl ? String(ext ? gl.getParameter(ext.UNMASKED_RENDERER_WEBGL) : gl.getParameter(gl.RENDERER)) : 'no WebGL 2';
  }).catch((e) => `unknown (${e.message})`);
  say(`page${i}: WebGL renderer ${glRenderer}`);
  glRenderers[i] = glRenderer;
  if (inviteHow === 'page') await checkInviteTaken(page, lobbyUrl, inviteCode);
  pages.push({ i, page, log, ctx, cdp, workers });
}

async function state(p) {
  return p.page.evaluate(() => {
    const o = window.rushOnline;
    if (!o) return null;
    return { phase: o.phase, error: o.error, where: o.where, field: o.field, name: o.name, matches: o.matches.length, yourPlace: o.yourPlace, createLaps: o.createLaps, createTrack: o.createTrack, createMax: o.createMax, createMode: o.createMode, createMinutes: o.createMinutes, carRowKind: o.carRowKind, carTeam: o.carTeam,
             lobby: o.lobby(), last: o.matches.length ? o.matches[o.matches.length - 1] : null };
  });
}

async function waitFor(p, what, cond, ms = 120000) {
  const end = Math.min(deadline, Date.now() + ms);
  let s = null;
  while (Date.now() < end) {
    s = await state(p);
    if (s && s.phase === 'error') throw new Error(`page${p.i}: ${s.error}`);
    if (s && cond(s)) return s;
    await sleep(100);
  }
  throw new Error(`page${p.i}: timed out waiting for ${what} (phase ${s?.phase}, where ${s?.where})`);
}

/** The screens' field counter now. */
const fieldOf = (p) => p.page.evaluate(() => (window.rushOnline ? window.rushOnline.field : 0));

/** Wait until the screens have run `n` more fields than `from` (at most ms): the game has polled its keys meanwhile. */
async function fieldsPass(p, from, n, ms = 15000) {
  const end = Date.now() + ms;
  while (Date.now() < end && (await fieldOf(p)) < from + n) await sleep(30);
}

/**
 * One press the game sees exactly once, however loaded the machine: the key goes down, stays down until the screens have run
 * 3 fields with it, goes up, and stays up for 3 more fields (the game acts on the press edge, polled once per frame).
 */
async function press(p, key, minHoldMs = 60) {
  await p.page.keyboard.down(key);
  await fieldsPass(p, await fieldOf(p), 3);
  await sleep(minHoldMs);
  await p.page.keyboard.up(key);
  await fieldsPass(p, await fieldOf(p), 3);
}

/** A CREATE ROOM row's value (state() field `prop`) to `target` by side presses, each one waited for: a loaded machine runs several
 *  fields per page frame and repeats a held key, so a press may move the value by more than one, and the next press corrects it. */
async function setByPresses(p, prop, target, maxPresses = 30) {
  for (let k = 0; k < maxPresses; k++) {
    const v = (await state(p))[prop];
    if (v === target) return;
    await press(p, v > target ? 'ArrowLeft' : 'ArrowRight', 30);
    for (let t = 0; t < 30 && (await state(p))[prop] === v; t++) await sleep(100);
  }
}

/** Wait until the screens' position differs from `where` (at most ms). */
async function whereChanges(p, where, ms = 8000) {
  const end = Date.now() + ms;
  for (;;) {
    const s = await state(p);
    if (s.where !== where || Date.now() >= end) return s;
    await sleep(60);
  }
}

const screenOf = (w) => (w < 0 || w >= 512 ? -1 : (w & 255) >> 4);   // 512 + row: the MAIN MENU
const rowOf = (w) => w & 15;

/** Press `key` until `cond` holds (a busy page can miss a press): at most `tries` presses, `ms` each to see the effect. */
async function act(p, key, what, cond, tries = 4, ms = 10000) {
  for (let k = 0; k < tries; k++) {
    await press(p, key);
    const end = Date.now() + ms;
    while (Date.now() < end) {
      const s = await state(p);
      if (s && s.phase === 'error') throw new Error(`page${p.i}: ${s.error}`);
      if (s && cond(s)) return s;
      await sleep(100);
    }
  }
  throw new Error(`page${p.i}: ${what} did not happen after ${tries} presses of ${key}`);
}

/** Down until the row is selected on this screen, one press at a time. */
async function selectRow(p, screen, row) {
  const seen = [];
  for (let n = 0; n < 40; n++) {
    const s = await state(p);
    seen.push(s.where);
    if (screenOf(s.where) === screen && rowOf(s.where) === row) return;
    // toward the row (a loaded page's key repeat can move two rows a press: down past it, then up to it)
    await press(p, screenOf(s.where) === screen && rowOf(s.where) > row && n >= 10 ? 'ArrowUp' : 'ArrowDown');
    await whereChanges(p, s.where);   // one press at a time: the row has moved before the next
  }
  throw new Error(`page${p.i}: row ${row} of screen ${screen} not reached (where before each press: ${seen.join(' ')})`);
}

/** From the ONLINE screen into BROWSE ROOMS; a press that landed on another screen is backed out of (B) and tried again. */
async function enterBrowse(p) {
  for (let attempt = 0; attempt < 4; attempt++) {
    await selectRow(p, SC.ONLINE, ONLINE_ROW.BROWSE);
    await press(p, 'KeyX');
    const end = Date.now() + 10000;
    while (Date.now() < end) {
      const s = await state(p);
      if (screenOf(s.where) === SC.BROWSE) return;
      if (screenOf(s.where) !== SC.ONLINE) break;
      await sleep(100);
    }
    say(`page${p.i}: not on BROWSE ROOMS (where ${(await state(p)).where}); back and again`);
    for (let k = 0; k < 4 && screenOf((await state(p)).where) !== SC.ONLINE; k++) { await press(p, 'Escape'); await sleep(800); }
  }
  throw new Error(`page${p.i}: BROWSE ROOMS not reached`);
}

async function capture(p, name, queued = false) {
  if (!queued) await p.page.evaluate((n) => window.rushOnline.captureNext(n), name);
  const end = Date.now() + 10000;
  while (Date.now() < end) {
    const png = await p.page.evaluate((n) => {
      const c = (window.rushShots || []).find((x) => x.name === n + '.png');
      return c ? Array.from(c.png) : null;
    }, name);
    if (png) {
      const file = path.join(out, `page${p.i}_${name}.png`);
      fs.writeFileSync(file, Buffer.from(png));
      // --settings RUSH_SHOT_FRAME=1: the frame's packed draw list too, page<i>_<name>.frame/frame.rdlf (tools/render/rhle_render, hle_gl_render)
      const rdlf = await p.page.evaluate((n) => {
        const c = (window.rushShots || []).find((x) => x.name === n + '.rdlf');
        return c ? Array.from(c.png) : null;
      }, name);
      if (rdlf) {
        const dir = path.join(out, `page${p.i}_${name}.frame`);
        fs.mkdirSync(dir, { recursive: true });
        fs.writeFileSync(path.join(dir, 'frame.rdlf'), Buffer.from(rdlf));
      }
      return file;
    }
    await sleep(100);
  }
  say(`page${p.i}: no capture ${name}`);
  return null;
}

/** Power-on to the ONLINE screen: START at the title, START on the next screen, then the MAIN MENU's row 5 (as
 * tools/playable/scripts/online/01_main_menu_online.txt presses it). No Controller Pak (RUSH_PAK=none): no profile screen. */
async function toOnline(p, lobbyToo = false) {
  await p.page.waitForFunction(() => window.rushOnline && window.rushOnline.phase === 'screens', null, { timeout: 120000 });
  const MAIN_MENU = 512;   // online_screens_where on the MAIN MENU: 512 + its selected row
  const end = Date.now() + 180000;
  while (Date.now() < end) {
    const w = (await state(p)).where;
    if (w >= 0 && w < 512 && (screenOf(w) === SC.ONLINE || (lobbyToo && screenOf(w) === SC.LOBBY))) return;
    if (w >= MAIN_MENU) {
      const row = w - MAIN_MENU;
      if (row === 5) { await press(p, 'KeyX'); await sleep(1500); continue; }
      await press(p, row < 5 ? 'ArrowDown' : 'ArrowUp');
      await sleep(150);
      continue;
    }
    await press(p, 'Enter');   // title, attract demo: START
    await sleep(1200);
  }
  throw new Error(`page${p.i}: the ONLINE screen was not reached`);
}

/** NAME: the game's name entry; A types the letter under the cursor, right, A, START. A busy page may miss a key: the whole entry is
 * tried again until the lobby has the new name. */
async function rename(p) {
  const before = (await state(p)).name;
  for (let attempt = 0; attempt < 3; attempt++) {
    await selectRow(p, SC.ONLINE, ONLINE_ROW.NAME);
    await act(p, 'KeyX', 'the name entry', (s) => s.where >= 256 && s.where < 512);
    await sleep(600);
    for (const key of ['KeyX', 'ArrowRight', 'KeyX']) { await press(p, key); await sleep(500); }
    await act(p, 'Enter', 'the name entry closing', (s) => s.where < 256);
    const end = Date.now() + 8000;
    while (Date.now() < end) {
      const s = await state(p);
      if (s.name !== before) { say(`page${p.i}: NAME ${before} -> ${s.name}`); return s.name; }
      await sleep(200);
    }
    say(`page${p.i}: the name is still ${before} (attempt ${attempt + 1}); again`);
  }
  throw new Error(`page${p.i}: NAME did not change`);
}

/** --random-names 1: every page's first name is its stored random name (CamelCase; the lobby shows it upper-cased), all different. */
async function checkRandomNames() {
  report.storedNames = [];
  for (const p of pages) {
    const stored = await p.page.evaluate(() => JSON.parse(localStorage.getItem('rush2049.leaderboards') || '{}').name ?? null);
    const shown = (await state(p)).name;
    if (!/^[A-Z][a-z]+[A-Z][a-z]+$/.test(stored || '') || stored.length > 12) throw new Error(`page${p.i}: the stored name ${stored} is not an adjective + animal`);
    if (shown !== stored.toUpperCase()) throw new Error(`page${p.i}: the ONLINE screen shows ${shown}, not ${stored.toUpperCase()}`);
    report.storedNames.push(stored);
  }
  if (new Set(report.names).size !== report.names.length) throw new Error(`the pages share a name: ${report.names.join(', ')}`);
  say(`random names: ${report.storedNames.join(', ')}`);
}

const report = { pages: N, delayMs: delay, jitterMs: jitter, loss, laps, track, car, ok: false, failures: [], glRenderers };

// the car select's D-right presses from its first car (car 2) to each car, with every car unlocked (Rush2049-Mac/Sources/GameCoreBridge/
// gcb.c sa_build: the ALL CARS order 2 3 0 1 7 4 5 6 8 9 10 11 12)
const CAR_RIGHTS_ALL_CARS = [2, 3, 0, 1, 5, 6, 7, 4, 8, 9, 10, 11, 12];
const LOBBY_ROW = { READY: 0, CAR: 1, SETTINGS: 2 };   // SETTINGS: the host's only

/** CHANGE CAR in the room lobby: the game's car select (it opens on the seat's car), D-right to `want`, A; the lobby must then show the
 * seat with that car. A busy page may miss a press: the pick is tried again from the car the seat then has (the list wraps). */
async function changeCar(p, want) {
  for (let attempt = 0; attempt < 3; attempt++) {
    await selectRow(p, SC.LOBBY, LOBBY_ROW.CAR);
    await act(p, 'KeyX', 'the car select', (s) => s.where === -1);
    await fieldsPass(p, await fieldOf(p), 120, 30000);   // the car select's set-up and fly-in
    const st = await state(p);
    const from = attempt === 0 ? 2 : st.lobby.room.seats[st.lobby.room.your_seat]?.car ?? 2;   // a fresh page's car select opens on car 2
    const rights = (CAR_RIGHTS_ALL_CARS[want] - CAR_RIGHTS_ALL_CARS[from] + 13) % 13;
    for (let k = 0; k < rights; k++) { await press(p, 'ArrowRight'); await fieldsPass(p, await fieldOf(p), 20); }
    await fieldsPass(p, await fieldOf(p), 30);
    await capture(p, `car_select_${attempt}`);
    await act(p, 'KeyX', 'back to the room lobby', (s) => screenOf(s.where) === SC.LOBBY, 4, 15000);
    const end = Date.now() + 8000;
    while (Date.now() < end) {
      const s = await state(p);
      const seat = s.lobby.room.seats[s.lobby.room.your_seat];
      if (seat && seat.car === want) { say(`page${p.i}: CHANGE CAR -> car ${want}`); return; }
      await sleep(200);
    }
    const s = await state(p);
    say(`page${p.i}: the seat has car ${s.lobby.room.seats[s.lobby.room.your_seat]?.car}, not ${want} (attempt ${attempt + 1}); again`);
  }
  throw new Error(`page${p.i}: CHANGE CAR to car ${want} did not happen`);
}

const CAR_ROW_TEAM = 10;   // frontend/fe10_carfns1.c fe_car_row_ok: the battle's TEAM row
/** --team-change: CHANGE CAR, down to TEAM, D-right until every team was shown (and one D-left), each press followed by fields run (the page
 * answers); A back to the room lobby. */
async function changeTeam(p, when) {
  await selectRow(p, SC.LOBBY, LOBBY_ROW.CAR);
  await act(p, 'KeyX', 'the car select', (s) => s.where === -1 && s.carRowKind >= 0, 4, 30000);
  await fieldsPass(p, await fieldOf(p), 120, 30000);   // the set-up and fly-in
  for (let k = 0; k < 20 && (await state(p)).carRowKind !== CAR_ROW_TEAM; k++) { await press(p, 'ArrowDown'); await fieldsPass(p, await fieldOf(p), 10); }
  if ((await state(p)).carRowKind !== CAR_ROW_TEAM) throw new Error(`page${p.i}: the car select has no TEAM row (row kind ${(await state(p)).carRowKind})`);
  const steps = [];
  const seen = new Set([(await state(p)).carTeam]);
  await capture(p, `team_${when}_${(await state(p)).carTeam}`);
  const step = async (key) => {
    const from = (await state(p)).carTeam;
    const field = await fieldOf(p);
    // a page whose thread is stuck in the car select answers no evaluate: give it 10 s
    await Promise.race([press(p, key), sleep(10000).then(() => { throw new Error(`page${p.i}: no answer after ${key} on the TEAM row (from team ${from}): the page hung`); })]);
    const end = Date.now() + 10000;
    let now = field;
    while (Date.now() < end && (now = await Promise.race([fieldOf(p), sleep(5000).then(() => -1)])) < field + 20) {
      if (now < 0) break;
      await sleep(50);
    }
    if (now < field + 20) throw new Error(`page${p.i}: the fields stopped after ${key} on the TEAM row (from team ${from}): the page hung`);
    const to = (await state(p)).carTeam;
    steps.push({ key, from, to });
    seen.add(to);
    if (to < 0 || to > 3) throw new Error(`page${p.i}: TEAM ${to} after ${key}`);
    if (to === from) throw new Error(`page${p.i}: ${key} left TEAM at ${from}`);
    await capture(p, `team_${when}_${to}`);
  };
  for (let k = 0; k < 12 && seen.size < 4; k++) await step('ArrowRight');
  await step('ArrowLeft');
  if (seen.size !== 4) throw new Error(`page${p.i}: the TEAM row showed teams ${[...seen].join(',')}, not all four`);
  await act(p, 'KeyX', 'back to the room lobby', (s) => screenOf(s.where) === SC.LOBBY && s.lobby.room.in_room, 4, 15000);
  (report.teamChanges ||= []).push({ page: p.i, when, steps, teams: [...seen].sort() });
  say(`page${p.i}: TEAM ${when}: ${steps.map((x) => `${x.from}->${x.to}`).join(' ')}; back in the room lobby`);
}

/** --team-pick: CHANGE CAR, down to TEAM, D-right until the TEAM row shows `want`, A back to the room lobby. */
async function pickTeam(p, want) {
  await selectRow(p, SC.LOBBY, LOBBY_ROW.CAR);
  await act(p, 'KeyX', 'the car select', (s) => s.where === -1 && s.carRowKind >= 0, 4, 30000);
  await fieldsPass(p, await fieldOf(p), 120, 30000);
  for (let k = 0; k < 20 && (await state(p)).carRowKind !== CAR_ROW_TEAM; k++) { await press(p, 'ArrowDown'); await fieldsPass(p, await fieldOf(p), 10); }
  for (let k = 0; k < 12 && (await state(p)).carTeam !== want; k++) { await press(p, 'ArrowRight'); await fieldsPass(p, await fieldOf(p), 10); }
  if ((await state(p)).carTeam !== want) throw new Error(`page${p.i}: the TEAM row shows ${(await state(p)).carTeam}, not ${want}`);
  await capture(p, `team_pick_${want}`);
  await act(p, 'KeyX', 'back to the room lobby', (s) => screenOf(s.where) === SC.LOBBY && s.lobby.room.in_room, 4, 15000);
  const end = Date.now() + 10000;
  for (;;) {
    const s = await state(p);
    if (s.lobby.room.seats[s.lobby.room.your_seat]?.team === want) break;
    if (Date.now() > end) throw new Error(`page${p.i}: the room has team ${s.lobby.room.seats[s.lobby.room.your_seat]?.team} for this player, not ${want}`);
    await sleep(200);
  }
  say(`page${p.i}: TEAM ${want} picked; the room has it`);
}

/** Mid-race memory of every live page: the renderer processes' resident sizes, and each page's JS heap (CDP) and Wasm memories. */
async function memoryProbe(live) {
  const perPage = await Promise.all(live.map(async (p) => {
    const heap = await p.cdp.send('Runtime.getHeapUsage').catch(() => null);
    const m = await p.page.evaluate(() => window.rushOnline.memory()).catch(() => null);
    const st = (await state(p).catch(() => null))?.last?.stats ?? {};
    const MB = (x) => (x === undefined || x === null ? null : Math.round(x / 1048576));
    return { page: p.i, jsHeapUsedMB: MB(heap?.usedSize), jsHeapTotalMB: MB(heap?.totalSize), jsHeapPreciseMB: MB(m?.jsHeapBytes),
             screensWasmMB: MB(m?.screensWasmBytes), matchWasmMB: MB(m?.matchWasmBytes), snapshotKeptMB: MB(st.snapshotBytesKept),
             snapshotSaves: st.snapshotSaves, snapshotSaveMs: st.snapshotSaveMs, snapshotRestores: st.snapshotRestores, snapshotRestoreMs: st.snapshotRestoreMs };
  }));
  let rendererRssMB = [];
  try {
    const ps = execFileSync('ps', ['-axo', 'pid=,rss=,command=']).toString().split('\n').filter((l) => /--type=renderer/.test(l) && l.includes(process.env.PLAYWRIGHT_BROWSERS_PATH));
    rendererRssMB = ps.map((l) => Math.round(Number(l.trim().split(/\s+/)[1]) / 1024)).filter((x) => x > 50);
  } catch { /* no ps */ }
  return { rendererRssMB, perPage };
}
try {
  await Promise.all(pages.map((p) => toOnline(p)));
  say('every page is on the ONLINE screen');
  report.names = [];
  // --rename 0: keep the first names (the NAME entry is the menu step a loaded machine most often misses)
  for (const p of pages) report.names.push(args.rename === '0' || randomNames ? (await state(p)).name : await rename(p));
  if (randomNames) await checkRandomNames();

  // page 0 creates the room: TRACK to `track`, LAPS down to `laps`, CREATE ROOM
  const host = pages[0];
  await selectRow(host, SC.ONLINE, ONLINE_ROW.CREATE);
  await act(host, 'KeyX', 'CREATE ROOM', (s) => screenOf(s.where) === SC.CREATE);
  if (mode !== 'race') {   // the screen opens on RACE; the room's settings show the mode it got (checked below)
    await selectRow(host, SC.CREATE, CREATE_ROW.MODE);
    // by the value the screen shows: a held key's repeat can step the mode past the one wanted (then the MINUTES row is off)
    await setByPresses(host, 'createMode', ROOM_MODES.indexOf(mode));
    if ((await state(host)).createMode !== ROOM_MODES.indexOf(mode)) throw new Error(`the CREATE ROOM screen shows mode ${(await state(host)).createMode}, not ${mode}`);
  }
  if (track !== null) {
    await selectRow(host, SC.CREATE, CREATE_ROW.TRACK);
    for (let k = 0; k < 12 && (await state(host)).createTrack !== track; k++) {
      await press(host, (await state(host)).createTrack > track ? 'ArrowLeft' : 'ArrowRight', 90);
      await sleep(500);
    }
    if ((await state(host)).createTrack !== track) throw new Error(`the CREATE ROOM screen shows track ${(await state(host)).createTrack}, not ${track}`);
  }
  if (maxPlayers !== null) {
    await selectRow(host, SC.CREATE, CREATE_ROW.MAX);
    await setByPresses(host, 'createMax', maxPlayers);
    if ((await state(host)).createMax !== maxPlayers) throw new Error(`the CREATE ROOM screen shows max players ${(await state(host)).createMax}, not ${maxPlayers}`);
  }
  if (mode === 'race') {
    await selectRow(host, SC.CREATE, CREATE_ROW.LAPS);
    await setByPresses(host, 'createLaps', laps);
  }
  if (teamPicks) {
    // TEAMS on; the rows the screen offers (CR_* as `where` reports them): a battle room has no CATCH UP (the drones' catch-up acts in races only)
    await selectRow(host, SC.CREATE, CREATE_ROW.TEAMS);
    await press(host, 'ArrowRight');
    const rows = new Set();
    for (let k = 0; k < 16; k++) { rows.add(rowOf((await state(host)).where)); await press(host, 'ArrowDown'); await sleep(120); }
    report.createRows = [...rows].sort((a, b) => a - b);
    if (rows.has(CREATE_ROW.CATCH_UP)) report.failures.push(`the battle room's CREATE ROOM screen offers CATCH UP (rows ${report.createRows.join(',')})`);
    if (!rows.has(CREATE_ROW.CREATE)) report.failures.push(`the battle room's CREATE ROOM screen has no CREATE ROOM row (rows ${report.createRows.join(',')})`);
    await selectRow(host, SC.CREATE, CREATE_ROW.CREATE);   // the list's foot on screen: AI FILL, AI LEVEL, then CREATE ROOM
    await sleep(800);
    report.createShot = await capture(host, 'create_battle');
  }
  if (minutes !== null && (mode === 'battle' || mode === 'stunt')) {   // from the screen's 3 (checked in the room's settings below)
    await selectRow(host, SC.CREATE, CREATE_ROW.MINUTES);
    await setByPresses(host, 'createMinutes', minutes);
  }
  await selectRow(host, SC.CREATE, CREATE_ROW.CREATE);
  const hs = await act(host, 'KeyX', 'the room lobby', (s) => screenOf(s.where) === SC.LOBBY && s.lobby.room.in_room, 4, 10000);
  say(`page0: room ${hs.lobby.room.name} (${hs.lobby.room.code}), track ${hs.lobby.room.settings.track}, laps ${hs.lobby.room.settings.laps}, ` +
      `max players ${hs.lobby.room.settings.max_seats ?? hs.lobby.room.settings.maxSeats}, AI fill ${hs.lobby.room.settings.ai_fill ?? hs.lobby.room.settings.aiFill}`);
  if (track !== null && hs.lobby.room.settings.track !== track) throw new Error(`the room has track ${hs.lobby.room.settings.track}, not ${track}`);
  if (hs.lobby.room.settings.mode !== ROOM_MODES.indexOf(mode)) throw new Error(`the room's mode is ${ROOM_MODES[hs.lobby.room.settings.mode]}, not ${mode}`);
  if (mode === 'race' && hs.lobby.room.settings.laps !== laps) throw new Error(`the room has ${hs.lobby.room.settings.laps} laps, not ${laps}`);
  if (maxPlayers !== null && (hs.lobby.room.settings.max_seats ?? hs.lobby.room.settings.maxSeats) !== maxPlayers) {
    throw new Error(`the room has max players ${hs.lobby.room.settings.max_seats ?? hs.lobby.room.settings.maxSeats}, not ${maxPlayers}`);
  }
  if (minutes !== null && hs.lobby.room.settings.minutes !== minutes) throw new Error(`the room has ${hs.lobby.room.settings.minutes} minutes, not ${minutes}`);
  if (carOf(host.i) !== null) await changeCar(host, carOf(host.i));
  if (teamChange) await changeTeam(host, 'host_before_join');
  if (teamPicks) {
    if (hs.lobby.room.settings.teams !== 1) throw new Error('the battle room has TEAMS off');
    if (hs.lobby.room.settings.catch_up !== 1) report.failures.push(`the battle room has CATCH UP ${hs.lobby.room.settings.catch_up}, not the default`);
    await pickTeam(host, teamPicks[0]);
  }
  await capture(host, 'lobby');

  // the others browse and join it, then READY
  async function joinAndReady(p) {
    if (joinHow === 'code') await joinByCode(p, hs.lobby.room.code);
    else if (joinHow === 'link') await joinByLink(p);
    else await joinFromBrowse(p);
    const joined = await waitFor(p, 'the room lobby', (s) => screenOf(s.where) === SC.LOBBY && s.lobby.room.in_room, 30000);
    if (joined.lobby.room.id !== hs.lobby.room.id) throw new Error(`page${p.i} joined room ${joined.lobby.room.name}, not page0's`);
    say(`page${p.i}: in the room lobby (${joinHow})`);
    await capture(p, `lobby_joined_${joinHow}`);
    if (carOf(p.i) !== null) await changeCar(p, carOf(p.i));
    if (teamChange) await changeTeam(p, 'guest_after_join');
    if (teamPicks) await pickTeam(p, teamPicks[Math.min(p.i, teamPicks.length - 1)]);
    if (joined.lobby.room.seats[joined.lobby.room.your_seat]?.ready !== 1) {   // a seat taken back may be ready already
      await selectRow(p, SC.LOBBY, LOBBY_ROW.READY);
      await act(p, 'KeyX', 'READY', (s) => s.lobby.room.seats[s.lobby.room.your_seat]?.ready === 1, 4, 15000);   // a press toggles: give a busy page time to show it
    }
    say(`page${p.i}: joined and ready (seat ${(await state(p)).lobby.room.your_seat})`);
  }
  /** JOIN BY CODE: the code typed on the game's letter grid (frontend/GetHighScoreName.c: nine cells a row, A-Z then 0-9), then START */
  async function joinByCode(p, code) {
    const GRID = 'ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789';
    await selectRow(p, SC.ONLINE, ONLINE_ROW.CODE);
    await act(p, 'KeyX', 'the code entry', (s) => s.where >= 256 && s.where < 512);
    await sleep(600);
    let cell = 0;
    for (const ch of code) {
      const target = GRID.indexOf(ch);
      if (target < 0) throw new Error(`room code ${code}: ${ch} is not on the letter grid`);
      for (let r = Math.floor(cell / 9); r < Math.floor(target / 9); r++) { await press(p, 'ArrowDown'); await sleep(120); }
      for (let r = Math.floor(cell / 9); r > Math.floor(target / 9); r--) { await press(p, 'ArrowUp'); await sleep(120); }
      cell = Math.floor(target / 9) * 9 + (cell % 9);
      while (cell % 9 < target % 9) { await press(p, 'ArrowRight'); cell++; await sleep(120); }
      while (cell % 9 > target % 9) { await press(p, 'ArrowLeft'); cell--; await sleep(120); }
      await press(p, 'KeyX');
      await sleep(300);
    }
    say(`page${p.i}: typed the room code ${code}`);
    await press(p, 'Enter');
  }
  /** The room link: page 0's "Copy invite", opened in a fresh browser context with no invite cookie (this page's own is closed). */
  async function joinByLink(p) {
    const link = await host.page.evaluate(() => window.rushOnline.copyInvite());
    if (!link) throw new Error('page0: Copy invite made no link');
    await capture(host, 'lobby_copy_invite');
    await host.page.screenshot({ path: path.join(out, 'page0_copy_invite_page.png') });
    const linkUrl = new URL(link);
    say(`page0: room link ${linkUrl.pathname}?${[...linkUrl.searchParams.keys()].join('&')} (room ${linkUrl.searchParams.get('room')})`);
    const fresh = await browser.newContext({ viewport: viewports[Math.min(p.i, viewports.length - 1)] });
    if ((await fresh.cookies(lobbyUrl)).length) throw new Error('the fresh context has cookies');
    const page = await fresh.newPage();
    page.on('console', (m) => { const t = m.text(); p.log.push(t); if (/\[online\]|error|failed/i.test(t)) console.log(`page${p.i}: ${t}`); });
    page.on('pageerror', (e) => { p.log.push('PAGEERROR ' + e.message); console.log(`page${p.i} error: ${e.message}`); });
    const pageUrl = new URL(p.page.url());
    pageUrl.searchParams.delete('invite');
    for (const [k, v] of linkUrl.searchParams) pageUrl.searchParams.set(k, v);
    await p.ctx.close();
    p.page = page; p.ctx = fresh; p.cdp = await fresh.newCDPSession(page);
    await page.goto(pageUrl.href);
    await checkInviteTaken(page, lobbyUrl, linkUrl.searchParams.get('invite'));
    if (page.url().includes('room=')) {
      await page.waitForFunction(() => !location.search.includes('room='), null, { timeout: 60000 });
    }
    // no key: the page boots to its title and the game takes itself to the room lobby once the join is done
    const opened = Date.now();
    const landed = await waitFor(p, 'the room lobby from the link, with no key pressed', (s) => s.phase === 'screens' &&
      screenOf(s.where) === SC.LOBBY && s.lobby.room.in_room, 180000);
    say(`page${p.i}: the link landed on the room lobby by itself, ${((Date.now() - opened) / 1000).toFixed(1)} s after the page opened (room ${landed.lobby.room.code})`);
    roomLinkUsed = linkUrl;
  }
  let roomLinkUsed = null;
  /** --link-only: a fresh page opens the room link with a code no room has; it must land on ONLINE with the reason, no key pressed */
  async function badCodeLink() {
    const i = N;
    const ctx = await browser.newContext({ viewport: viewports[0] });
    const page = await ctx.newPage();
    const log = [];
    page.on('console', (m) => { const t = m.text(); log.push(t); if (/\[online\]|error|failed/i.test(t)) console.log(`page${i}: ${t}`); });
    page.on('pageerror', (e) => { log.push('PAGEERROR ' + e.message); console.log(`page${i} error: ${e.message}`); });
    const p = { i, page, log, ctx, cdp: await ctx.newCDPSession(page) };
    const url = new URL(pages[1].page.url());
    url.searchParams.delete('invite');
    if (roomLinkUsed?.searchParams.get('invite')) url.searchParams.set('invite', roomLinkUsed.searchParams.get('invite'));
    url.searchParams.set('room', 'ZZZZZZ');
    if (url.searchParams.has('RUSH_ONLINE_NAME')) url.searchParams.set('RUSH_ONLINE_NAME', `P${i}`);
    await page.goto(url.href);
    const opened = Date.now();
    // window.rushOnline.lobby() reads the page's lobby host, made after rushOnline itself: wait for the screens phase first (as toOnline does)
    await page.waitForFunction(() => window.rushOnline && window.rushOnline.phase === 'screens', null, { timeout: 120000 });
    const s = await waitFor(p, 'ONLINE with the reason, with no key pressed', (x) => x.phase === 'screens' && screenOf(x.where) === SC.ONLINE &&
      x.lobby.status === 'NO ROOM WITH THAT CODE', 180000);
    say(`page${i}: the bad link landed on ONLINE by itself, ${((Date.now() - opened) / 1000).toFixed(1)} s after the page opened: "${s.lobby.status}"`);
    if (s.lobby.room.in_room) report.failures.push(`page${i}: in a room after a link with a bad code`);
    await sleep(1500);   // the screen draws the status
    report.badCodeLink = { status: s.lobby.status, where: s.where, shot: await capture(p, 'link_bad_code') };
    await page.screenshot({ path: path.join(out, `page${i}_link_bad_code_page.png`) });
    await ctx.close();
  }
  async function joinFromBrowse(p) {
    await enterBrowse(p);
    const listed = await waitFor(p, 'the room in the list', (s) => screenOf(s.where) === SC.BROWSE &&
      s.lobby.rooms.some((r) => r.id === hs.lobby.room.id), 30000);
    const index = listed.lobby.rooms.findIndex((r) => r.id === hs.lobby.room.id);   // the list may hold other rooms too
    for (let k = 0; k < index; k++) await press(p, 'ArrowDown');
    await act(p, 'KeyX', 'the room lobby', (s) => screenOf(s.where) === SC.LOBBY && s.lobby.room.in_room, 4, 10000);
  }
  /**
   * --spectate-page: page `sp` joins the room once page 0's race reaches spectateAt, takes WATCH RACE (the room lobby's first row,
   * selected), and watches: its frames of three cars, right switching to the next (keys go straight to the page: its screens' fields do not
   * run while the race has the screen).
   */
  async function watchFromLobby(sp) {
    await waitFor(host, 'the race', (s) => s.phase === 'racing', 120000);
    await waitFor(host, `tick ${spectateAt}`, (s) => s.last && s.last.ticks >= spectateAt, 300000);
    say(`page${sp.i}: joins the racing room at tick ${(await state(host)).last.ticks}`);
    await joinFromBrowse(sp);
    const lobbyNow = await waitFor(sp, 'the room lobby while it races', (s) => screenOf(s.where) === SC.LOBBY && s.lobby.room.in_room && s.lobby.room.phase === 1, 30000);
    const spec = { page: sp.i, joinedAtHostTick: (await state(host)).last.ticks, firstRow: rowOf(lobbyNow.where), failures: [] };
    report.spectate = spec;
    if (rowOf(lobbyNow.where) !== 0) report.failures.push(`page${sp.i}: the room lobby selected row ${rowOf(lobbyNow.where)}, not WATCH RACE (row 0)`);
    await sleep(1500);   // the screen draws the last poll
    spec.lobbyShot = await capture(sp, 'lobby_watch_row');
    const asked = Date.now();
    await act(sp, 'KeyX', 'WATCH RACE', (s) => s.phase !== 'screens' || s.matches > 0, 4, 10000);
    const on = await waitFor(sp, 'the race watched', (s) => s.phase === 'racing' && s.last && s.last.watching && s.last.watching.from >= 0 &&
      s.last.ticks > s.last.watching.from, 120000);
    spec.watchFrom = on.last.watching.from;
    spec.onScreenMs = Date.now() - asked;
    spec.hostTickThen = (await state(host)).last.ticks;
    say(`page${sp.i}: watching from tick ${spec.watchFrom}, ${spec.onScreenMs} ms after WATCH RACE (the host at tick ${spec.hostTickThen})`);
    spec.cars = [];
    for (let k = 0; k < 3; k++) {
      await sleep(2500);
      const shot = await capture(sp, `spectate_car${k}`);
      const w = (await state(sp)).last.watching?.watched ?? null;
      spec.cars.push({ shot, watched: w });
      say(`page${sp.i}: spectate shot ${k}: ${JSON.stringify(w)}`);
      if (k === 2) break;
      await sp.page.keyboard.down('ArrowRight');
      await sleep(300);
      await sp.page.keyboard.up('ArrowRight');
      const before = w ? w.car : -1;
      try {
        await waitFor(sp, 'another car watched', (s) => s.last?.watching?.watched && s.last.watching.watched.car !== before, 10000);
      } catch (e) {
        report.failures.push(`page${sp.i}: right did not switch the watched car (${e.message})`);
      }
    }
    const carsSeen = new Set(spec.cars.map((c) => c.watched?.car).filter((c) => c !== undefined && c !== null));
    if (carsSeen.size < 2) report.failures.push(`page${sp.i}: the spectator shots show ${carsSeen.size} car(s), not two or more`);
    if (spec.cars.some((c) => !c.watched || !c.watched.name)) report.failures.push(`page${sp.i}: a spectator shot without the watched car's name`);
  }
  for (const p of pages.slice(1)) if (p.i !== lateJoinPage && p.i !== spectatePage) await joinAndReady(p);
  if (linkOnly) {
    if (joinHow !== 'link') throw new Error('--link-only needs --join-how link');
    for (const p of pages.slice(1)) await p.page.screenshot({ path: path.join(out, `page${p.i}_lobby_joined_link_page.png`) });
    await badCodeLink();
    report.ok = report.failures.length === 0;
    report.seconds = Number(((Date.now() - t0) / 1000).toFixed(1));
    fs.writeFileSync(path.join(out, 'report.json'), JSON.stringify(report, null, 2));
    say(`${report.ok ? 'PASS' : 'FAIL'}: room link${report.failures.length ? ': ' + report.failures.join('; ') : ''}`);
    await browser.close();
    process.exit(report.ok ? 0 : 1);
  }
  const seatedAtStart = (lateJoinPage > 0 && lateJoinPage < N) || (spectatePage > 0 && spectatePage < N) ? N - 1 : N;
  await waitFor(host, 'everyone ready', (s) => s.lobby.room.humans === seatedAtStart &&
    s.lobby.room.seats.filter((x) => x.kind === 1 && !x.is_host).every((x) => x.ready === 1), 30000);
  if (rejoinPage > 0 && rejoinPage < pages.length) {
    // the tab reloads (its pagehide beacon may leave first) and the same browser joins again: one seat, never two
    const p = pages[rejoinPage];
    const before = (await state(host)).lobby.room.seats.filter((x) => x.kind === 1).map((x) => x.name);
    await p.page.reload();
    say(`page${p.i}: reloaded`);
    await toOnline(p);
    await joinAndReady(p);
    const humansOnEvery = async () => {
      for (const q of pages) {
        const room = (await state(q)).lobby.room;
        const names = room.seats.filter((x) => x.kind === 1).map((x) => x.name);
        if (room.humans !== N || names.length !== N || new Set(names).size !== N) return `page${q.i}: ${room.humans} humans (${names.join(', ')})`;
      }
      return null;
    };
    let wrong = 'not checked';
    for (const end = Date.now() + 10000; Date.now() < end && wrong; await sleep(500)) wrong = await humansOnEvery();   // a poll a second
    if (wrong) throw new Error(`after page${p.i} rejoined, the room lobby is wrong: ${wrong}`);
    await waitFor(host, 'everyone ready again', (s) =>
      s.lobby.room.seats.filter((x) => x.kind === 1 && !x.is_host).every((x) => x.ready === 1), 30000);
    await sleep(1500);   // the screen draws the last poll
    report.rejoin = {
      page: p.i,
      seatsBefore: before,
      seatsAfter: await Promise.all(pages.map(async (q) => (await state(q)).lobby.room.seats.filter((x) => x.kind === 1).map((x) => x.name))),
      shots: [await capture(host, 'lobby_rejoined'), await capture(p, 'lobby_rejoined')],
    };
    say(`page${p.i}: rejoined; every page's room lobby lists ${report.rejoin.seatsAfter[0].join(', ')} (${N} humans)`);
  }
  if (randomNames) {
    // every page's random name in the host's room lobby (its seat list), each once
    const seated = (await state(host)).lobby.room.seats.filter((x) => x.kind === 1).map((x) => x.name);
    for (const name of report.names)
      if (seated.filter((x) => x === name).length !== 1) throw new Error(`the room lobby lists ${seated.join(', ')}: not ${name} once`);
    await sleep(1500);   // the screen draws the last poll
    report.randomNamesShot = await capture(host, 'lobby_names');
    say(`page0: the room lobby lists ${seated.join(', ')}`);
  }
  if (settingsMode) {
    // ROOM SETTINGS from the host's row in the room lobby: MODE to settingsMode, SAVE SETTINGS
    const target = ROOM_MODES.indexOf(settingsMode);
    await selectRow(host, SC.LOBBY, LOBBY_ROW.SETTINGS);
    await sleep(800);
    await capture(host, 'lobby_settings_row');
    await act(host, 'KeyX', 'ROOM SETTINGS', (s) => screenOf(s.where) === SC.CREATE);
    await selectRow(host, SC.CREATE, CREATE_ROW.MODE);
    const from = (await state(host)).lobby.room.settings.mode;
    for (let k = 0; k < (target - from + ROOM_MODES.length) % ROOM_MODES.length; k++) {
      await press(host, 'ArrowRight', 90);
      await sleep(500);
    }
    await sleep(800);
    await capture(host, 'room_settings_mode');
    await selectRow(host, SC.CREATE, CREATE_ROW.CREATE);
    await act(host, 'KeyX', 'SAVE SETTINGS', (s) => screenOf(s.where) === SC.LOBBY && s.lobby.room.settings.mode === target, 4, 10000);
    for (const p of pages.filter((q) => q.i !== lateJoinPage)) {
      const s = await waitFor(p, `the room's mode ${settingsMode}`, (x) => x.lobby.room.settings.mode === target, 15000);
      say(`page${p.i}: the room lobby shows mode ${ROOM_MODES[s.lobby.room.settings.mode]}, track ${s.lobby.room.settings.track}`);
    }
    report.settingsMode = { mode: settingsMode, track: (await state(host)).lobby.room.settings.track };
    for (const p of pages.slice(1).filter((q) => q.i !== lateJoinPage)) {   // new settings: every player confirms again
      await selectRow(p, SC.LOBBY, LOBBY_ROW.READY);
      await act(p, 'KeyX', 'READY', (s) => s.lobby.room.seats[s.lobby.room.your_seat]?.ready === 1, 4, 15000);
    }
    await waitFor(host, 'everyone ready after the settings', (s) =>
      s.lobby.room.seats.filter((x) => x.kind === 1 && !x.is_host).every((x) => x.ready === 1), 30000);
  }
  if (lateJoinPage > 0 && lateJoinPage < N) {
    // page 0 races first, alone; page I joins while that race runs
    const late = pages[lateJoinPage];
    await selectRow(host, SC.LOBBY, 0);
    await act(host, 'KeyX', 'START RACE', (s) => s.lobby.match.valid === 1, 4, 8000);
    await waitFor(host, 'the first race', (s) => s.phase === 'racing', 120000);
    await waitFor(host, 'tick 600 of the first race', (s) => s.last && s.last.ticks >= 600, 300000);
    say('page0: racing alone; page' + late.i + ' joins now');
    await joinFromBrowse(late);
    const joined = await waitFor(late, 'the room lobby', (s) => screenOf(s.where) === SC.LOBBY && s.lobby.room.in_room, 30000);
    const r = joined.lobby.room;
    const lateReport = { page: late.i, phase: r.phase, matchValid: joined.lobby.match.valid, seat: r.your_seat, raceSeats: r.race_seats, raceMs: r.race_ms };
    if (r.phase !== 1) report.failures.push(`page${late.i}: joined a room that is not racing (phase ${r.phase})`);
    if (joined.lobby.match.valid) report.failures.push(`page${late.i}: joined mid-race but holds the running match`);
    if ((r.race_seats >> r.your_seat) & 1) report.failures.push(`page${late.i}: its seat ${r.your_seat} is listed as racing`);
    if (!((r.race_seats >> (await state(host)).lobby.room.your_seat) & 1)) report.failures.push('page0: its seat is not listed as racing');
    // START RACE / READY is off: Up and Down never select it, A on the rows they reach posts nothing to the lobby
    const requests = [];
    const onRequest = (q) => { if (q.method() !== 'GET' && q.url().startsWith(lobbyUrl) && !/heartbeat|signal|netstats/.test(q.url())) requests.push(`${q.method()} ${new URL(q.url()).pathname}`); };
    late.page.on('request', onRequest);
    const rowsSeen = new Set();
    for (const key of ['ArrowUp', 'ArrowUp', 'ArrowDown', 'ArrowDown', 'ArrowDown', 'ArrowUp']) {
      await press(late, key);
      await sleep(250);
      rowsSeen.add(rowOf((await state(late)).where));
    }
    // the rows: WATCH RACE (0, the late joiner's: web/online spectator), READY (1, off), CHANGE CAR, LEAVE ROOM
    if (rowsSeen.has(1)) report.failures.push(`page${late.i}: the cursor reached START RACE / READY while the room races`);
    await sleep(1500);   // the screen draws the last poll
    lateReport.shot = await capture(late, 'lobby_race_in_progress');
    await late.page.screenshot({ path: path.join(out, `page${late.i}_lobby_race_in_progress_page.png`) });
    await sleep(2000);
    late.page.off('request', onRequest);
    lateReport.rowsSeen = [...rowsSeen];
    lateReport.lobbyRequests = requests;
    if (requests.length) report.failures.push(`page${late.i}: lobby requests while the room raced: ${requests.join(', ')}`);
    const host1 = await state(host);
    if (!host1.last || host1.last.ticks <= 600 || host1.phase !== 'racing') report.failures.push(`page0: not racing on after page${late.i} joined (${host1.phase})`);
    say(`page${late.i}: in the room lobby during the race: seat ${r.your_seat}, race seats 0x${r.race_seats.toString(16)}, race ${Math.round(r.race_ms / 1000)} s in, rows ${lateReport.rowsSeen.join(',')}, requests ${requests.length}`);
    report.lateJoin = lateReport;
    // page 0's race ends; both in the room lobby; page I READY, then the race both run
    await waitFor(host, 'the first race\'s results', (s) => s.phase === 'screens' && s.matches > 0, timeoutS * 1000);
    await waitFor(host, 'ONLINE RESULTS', (s) => screenOf(s.where) === SC.RESULTS, 30000);
    lateReport.firstRace = (await state(host)).last.results;
    await act(host, 'Escape', 'the room lobby after the first race', (s) => screenOf(s.where) === SC.LOBBY, 4, 10000);
    await waitFor(late, 'the room back in its lobby', (s) => s.lobby.room.phase === 0, 30000);
    await sleep(1500);
    await capture(late, 'lobby_after_first_race');
    await selectRow(late, SC.LOBBY, LOBBY_ROW.READY);
    await act(late, 'KeyX', 'READY', (s) => s.lobby.room.seats[s.lobby.room.your_seat]?.ready === 1, 4, 15000);
    await waitFor(host, 'page' + late.i + ' ready', (s) => s.lobby.room.humans === N &&
      s.lobby.room.seats.filter((x) => x.kind === 1 && !x.is_host).every((x) => x.ready === 1), 30000);
    for (const p of pages) p.matchesBefore = (await state(p)).matches;
    say(`page${late.i}: ready for the next race`);
  }
  if (teamPicks) {
    // every page's room lobby shows every player's pick (the seat list's swatch draws online_battle_team: the pick, with TEAMS on)
    const want = pages.map((p) => teamPicks[Math.min(p.i, teamPicks.length - 1)]);
    const end = Date.now() + 15000;
    let seen = null;
    for (;;) {
      seen = await Promise.all(pages.map(async (q) => {
        const room = (await state(q)).lobby.room;
        return pages.map((p) => room.seats.find((x) => x.kind === 1 && x.name === report.names[p.i])?.team);
      }));
      if (seen.every((row) => row.every((t, k) => t === want[k])) || Date.now() > end) break;
      await sleep(500);
    }
    report.lobbyTeams = seen;
    if (!seen.every((row) => row.every((t, k) => t === want[k]))) report.failures.push(`the room lobbies show teams ${JSON.stringify(seen)}, not ${want.join(',')} on every page`);
    await sleep(1500);   // the screens draw the last poll
    for (const p of pages) await capture(p, 'lobby_teams');
    say(`every page's room lobby shows the teams ${want.join(',')}`);
  }
  if (teamChange) {
    await changeTeam(host, 'host_after_join');
    await waitFor(host, 'everyone still ready', (s) => s.lobby.room.humans === seatedAtStart &&
      s.lobby.room.seats.filter((x) => x.kind === 1 && !x.is_host).every((x) => x.ready === 1), 30000);
  }
  await selectRow(host, SC.LOBBY, 0);
  await act(host, 'KeyX', 'START RACE', (s) => s.lobby.match.valid === 1, 4, 8000);
  say('page0: START RACE');
  if (spectatePage > 0 && spectatePage < N) await watchFromLobby(pages[spectatePage]);
  if (countdownKeys) {
    // the countdown: the lobby's keys on every page do nothing (no leave, no ready change, no settings, no seat pick)
    const before = await Promise.all(pages.map((p) => waitFor(p, 'the match request', (s) => s.lobby.match.valid === 1, 8000)));
    await Promise.all(pages.map((p) => capture(p, 'countdown')));
    await Promise.all(pages.map(async (p) => {
      for (const key of ['ArrowDown', 'KeyX', 'ArrowDown', 'KeyX', 'KeyR', 'KeyZ', 'Escape']) {
        const s = await state(p);
        if (s.phase !== 'screens' || !s.lobby.match.valid) break;
        await press(p, key);
      }
    }));
    for (const [k, p] of pages.entries()) {
      const s = await state(p);
      if (s.phase === 'screens' && screenOf(s.where) !== SC.LOBBY) report.failures.push(`page${p.i}: left the room lobby during the countdown (where ${s.where})`);
      if (!s.lobby.room.in_room) report.failures.push(`page${p.i}: not in the room after the countdown keys`);
      if (s.lobby.match.match_id !== before[k].lobby.match.match_id) report.failures.push(`page${p.i}: the match changed during the countdown`);
    }
    const hostNow = await state(host);
    if (hostNow.lobby.room.humans !== N) report.failures.push(`the room has ${hostNow.lobby.room.humans} players after the countdown keys, not ${N}`);
    say('the countdown: the lobby keys were pressed on every page, nothing acted');
  }

  // --chrome-trace S: a Chromium trace of every page and worker (GC, tasks, frames) from here (the race's start) for S s (<out>/chrome_trace.json)
  // --chrome-trace-cats A,B,..: the trace's categories instead (web/test/perf_gate.mjs: toplevel,devtools.timeline,gpu,v8.gc)
  if (args['chrome-trace']) {
    const cats = args['chrome-trace-cats'] ? String(args['chrome-trace-cats']).split(',')
      : ['devtools.timeline', 'disabled-by-default-devtools.timeline', 'disabled-by-default-devtools.timeline.frame', 'v8.gc',
         'disabled-by-default-v8.gc', 'blink.user_timing', 'gpu', 'viz', 'cc'];
    await browser.startTracing(undefined, { path: path.join(out, 'chrome_trace.json'), categories: cats });
    chromeTraceDone = new Promise((resolve) => setTimeout(() => browser.stopTracing().then(() => say('chrome trace written'))
      .catch((e) => say(`chrome trace: ${e.message || e}`)).finally(resolve), 1000 * Number(args['chrome-trace'])));
  }
  await Promise.all(pages.map((p) => waitFor(p, 'the race', (s) => s.phase === 'racing', raceWaitS * 1000)));
  say('every page is racing');
  // the race's start on each page's timeline (a user-timing mark: the Chromium trace's race window starts there)
  if (args['chrome-trace']) await Promise.all(pages.map((p) => p.page.evaluate(() => performance.mark('rush-race')).catch(() => {})));
  // --heap-usage S: each page's JS heap and ArrayBuffer backing stores (CDP Runtime.getHeapUsage) every 100 ms for S s of racing
  // and the ArrayBuffer bytes it kept from its workers' messages so far (<out>/heap_usage.json: [ms, page, usedSize, kept bytes];
  // web/test/perf_gate.mjs: the heap's rises plus the kept bytes' growth a second)
  if (args['heap-usage']) {
    const samples = [];
    const t0Heap = Date.now();
    const heapTimer = setInterval(() => {
      if (Date.now() - t0Heap > 1000 * Number(args['heap-usage'])) {
        clearInterval(heapTimer);
        fs.writeFileSync(path.join(out, 'heap_usage.json'), JSON.stringify(samples));
        return;
      }
      for (const p of pages)
        Promise.all([p.cdp.send('Runtime.getHeapUsage'), p.page.evaluate(() => window.__rushChurn ?? null)])
          .then(([h, c]) => samples.push([Date.now() - t0Heap, p.i, h.usedSize, c ? c.received - c.returned : null])).catch(() => {});
    }, 100);
  }
  if (teamPicks) {
    // the match request every page started from carries the picks, the same on every page
    const want = pages.map((p) => teamPicks[Math.min(p.i, teamPicks.length - 1)]);
    report.matchTeams = await Promise.all(pages.map(async (q) => {
      const m = (await state(q)).lobby.match;
      return pages.map((p) => m.seats.find((x) => x.kind === 1 && x.name === report.names[p.i])?.team);
    }));
    for (const [k, row] of report.matchTeams.entries())
      if (!row.every((t, j) => t === want[j])) report.failures.push(`page${k}: the match request has teams ${row.join(',')}, not ${want.join(',')}`);
  }
  // the race's own end screen, drawn while the page lingers after the end (phase 'finishing', LINGER_MS): page<i>_race_end.png
  // the page asks for the captures itself, on its first frame past the end and 1.5 s later (a loaded test machine's state polls come late)
  await Promise.all(pages.filter((p) => !p.closed).map((p) => p.page.evaluate(() => {
    const watch = () => {
      if (window.rushOnline.phase !== 'finishing') { requestAnimationFrame(watch); return; }
      window.rushOnline.captureNext('race_end');
      setTimeout(() => window.rushOnline.captureNext('race_end_later'), 1500);
    };
    requestAnimationFrame(watch);
  })));
  const raceEnd = Promise.all(pages.filter((p) => !p.closed).map(async (p) => {
    await waitFor(p, 'the race end', (s) => s.phase !== 'racing' && s.phase !== 'starting', timeoutS * 1000);
    await capture(p, 'race_end', true);
    await capture(p, 'race_end_later', true);
  })).catch((e) => say(`no race end capture: ${e.message || e}`));
  if (resizeMidRace) {
    // the screens' canvas is resized while the race has the screen (as a window resize or the frame governor's density step does)
    setTimeout(() => {
      for (const p of pages) p.page.setViewportSize({ width: resizeMidRace[0], height: resizeMidRace[1] }).catch(() => {});
      say(`every page's window is now ${resizeMidRace.join('x')} (mid-race)`);
    }, 5000);
  }
  // --profile-start 1: the CPU profiles of the race's first seconds (page<i>_start.cpuprofile), alongside the start timeline
  const startProfile = args['profile-start'] ? profilePages('_start') : null;
  // the race start's timeline: every 500 ms for 40 s, each page's simulated and canonical tick, frames drawn and step / draw time
  // (report.startTimeline; the longest wait for a new canonical tick in it is printed)
  const startTimeline = [];
  report.startTimeline = startTimeline;
  const t0Timeline = Date.now();
  const timelineSampler = setInterval(async () => {
    if (Date.now() - t0Timeline > 40000) { clearInterval(timelineSampler); return; }
    const row = { ms: Date.now() - t0Timeline, pages: [] };
    for (const p of pages.filter((x) => !x.closed)) {
      const st = await state(p).catch(() => null);
      const m = st && st.last;
      row.pages.push(m ? { tick: m.ticks, canonical: m.stats.canonicalTick, frames: m.frames, stepMs: Math.round(m.stats.stepMs),
                           drawMs: Math.round(m.stats.drawMs), stalls: m.stats.stalls } : null);
    }
    startTimeline.push(row);
  }, 500);
  report.beginMs = [];
  if (closePage >= 0 && closePage < pages.length) {
    const victim = pages[closePage];
    const at = await waitFor(victim, `tick ${closeAt}`, (s) => s.last && s.last.ticks >= closeAt, 300000);
    victim.seat = at.last.seat;
    report.closedAtMs = Date.now();
    await victim.ctx.close();
    victim.closed = true;
    say(`page${closePage}: tab closed at tick ${at.last.ticks} (seat ${victim.seat}${at.last.hostSeat === victim.seat ? ', the host' : ''})`);
  }
  if (cutPage >= 0 && cutPage < pages.length) {
    const victim = pages[cutPage];
    const at = await waitFor(victim, `tick ${cutAt}`, (s) => s.last && s.last.ticks >= cutAt, 300000);
    victim.seat = at.last.seat;
    report.cutAtMs = Date.now();
    await victim.ctx.setOffline(true);
    await victim.page.evaluate(() => window.rushOnline.cutNetwork());
    say(`page${cutPage}: network cut at tick ${at.last.ticks} (seat ${victim.seat}${at.last.hostSeat === victim.seat ? ', the host' : ''})`);
    const lost = await waitFor(victim, 'the "connection lost" notice', (s) => s.last && s.last.connectionLost && s.last.connectionLost.shown, 30000);
    await victim.page.screenshot({ path: path.join(out, `page${cutPage}_connection_lost.png`) });
    say(`page${cutPage}: "connection lost" shown ${Date.now() - report.cutAtMs} ms after the cut, at tick ${lost.last.ticks}`);
    await sleep(16000);
    await victim.page.screenshot({ path: path.join(out, `page${cutPage}_leave.png`) });
    await victim.page.keyboard.press('Escape');
    const back = await waitFor(victim, 'the ONLINE screens after Escape', (s) => s.phase === 'screens', 30000);
    report.cutPage = { page: cutPage, seat: victim.seat, atTick: at.last.ticks, noticeAfterMs: lost ? Date.now() - report.cutAtMs : null,
                       left: back.last?.connectionLost?.left ?? null, where: back.where };
    if (!report.cutPage.left) report.failures.push(`page${cutPage}: back on the screens without leaving through the notice`);
    say(`page${cutPage}: back on the ONLINE screens (where ${back.where}) after Escape`);
    await victim.page.screenshot({ path: path.join(out, `page${cutPage}_screens.png`) });
    victim.closed = true;
  }
  if (linkCutPage >= 0 && linkCutPage < pages.length) {
    const victim = pages[linkCutPage];
    const at = await waitFor(victim, `tick ${linkCutAt}`, (s) => s.last && s.last.ticks >= linkCutAt, 300000);
    await victim.page.evaluate(() => window.rushOnline.cutNetwork(true));
    say(`page${linkCutPage}: link cut for ${linkCutMs} ms at tick ${at.last.ticks} (seat ${at.last.seat}${at.last.hostSeat === at.last.seat ? ', the host' : ''})`);
    await sleep(linkCutMs);
    await victim.page.evaluate(() => window.rushOnline.cutNetwork(false));
    say(`page${linkCutPage}: link back`);
  }
  if (stallPage >= 0 && stallPage < pages.length) for (const stallTick of stallAts) {
    const victim = pages[stallPage];
    const at = await waitFor(victim, `tick ${stallTick}`, (s) => s.last && s.last.ticks >= stallTick, 300000);
    say(`page${stallPage}: main thread held for ${stallMs} ms at tick ${at.last.ticks} (seat ${at.last.seat}${at.last.hostSeat === at.last.seat ? ', the host' : ''})`);
    report.stalledAtMs = Date.now();
    await victim.page.evaluate((ms) => { const end = Date.now() + ms; while (Date.now() < end); }, stallMs);
    say(`page${stallPage}: running again`);
  }
  // --keys-page I --keys-at T --keys K1,K2,..: page I presses those keys one after another once it reaches tick T (`wait<ms>` waits
  // instead). After each step every page is screenshotted (<out>/keys<k>_page<i>.png, the DOM over the canvas) and its phase,
  // tick and screen position are recorded (report.keySteps): what a key such as START (Enter) does to the race on every page.
  if (keysPage >= 0 && keysPage < pages.length) {
    const p = pages[keysPage];
    await waitFor(p, `tick ${keysAt}`, (s) => s.last && s.last.ticks >= keysAt, 300000);
    report.keySteps = [];
    const snapshot = async (k, key) => {
      const row = { step: k, key, pages: [] };
      for (const q of pages.filter((x) => !x.closed)) {
        const s = await state(q).catch(() => null);
        row.pages.push({ page: q.i, phase: s?.phase, where: s?.where, tick: s?.last?.ticks, canonical: s?.last?.stats?.canonicalTick,
                         menu: await q.page.evaluate(() => window.rushOnline.raceMenu?.() ?? null).catch(() => null) });
        await q.page.screenshot({ path: path.join(out, `keys${k}_page${q.i}.png`) }).catch(() => {});
      }
      report.keySteps.push(row);
      say(`keys step ${k} (${key}): ${row.pages.map((x) => `page${x.page} ${x.phase} tick ${x.tick} where ${x.where}${x.menu ? ' menu ' + JSON.stringify(x.menu) : ''}`).join(' | ')}`);
    };
    await snapshot(0, 'before');
    let k = 1;
    for (const key of keyList) {
      if (key.startsWith('wait')) await sleep(Number(key.slice(4)));
      else if (key.startsWith('hold')) {   // hold<ms>:<Key>[+<Key>..]: the keys held together for that long (a parked page driving)
        const [ms, combo] = key.slice(4).split(':');
        pageInRace.add(p.i);
        const keys = combo.split('+');
        for (const kk of keys) await p.page.keyboard.down(kk);
        await sleep(Number(ms));
        // what the race's pad read while they were held (local-pad.ts padTrace: packInput words, counted)
        const pads = await p.page.evaluate(() => window.rushControls?.racePads().slice(-60) ?? []).catch(() => []);
        const counts = {};
        for (const w of pads) counts[w] = (counts[w] || 0) + 1;
        (report.holdPads ||= []).push({ key, counts });
        say(`page${p.i}: ${key}: the race's pad read ${JSON.stringify(counts)} (last 60 reads)`);
        for (const kk of keys.reverse()) await p.page.keyboard.up(kk);
        await sleep(500);
      }
      else {
        await p.page.keyboard.down(key);
        await sleep(250);
        await p.page.keyboard.up(key);
        await sleep(1500);
      }
      await snapshot(k++, key);
    }
    // the race goes on everywhere while a race menu is open: every page racing, every page's tick past the step before's
    for (let j = 1; j < report.keySteps.length; j++) {
      const before = report.keySteps[j - 1], now = report.keySteps[j];
      if (!now.pages.some((x) => x.menu?.open)) continue;
      for (const x of now.pages) {
        const was = before.pages.find((y) => y.page === x.page);
        if (x.phase !== 'racing' || !(x.tick > (was?.tick ?? Infinity)))
          report.failures.push(`keys step ${j}: page${x.page} ${x.phase} at tick ${x.tick} (was ${was?.tick}) with a race menu open`);
      }
    }
    // LEAVE RACE: the page is back on the ONLINE screens (its room lobby, or the ONLINE menu with the room gone) while the race goes
    // on for the others; its seat is checked as a closed page's is (a drone took it over, the results list it as DNF)
    const after = await state(p);
    if (after.phase === 'screens' && after.last?.leftRace) {
      p.seat = after.last.seat;
      p.leftLog = after.last;
      p.closed = true;
      const room = after.lobby.room;
      report.leftPage = { page: p.i, seat: p.seat, atTick: after.last.ticks, where: after.where, screen: screenOf(after.where), inRoom: room.in_room,
                          status: after.lobby.status };
      fs.writeFileSync(path.join(out, `page${p.i}.log`), p.log.join('\n') + '\n');
      say(`page${p.i}: left the race at tick ${after.last.ticks} (seat ${p.seat}); now on screen ${screenOf(after.where)}, in room ${room.in_room}, "${after.lobby.status}"`);
      if (![SC.LOBBY, SC.ONLINE].includes(screenOf(after.where))) report.failures.push(`page${p.i}: after LEAVE RACE on screen ${screenOf(after.where)}, not the room lobby or ONLINE`);
    }
  }
  const live = pages.filter((p) => !p.closed);
  // mid-race frames: at tick 900 (page<i>_race.png), and at every tick of --race-shots T1,T2,.. (page<i>_race_<T>.png), in tick order
  const shotTicks = args['race-shots'] ? String(args['race-shots']).split(',').map(Number).sort((a, b) => a - b) : [];
  const raceShot = async (p, t, name) => {
    await waitFor(p, `tick ${t}`, (s) => s.last && s.last.ticks >= t, 600000);
    await capture(p, name);
    const car = await p.page.evaluate((n) => window.rushOnline.shotCar(n), name).catch(() => null);
    (report.raceShotCars ||= []).push({ page: p.i, shot: t, car });
    say(`page${p.i} shot ${t}: ${JSON.stringify(car)}`);
  };
  for (const t of shotTicks.filter((t) => t < 900)) await Promise.all(live.map((p) => raceShot(p, t, `race_${t}`)));
  await Promise.all(live.map((p) => raceShot(p, 900, 'race')));
  for (const t of shotTicks.filter((t) => t >= 900)) await Promise.all(live.map((p) => raceShot(p, t, `race_${t}`)));
  // the other players' names over their cars (game/render/name_tags.h) in those frames: per page, the shots with a tag and the tags
  report.nameTags = live.map((p) => {
    const shots = (report.raceShotCars || []).filter((s) => s.page === p.i && s.car && s.car.nameTags && s.car.nameTags.length);
    return { page: p.i, shotsWithTags: shots.length, tags: shots.map((s) => ({ shot: s.shot, tags: s.car.nameTags })) };
  });
  say(`name tags: ${report.nameTags.map((n) => `page${n.page} ${n.shotsWithTags} shots`).join(', ')}`);
  // --burst T:N[,T:N]: N consecutive frames from tick T on every page (page<i>_burst_<T>_<k>.png), with every car's body state when
  // the page sets RUSH_CAR_PROBE (page<i>_burst_<T>.json)
  for (const spec of String(args.burst || '').split(',').filter(Boolean)) {
    const [t, n] = spec.split(':').map(Number);
    await Promise.all(live.map(async (p) => {
      await waitFor(p, `tick ${t}`, (s) => s.last && s.last.ticks >= t, 600000);
      const names = Array.from({ length: n }, (_, k) => `burst_${t}_${k}`);
      await p.page.evaluate((list) => list.forEach((x) => window.rushOnline.captureNext(x)), names);
      const bodies = [];
      for (const name of names) {
        await capture(p, name, true);
        bodies.push({ name, car: await p.page.evaluate((x) => window.rushOnline.shotCar(x), name).catch(() => null),
                      bodies: await p.page.evaluate((x) => window.rushOnline.shotBodies && window.rushOnline.shotBodies(x), name).catch(() => null) });
      }
      fs.writeFileSync(path.join(out, `page${p.i}_burst_${t}.json`), JSON.stringify(bodies));
    }));
  }
  say('mid-race frames captured');
  if (sound) {
    report.midRaceSound = await Promise.all(live.map(async (p) => ({ page: p.i, ...(await loudest(p.page, 3000)) })));
    say(`mid-race sound: ${JSON.stringify(report.midRaceSound)}`);
    for (const r of report.midRaceSound)
      if (r.state !== 'running' || !(r.maxRms > 0.005)) report.failures.push(`page${r.page}: silent mid-race (${r.state}, RMS ${r.maxRms})`);
  }
  report.midRaceMemory = await memoryProbe(live);
  say(`mid-race memory: ${JSON.stringify(report.midRaceMemory)}`);
  // --profile 1: each page's CPU profile for --profile-s seconds (default 8) mid-race (profilePages)
  await startProfile;
  if (args.profile) await profilePages('');
  // RUSH_DESYNC_PROBE=1: the states the pages' workers took at the first desync verdicts' ticks, compared here as they come (compareProbes)
  const probeTimer = probeOn ? setInterval(async () => {
    if (probeBusy) return;
    probeBusy = true;
    try { await compareProbes(false); } catch (e) { say(`desync probe: ${e.message || e}`); } finally { probeBusy = false; }
  }, 3000) : null;
  // the end, then ONLINE RESULTS (a progress line every 30 s)
  const progress = setInterval(async () => {
    const lines = [];
    for (const p of pages.filter((x) => !x.closed)) {
      const s = await state(p).catch(() => null);
      const m = s && s.last;
      lines.push(m ? `page${p.i} ${s.phase} tick ${m.ticks} canonical ${m.stats.canonicalTick} rollbacks ${m.rollbacks} frames ${m.frames} stalls ${m.stats.stalls} step ${Math.round(m.stats.stepMs)} ms (max ${Math.round(m.stats.stepMsMax)}, ${m.stats.ticksPerStepMax} ticks) draw ${Math.round(m.stats.drawMs)} ms, frame work p50/p95/p99 ${m.stats.frameWorkP50}/${m.stats.frameWorkP95}/${m.stats.frameWorkP99} ms, frames recorded ${m.stats.framesRecorded} skipped ${m.stats.framesSkipped}` : `page${p.i} ${s ? s.phase : 'gone'}`);
    }
    say(lines.join(' | '));
    // every instance's heap zones through the race (report.zoneSamples): MB of each zone's top above its base, live and peak bytes
    const zoneRow = { s: Math.round((Date.now() - t0Timeline) / 1000), pages: [] };
    for (const p of pages.filter((x) => !x.closed)) {
      const m = await p.page.evaluate(() => window.rushOnline.memory()).catch(() => null);
      const MB = (x) => Math.round(x / 1048576 * 10) / 10;
      const zones = {};
      for (const [k, v] of Object.entries(m?.zones ?? {})) zones[k] = { top: MB(v[1] - v[0]), live: MB(v[3]), peak: MB(v[4]) };
      zoneRow.pages.push(zones);
    }
    (report.zoneSamples ||= []).push(zoneRow);
    say('zones (MB top/live/peak): ' + zoneRow.pages.map((z, i) => `page${i} ` + Object.entries(z).map(([k, v]) => `${k} ${v.top}/${v.live}/${v.peak}`).join(' ')).join(' | '));
    try {   // the renderers' resident memory through the race (the peak is in the report)
      const ps = execFileSync('ps', ['-axo', 'rss=,command=']).toString().split('\n').filter((l) => /--type=renderer/.test(l) && l.includes(process.env.PLAYWRIGHT_BROWSERS_PATH));
      const rss = ps.map((l) => Math.round(Number(l.trim().split(/\s+/)[0]) / 1024)).filter((x) => x > 50).sort((x, y) => y - x);
      (report.rssSamplesMB ||= []).push(rss);
      report.peakRendererRssMB = Math.max(report.peakRendererRssMB || 0, ...rss);
      say(`renderer RSS MB: ${rss.join(' ')}`);
    } catch { /* no ps */ }
  }, 30000);
  if (raceSeconds > 0) {
    // --race-seconds S: the hashes are compared after S s of racing, the race still on (a battle the drone pilots never win by points)
    await sleep(raceSeconds * 1000);
    clearInterval(progress);
    if (probeTimer) { clearInterval(probeTimer); while (probeBusy) await sleep(200); await compareProbes(true); }
    say(`${raceSeconds} s of racing: the hashes so far are compared (no results awaited)`);
  } else {
    try {
      await Promise.all(live.map((p) => waitFor(p, 'the results', (s) => s.phase === 'screens' && s.matches > (p.matchesBefore || 0), timeoutS * 1000)));
      await raceEnd;
    } finally {
      clearInterval(progress);
      if (probeTimer) clearInterval(probeTimer);
    }
    await Promise.all(live.map((p) => waitFor(p, 'ONLINE RESULTS', (s) => screenOf(s.where) === SC.RESULTS, 30000)));
    await sleep(1500);
    for (const p of live) {
      await capture(p, 'results');
      if (lobbyAfter) await p.page.screenshot({ path: path.join(out, `page${p.i}_results_page.png`) });
    }
    say('every page is on ONLINE RESULTS');
    if (spectatePage > 0 && spectatePage < N) {
      // the spectator after the race: the room lobby, seated (its seat), the room back in its lobby; READY for the next race runs
      const sp = pages[spectatePage];
      await act(sp, 'Escape', 'the room lobby after the results', (s) => screenOf(s.where) === SC.LOBBY, 4, 10000);
      const back = await waitFor(sp, 'the room in its lobby', (s) => s.lobby.room.phase === 0 && s.lobby.room.in_room, 30000);
      await selectRow(sp, SC.LOBBY, LOBBY_ROW.READY);
      const ready = await act(sp, 'KeyX', 'READY', (s) => s.lobby.room.seats[s.lobby.room.your_seat]?.ready === 1, 4, 15000);
      await sleep(1500);
      report.spectate.after = { seat: back.lobby.room.your_seat, ready: ready.lobby.room.seats[ready.lobby.room.your_seat]?.ready,
                                shot: await capture(sp, 'lobby_after_watching') };
      say(`page${sp.i}: back in the room lobby after watching: seat ${back.lobby.room.your_seat}, READY for the next race`);
    }
    if (lobbyAfter) {
      await sleep(4000);
      for (const p of live)
        if (screenOf((await state(p)).where) !== SC.RESULTS) report.failures.push(`page${p.i}: ONLINE RESULTS did not stay up without a key`);
      for (const p of live) {
        await act(p, 'Escape', 'the room lobby after the results', (s) => screenOf(s.where) === SC.LOBBY, 4, 10000);
        await sleep(1500);
        await capture(p, 'lobby_after');
        await p.page.screenshot({ path: path.join(out, `page${p.i}_lobby_after_page.png`) });
      }
      say('every page is back in the room lobby after B');
    }
  }
} catch (e) {
  report.failures.push(String(e.message || e));
  say('FAILED: ' + (e.message || e));
}

// ---- where the states differ (--debug-tick): the 4 KB blocks whose digests differ between page 0 and page 1
const debugPair = (args['debug-pair'] || '0,1').split(',').map(Number);   // the two pages whose states are compared
if (debugTick && pages.length > 1) {
  const digests = await Promise.all(debugPair.map((i) => pages[i]).map((p) => p.page.evaluate(() => window.rushOnline.debugTickDigests && window.rushOnline.debugTickDigests()).catch(() => null)));
  if (digests[0] && digests[1]) {
    const ticks = Object.keys(digests[0]).map(Number).sort((a, b) => a - b);
    const first = ticks.find((t) => digests[1][t] !== undefined && digests[1][t] !== digests[0][t]);
    report.debugFirstDifferentTick = first ?? null;
    say(`state digests: first tick that differs ${first ?? 'none'} (of ${ticks.length} ticks)`);
  }
  const inputs = await Promise.all(debugPair.map((i) => pages[i]).map((p) => p.page.evaluate(() => window.rushOnline.debugInputs && window.rushOnline.debugInputs()).catch(() => null)));
  if (inputs[0] && inputs[1]) {
    const t = Object.keys(inputs[0]).map(Number).sort((a, b) => a - b).find((k) => inputs[1][k] !== undefined && inputs[1][k] !== inputs[0][k]);
    say(`inputs: first tick that differs ${t ?? 'none'}${t !== undefined ? `: ${inputs[0][t]} / ${inputs[1][t]}` : ''}`);
    report.debugInputs = [inputs[0][0], inputs[1][0]];
  }
  const startBlocks = await Promise.all(debugPair.map((i) => pages[i]).map((p) => p.page.evaluate(() => window.rushOnline.debugStartBlocks && window.rushOnline.debugStartBlocks()).catch(() => null)));
  if (startBlocks[0] && startBlocks[1]) {
    const d = [];
    startBlocks[0].forEach((r, i) => r.digests.forEach((x, k) => { if (startBlocks[1][i] && startBlocks[1][i].digests[k] !== x) d.push(r.start + k * 4096); }));
    report.debugStartDiffBlocks = d.slice(0, 200);
    say(`at the start: ${d.length} blocks differ: ${d.slice(0, 30).map((x) => '0x' + x.toString(16)).join(' ')}`);
  }
  // the blocks of the first tick that differs, or with --debug-stacks those of --debug-tick (its hashed bytes are kept to name them)
  const firstTick = args['debug-stacks'] ? Number(debugTick) : report.debugFirstDifferentTick ?? Number(debugTick);
  const blocks = await Promise.all(debugPair.map((i) => pages[i]).map((p) => p.page.evaluate((t) => window.rushOnline.debugBlocks && window.rushOnline.debugBlocks(t), firstTick).catch(() => null)));
  say(`blocks at tick ${firstTick}:`);
  if (blocks[0] && blocks[1]) {
    const diffs = [];
    blocks[0].forEach((r, i) => {
      const o = blocks[1][i];
      if (!o || o.start !== r.start) { diffs.push(`range ${i} differs in place: ${r.start} / ${o && o.start}`); return; }
      r.digests.forEach((d, k) => { if (o.digests[k] !== d) diffs.push(r.start + k * 4096); });
    });
    report.debugDiffBlocks = diffs.slice(0, 200);
    say(`tick ${debugTick}: ${diffs.length} blocks differ: ${diffs.slice(0, 40).map((x) => typeof x === 'number' ? '0x' + x.toString(16) : x).join(' ')}`);
    // the differing bytes of the first blocks, at --debug-tick, named by page 0 (web_describe_address)
    const named = [];
    for (const block of diffs.filter((x) => typeof x === 'number').slice(0, 24)) {
      const bytes = await Promise.all(debugPair.map((i) => pages[i].page.evaluate(([a, n]) => window.rushOnline.debugBytes && window.rushOnline.debugBytes(a, n), [block, 4096]).catch(() => null)));
      if (!bytes[0] || !bytes[1]) break;
      for (let k = 0; k < bytes[0].length; k++) {
        if (bytes[0][k] === bytes[1][k]) continue;
        let e = k;
        while (e < bytes[0].length && bytes[0][e] !== bytes[1][e]) e++;
        const what = await pages[debugPair[0]].page.evaluate((a) => window.rushOnline.describeAddress(a), block + k).catch(() => '?');
        named.push(`${what} @0x${(block + k).toString(16)} (${e - k} bytes: ${bytes[0].slice(k, Math.min(e, k + 8)).join(',')} / ${bytes[1].slice(k, Math.min(e, k + 8)).join(',')})`);
        k = e;
        if (named.length >= 60) break;
      }
      if (named.length >= 60) break;
    }
    report.debugDiffBytes = named;
    for (const n of named) say(`  differs: ${n}`);
  } else say('no block digests');
}

// ---- the verdict
const logs = [];
for (const p of pages.filter((x) => !x.closed)) {
  const s = await state(p).catch(() => null);
  const mem = await p.page.evaluate(() => window.rushOnline && window.rushOnline.memory()).catch(() => null);
  const audio = await p.page.evaluate(() => window.rushAudio).catch(() => null);
  const audioStats = await p.page.evaluate(() => window.rushAudioStats).catch(() => null);
  logs.push({ page: p.i, yourPlace: s?.yourPlace, match: s?.last ?? null, phase: s?.phase, where: s?.where, name: s?.name, results: s?.lobby?.results ?? null, memory: mem, audio, audioStats });
  // RUSH_NET_TRACE=1: every display frame and worker step of the race (worker-match.ts NetTrace; web/test/net_trace.mjs reads it)
  const netTrace = await p.page.evaluate(() => (window.rushNetTrace ? JSON.stringify(window.rushNetTrace) : null))
    .catch((e) => { say(`page${p.i}: no net trace (${e.message || e})`); return null; });
  if (netTrace) fs.writeFileSync(path.join(out, `page${p.i}_trace.json`), netTrace);
  fs.writeFileSync(path.join(out, `page${p.i}.log`), p.log.join('\n') + '\n');
  // every racing car's body drawn in every frame of view 0 (render/ghost_car.h ghosting_cars_counts)
  const bodies = await p.page.evaluate(() => window.rushOnline && window.rushOnline.carBodies()).catch(() => null);
  (report.carBodies ||= []).push({ page: p.i, matches: bodies });
  for (const b of bodies || []) {
    if (!(b.frames > 0)) report.failures.push(`page${p.i}: no frame checked the car bodies`);
    else if (b.framesMissing > 0) report.failures.push(`page${p.i}: ${b.framesMissing} of ${b.frames} frames had a racing car with no body drawn (last: cars 0x${b.missingCars.toString(16)})`);
    // every car body with a GLB substitute and a draw in the scene drawn from it (Rush2049-Win/src/hle_render.c count_car_bodies)
    if (!(b.renderedBodies > 0)) report.failures.push(`page${p.i}: the renderer counted no car body`);
    if (b.renderFramesMissing > 0) report.failures.push(`page${p.i}: ${b.renderFramesMissing} frames left ${b.renderedBodiesMissing} car bodies undrawn`);
    // a car in its grace period after a re-placement blinks as the game does, at the N64's rate (render/ghost_car.h GHOSTING_BLINK): shown
    // in a share of its frames within GRACE_SHARE_TOLERANCE of the game's own pattern over the same times into the grace period, each run of
    // shown frames at least two fields long
    if (b.graceFrames > 0) {
      const expected = expectedGraceShare(b.graceBands);
      const share = b.graceShown / b.graceFrames;
      (report.graceShares ||= []).push({ page: p.i, frames: b.graceFrames, shown: b.graceShown, share: Number(share.toFixed(3)),
                                         expected: expected === null ? null : Number(expected.toFixed(3)), bands: b.graceBands });
      if (expected === null) report.failures.push(`page${p.i}: no grace period bands counted (web_car_bodies)`);
      else if (Math.abs(share - expected) > GRACE_SHARE_TOLERANCE)
        report.failures.push(`page${p.i}: ghosting cars shown in ${b.graceShown} of ${b.graceFrames} frames (${(100 * share).toFixed(1)}%), ` +
                             `the game's blink ${(100 * expected).toFixed(1)}%`);
    }
    if (b.shortRuns > 0) report.failures.push(`page${p.i}: ${b.shortRuns} of ${b.shownRuns} runs of a ghosting car's body were shorter than two fields`);
  }
  const probe = await p.page.evaluate(() => window.rushOnline && window.rushOnline.carProbe()).catch(() => null);
  if (probe && probe.length) fs.writeFileSync(path.join(out, `page${p.i}_carprobe.json`), JSON.stringify(probe));
}
// renderer processes' resident memory (the pages' own processes: one per context)
try {
  const ps = execFileSync('ps', ['-axo', 'pid=,rss=,command=']).toString().split('\n').filter((l) => /--type=renderer/.test(l) && l.includes(process.env.PLAYWRIGHT_BROWSERS_PATH));
  report.rendererRssMB = ps.map((l) => Math.round(Number(l.trim().split(/\s+/)[1]) / 1024));
} catch { /* no ps */ }

const matches = logs.map((l) => l.match).filter(Boolean);
const closed = pages.find((p) => p.closed);
const left = pages.find((p) => p.leftLog);
const expectLogs = N - (closed ? 1 : 0);
if (matches.length !== expectLogs) report.failures.push(`${expectLogs - matches.length} page(s) have no match log`);
report.closedPage = closed ? { page: closed.i, seat: closed.seat, atTick: closeAt } : null;
report.stalledPage = stallPage >= 0 ? { page: stallPage, atTick: stallAt, atTicks: stallAts, ms: stallMs } : null;
if (closed && matches[0]?.results) {   // the closed (or left) page's seat: its car in the results, driven by a drone from the takeover, listed as DNF
  const r = matches[0].results;
  const places = r.places.slice(0, r.count);
  report.closedSeatPlace = places.findIndex((x) => x.seat === closed.seat);
  if (report.closedSeatPlace < 0 || places[report.closedSeatPlace].kind !== 1 || places[report.closedSeatPlace].time_ms >= 0)
    report.failures.push(`the closed page's seat ${closed.seat} is not in the results as DNF (${JSON.stringify(places[report.closedSeatPlace] ?? null)})`);
  const takeover = (matches[0].events || []).find((e) => e.type === 1 && e.seat === closed.seat);
  report.closedSeatTakeoverTick = takeover ? takeover.tick : null;
  if (!takeover) report.failures.push(`no drone took the closed page's seat ${closed.seat} over`);
}
// the host term at the end: every live page on the same term and host
report.hostTerms = matches.map((m) => ({ term: m.term, hostSeat: m.hostSeat, changes: m.hostChanges }));
if (linkCutPage >= 0 && matches.some((m) => m.hostChanges.length))
  report.failures.push(`the host changed during a link failure: ${matches.map((m) => `${m.term}/${m.hostSeat}`).join(', ')}`);
// the wall-clock freeze each page saw: the longest time without a new canonical tick (a player at full speed stalls for that
// long, less the rollback window it predicts ahead), and without a new simulated tick (what the page showed)
report.freezes = matches.map((m) => ({ canonicalGapMaxMs: Math.round(m.stats.canonicalGapMaxMs), simulatedGapMaxMs: Math.round(m.stats.simulatedGapMaxMs),
  gaps: (m.canonicalGaps || []).map((g) => ({ ms: Math.round(g.ms), endsAfterEventMs: (report.closedAtMs || report.stalledAtMs) ? g.endMs - (report.closedAtMs || report.stalledAtMs) : null, tick: g.tick })),
  hostChangeAfterMs: m.hostChanges.length && (report.closedAtMs || report.stalledAtMs) ? m.hostChanges[0].atMs - (report.closedAtMs || report.stalledAtMs) : null }));
say(`freezes: ${JSON.stringify(report.freezes)}`);
if (new Set(matches.map((m) => `${m.term}/${m.hostSeat}`)).size > 1)
  report.failures.push(`the pages ended on different host terms: ${matches.map((m) => `${m.term}/${m.hostSeat}`).join(', ')}`);
if (closed && closed.seat === 0 && matches.some((m) => m.term < 1 || m.hostSeat === 0)) report.failures.push('the host closed, but the host term did not move');
const lastCommon = Math.min(...matches.map((m) => m.overTick ?? -1));
// a spectator holds the events from its snapshot's tick on: the pages are compared from there
const eventsFrom = Math.max(-1, ...matches.map((m) => (m.watching && typeof m.watching.from === 'number' ? m.watching.from : -1)));
const events = matches.map((m) => JSON.stringify((m.events || []).filter((e) => e.tick <= lastCommon && e.tick > eventsFrom)));
if (new Set(events).size > 1) report.failures.push('the pages hold different timeline events');
report.events = matches[0]?.events ?? [];
// the forced desync: the seat of the page that flipped a byte, its record of the flip and of every re-sync
const forced = desyncPage >= 0 ? logs.find((l) => l.page === desyncPage)?.match ?? null : null;
const forcedNotice = (n) => forced && JSON.parse(n).minority?.length === 1 && JSON.parse(n).minority[0] === forced.seat;
const desyncs = matches.flatMap((m, i) => m.notices.filter((n) => n.includes('"desync"') && !forcedNotice(n)).map((n) => `page${i}: ${n}`));
if (desyncs.length) report.failures.push(`desync notices: ${desyncs.join('; ')}`);
for (const [i, m] of matches.entries())
  if (m !== forced && m.desyncs?.length) report.failures.push(`page${i} re-synced without a forced desync: ${JSON.stringify(m.desyncs)}`);
if (desyncPage >= 0) {
  report.forcedDesync = forced ? { page: desyncPage, seat: forced.seat, corrupted: forced.corrupted, desyncs: forced.desyncs } : null;
  const d = forced?.desyncs?.[0];
  if (!forced?.corrupted) report.failures.push(`page${desyncPage} did not flip a byte (forced desync at tick ${desyncAt})`);
  else if (!d) report.failures.push(`page${desyncPage}: the forced desync at tick ${forced.corrupted.tick} was never found`);
  else {
    if (d.how !== 'agreed') report.failures.push(`page${desyncPage}: the re-sync went back to the start, not to an agreed tick`);
    if (d.recovered !== true) report.failures.push(`page${desyncPage}: after the re-sync its hash at tick ${d.tick} is ${d.resimulatedHash}, the majority's ${d.majorityHash}`);
    if (d.recoveryMs === null) report.failures.push(`page${desyncPage}: the re-sync never caught up`);
    say(`forced desync: flipped ${forced.corrupted.what} at tick ${forced.corrupted.tick}; found at tick ${d.tick} (own ${d.ownHash}, majority ${d.majorityHash}), ` +
        `back to agreed tick ${d.from}, ${d.ticksResimulated} ticks re-simulated in ${d.recoveryMs} ms; differences: ${(d.differences || []).slice(0, 3).join('; ')}`);
  }
  if ((forced?.desyncs?.length ?? 0) > 1) report.failures.push(`page${desyncPage} re-synced ${forced.desyncs.length} times`);
}
let compared = 0;
const mismatches = [];
if (left) {   // the page that left: its hashes up to its leave against every page that raced on
  for (const [b, m] of matches.entries())
    for (const [t, h] of Object.entries(left.leftLog.hashes)) {
      const o = m.hashes[t];
      if (o === undefined) continue;
      compared++;
      if (o !== h) mismatches.push(`tick ${t}: page${left.i} ${h} match log ${b} ${o}`);
    }
}
for (let a = 0; a < matches.length; a++)
  for (let b = a + 1; b < matches.length; b++)
    for (const [t, h] of Object.entries(matches[a].hashes)) {
      const o = matches[b].hashes[t];
      if (o === undefined) continue;
      compared++;
      if (o !== h) mismatches.push(`tick ${t}: page${a} ${h} page${b} ${o}`);
    }
if (mismatches.length) report.failures.push(`hash mismatches: ${mismatches.slice(0, 10).join('; ')}`);
if (spectatePage > 0 && spectatePage < N) {
  // the spectator's hash ticks against the racers' (each one the verdict compared above), its snapshot, the host's cost to make it
  const spec = logs.find((l) => l.page === spectatePage)?.match ?? null;
  const racers = logs.filter((l) => l.page !== spectatePage && l.match).map((l) => l.match);
  const ticks = spec ? Object.keys(spec.hashes).filter((t) => racers.some((m) => m.hashes[t] !== undefined)) : [];
  report.spectate = { ...(report.spectate || {}), hashTicksCompared: ticks.length, firstHashTick: ticks.length ? Math.min(...ticks.map(Number)) : null,
                      snapshot: spec?.watching?.snapshot ?? null, hostSnapshots: racers.map((m) => m.spectators?.snapshots ?? []).flat(),
                      hostFeed: racers.map((m) => (m.spectators ? { ...m.spectators, snapshots: undefined } : null)), stream: spec?.watching?.stream ?? null,
                      carsWatched: spec?.watching?.cars ?? null, overTick: spec?.overTick ?? null,
                      // the state written from the snapshot, hashed at once, against the racers' hash at its tick
                      adoptedHash: spec?.watching?.adoptedHash ?? null,
                      racersHashAtSnapshot: racers.map((m) => m.hashes[String(spec?.watching?.from)] ?? null) };
  if (!spec) report.failures.push(`page${spectatePage}: no spectator log`);
  else if (ticks.length < 10) report.failures.push(`page${spectatePage}: only ${ticks.length} spectator hash ticks compared with the racers'`);
  say(`spectator: ${ticks.length} hash ticks compared from tick ${report.spectate.firstHashTick}; snapshot ${JSON.stringify(report.spectate.snapshot)}; ` +
      `host side ${JSON.stringify(report.spectate.hostSnapshots)}`);
}
if (matches.length > 1 && compared === 0) report.failures.push('no hash tick was reported by two pages');
const resultKey = (r) => JSON.stringify(r && r.places ? r.places.slice(0, r.count) : null);
const results = matches.map((m) => resultKey(m.results));
if (new Set(results).size > 1) report.failures.push('the pages finished with different results');
if (!raceSeconds && matches.some((m) => !m.results || !m.results.count)) report.failures.push('a page has no results');
// the game's own post-race screens (four players a page: race and circuit results, stunt and battle GAME OVER) are not drawn online
// (gcb.c online_post_race_hidden): every page that saw the race end counted the post-race fields it did not draw, and showed none
report.postRaceHidden = logs.map((l) => (l.match ? { page: l.page, hidden: l.match.stats?.postRaceHidden ?? null } : null)).filter(Boolean);
// --expect-post-race-hidden 1 (with --settings RUSH_LINGER_MS=6000: the game reaches its post-race state 3 s after a race's end, as the
// default linger ends): every page held post-race fields back
if (args['expect-post-race-hidden'] === '1')
  for (const r of report.postRaceHidden)
    if (!(r.hidden > 0)) report.failures.push(`page${r.page}: no post-race field was held back (postRaceHidden ${r.hidden}): the game's own results table may have been drawn`);
// ONLINE RESULTS' "YOU FINISHED" line: each page's own seat's place
for (const l of logs) {
  const r = l.match && l.match.results;
  if (!r) continue;
  const want = r.places.slice(0, r.count).findIndex((x) => x.kind === 1 && x.seat === l.match.seat);
  if (l.yourPlace !== want) report.failures.push(`page${l.page}: ONLINE RESULTS says place ${l.yourPlace + 1}, its seat ${l.match.seat} finished ${want + 1}`);
}
const overTicks = matches.map((m) => m.overTick);
if (new Set(overTicks).size > 1) report.failures.push(`the race ended at different ticks: ${overTicks.join(', ')}`);
report.hashTicksCompared = compared;
report.hashTicksPerPage = matches.map((m) => Object.keys(m.hashes).length);
report.overTick = overTicks;
report.results = matches[0]?.results ?? null;
report.perPage = logs.map((l) => ({
  page: l.page, name: l.name, phase: l.phase, where: l.where, seat: l.match?.seat, ticks: l.match?.ticks, ticksSimulated: l.match?.ticksSimulated,
  rollbacks: l.match?.rollbacks, maxRollbackDepth: l.match?.maxRollbackDepth, rollbackDepths: l.match?.rollbackDepths, frames: l.match?.frames,
  beginMs: l.match?.beginMs, stats: l.match?.stats, cost: l.match?.cost, heavyFrames: l.match?.heavyFrames, buildBench: l.match?.buildBench, frameAge: l.match?.frameAge, smooth: l.match?.smooth, linkStates: l.match?.linkStates, memory: l.memory, audioFrames: l.audio?.frames,
  resultsOnScreens: l.results, connectionLost: l.match?.connectionLost, prewarmMs: l.match?.prewarmMs,
}));
// the "connection lost" notice: up at the end, or the player left, is a page that lost its race
for (const l of logs) {
  if (l.match?.connectionLost?.shown) report.failures.push(`page${l.page}: the "connection lost" notice is still up`);
  if (l.match?.connectionLost?.left) report.failures.push(`page${l.page}: the player left the race (connection lost)`);
}
say(`renderer warm-up before tick 0 (ms): ${logs.map((l) => l.match?.prewarmMs ?? '-').join(' / ')}; "connection lost" shown: ` +
    logs.map((l) => (l.match?.connectionLost ? `${l.match.connectionLost.timesShown}x ${Math.round(l.match.connectionLost.shownMs)} ms` : '-')).join(' / '));
report.netStats = logs.map((l) => ({ page: l.page, seat: l.match?.seat, throttle: throttles.get(l.page) ?? 1, audio: l.audioStats, ...(l.match?.netStats ?? {}) }));
for (const n of report.netStats) {
  const j = n.jitterFt;
  say(`page${n.page} net stats: frame p50/p95 ${n.frameIntervalMs?.p50}/${n.frameIntervalMs?.p95} ms, work p95 ${n.frameWorkMs?.p95} ms, rollbacks ${n.rollbacks} ` +
      `(depth p50/p95 ${n.rollbackDepth?.p50}/${n.rollbackDepth?.p95}), resim p95 ${n.resimMs?.p95} ms, stall frames ${n.stallFrames}, freeze max ${n.shownGapMs?.max} ms, ` +
      `canon lag p50/p95 ${n.canonLagTicks?.p50}/${n.canonLagTicks?.p95} t, behind p95 ${n.behindTicks?.p95} t, audio peak ${n.audio?.peakQueuedMs} ms ` +
      `(trims ${n.audio?.trims}), jitter rms ft local/remote/ai ${j?.local?.rms}/${j?.remote?.rms}/${j?.ai?.rms}, >2ft ${j?.local?.over2ft}/${j?.remote?.over2ft}/${j?.ai?.over2ft}`);
}
report.ok = report.failures.length === 0;
report.seconds = Number(((Date.now() - t0) / 1000).toFixed(1));
fs.writeFileSync(path.join(out, 'report.json'), JSON.stringify(report, null, 2));
say(`${report.ok ? 'PASS' : 'FAIL'}: ${compared} hash ticks compared, ${mismatches.length} mismatches; rollbacks ${matches.map((m) => m.rollbacks).join(' / ')}, ` +
    `max depth ${matches.map((m) => m.maxRollbackDepth).join(' / ')}; frames ${matches.map((m) => m.frames).join(' / ')}; over at ${overTicks.join(' / ')}`);
for (const f of report.failures) say('  ' + f);
if (args.video === '1') {
  if (sound) for (const p of pages) {
    const recs = await p.page.evaluate(() => (window.audioRecordings ? window.audioRecordings() : [])).catch(() => []);
    recordings[p.i].audio = recs.map((r, k) => {
      const file = path.join(out, `audio_page${p.i}_${k}.webm`);
      fs.writeFileSync(file, Buffer.from(r.base64, 'base64'));
      return { file, startedAt: r.startedAt };
    });
  }
  report.recordings = recordings;
  fs.writeFileSync(path.join(out, 'report.json'), JSON.stringify(report, null, 2));
  for (const p of pages) await p.ctx.close().catch(() => {});   // a context's close writes its video
}
if (chromeTraceDone) await chromeTraceDone;
await browser.close();
if (remoteBrowser) await remoteBrowser.close().catch(() => {});
process.exit(report.ok ? 0 : 1);
