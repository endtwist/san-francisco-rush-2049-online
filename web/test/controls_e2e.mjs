// web/test/controls_e2e.mjs -- the CONTROLS screen and remapping end to end in headless Chromium (web/online/src/browser/controls.ts,
// controls-screen.ts):
//   1. the quick start into a race (?RUSH_VENUE=track1): Gas held with W moves the car (the defaults);
//   2. settings -> Customize -> the CONTROLS screen; Gas's W -> G (the screen's own clicks and key press); the screen at 16:9;
//   3. in the race: W no longer moves the car, G does (the car's speed, web_view_car_state);
//   4. a gamepad (a mock "standard" pad, navigator.getGamepads): Gas's RT -> LB, which was L's: the conflict is named, Swap; LB moves
//      the car, RT (now L) does not;
//   5. a conflict on the keys (Space for Gas: Wings has it) offers Swap / Cancel, and Cancel changes nothing; P2's tab, a key for P2;
//   6. reload: the controls are as left (storage); Reset P1 to defaults; storage off (localStorage throws): the page starts and remaps
//      in memory, and says so;
//   7. the CONTROLS screen at 16:9, 4:3 and phone width, on the online page (?RUSH_ONLINE_LOBBY) too.
// Frames and report.json in <out>.
//
//   node web/test/controls_e2e.mjs --url http://localhost:8471/ [--lobby http://localhost:8801] --out <dir> [--gl metal]
//
// Needs Playwright (PLAYWRIGHT_DIR, PLAYWRIGHT_BROWSERS_PATH). Exit 0 only when every check passed.
import { createRequire } from 'node:module';
import fs from 'node:fs';
import path from 'node:path';

const args = Object.fromEntries(process.argv.slice(2).reduce((acc, a, i, all) => (a.startsWith('--') ? [...acc, [a.slice(2), all[i + 1] && !all[i + 1].startsWith('--') ? all[i + 1] : '1']] : acc), []));
const webUrl = args.url || 'http://localhost:8471/';
const lobbyUrl = args.lobby || null;
const out = args.out || 'controls-e2e';
const require = createRequire(path.join(process.env.PLAYWRIGHT_DIR || '/tmp/online-tools/pw', 'package.json'));
const { chromium } = require('playwright');
fs.mkdirSync(out, { recursive: true });

const t0 = Date.now();
const say = (s) => console.log(`[controls-e2e ${((Date.now() - t0) / 1000).toFixed(1)} s] ${s}`);
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const report = { webUrl, checks: [], shots: [] };
let failures = 0;
function check(name, ok, detail) {
  report.checks.push({ name, ok: !!ok, detail });
  if (!ok) failures++;
  say(`${ok ? 'ok  ' : 'FAIL'} ${name}${detail !== undefined ? ': ' + JSON.stringify(detail) : ''}`);
}

const browser = await chromium.launch({
  headless: true,
  args: ['--autoplay-policy=no-user-gesture-required',
         ...(args.gl === 'metal' ? ['--use-angle=metal', '--ignore-gpu-blocklist', '--enable-gpu'] : ['--enable-unsafe-swiftshader', '--use-angle=swiftshader']),
         '--disable-background-timer-throttling', '--disable-renderer-backgrounding', '--disable-backgrounding-occluded-windows'],
});

// a mock "standard" gamepad the test presses: window.__pad.press(i, on), window.__pad.axis(i, v)
function mockGamepad(count = 1) {
  const pads = Array.from({ length: count }, (_, index) => ({
    id: `Mock Xbox Controller ${index + 1} (STANDARD GAMEPAD)`, index, connected: true, mapping: 'standard', timestamp: 0,
    buttons: Array.from({ length: 17 }, () => ({ pressed: false, touched: false, value: 0 })), axes: [0, 0, 0, 0], vibrationActuator: null,
  }));
  const at = (n) => pads[n ?? 0];
  window.__pad = {
    press(i, on, n) { at(n).buttons[i] = { pressed: on, touched: on, value: on ? 1 : 0 }; at(n).timestamp = performance.now(); },
    axis(i, v, n) { at(n).axes[i] = v; at(n).timestamp = performance.now(); },
  };
  navigator.getGamepads = () => [0, 1, 2, 3].map((i) => pads[i] ?? null);
  addEventListener('load', () => { for (const pad of pads) dispatchEvent(Object.assign(new Event('gamepadconnected'), { gamepad: pad })); });
}

async function newPage(viewport, query, opts = {}) {
  const ctx = opts.ctx ?? (await browser.newContext({ viewport }));
  const page = await ctx.newPage();
  const log = [];
  page.on('console', (m) => { log.push(m.text()); if (/error|abort|controls/i.test(m.text())) console.log('  page: ' + m.text()); });
  page.on('pageerror', (e) => { log.push('PAGEERROR ' + e.message); console.log('  page error: ' + e.message); });
  if (opts.gamepad) await page.addInitScript(mockGamepad, opts.gamepads ?? 1);
  if (opts.noStorage) await page.addInitScript(() => {
    Object.defineProperty(window, 'localStorage', { get() { throw new DOMException('The operation is insecure.', 'SecurityError'); } });
  });
  await page.goto(webUrl + '?' + new URLSearchParams(query));
  await page.waitForFunction(() => window.rushControls && (window.rushReady || (window.rushOnline && window.rushOnline.phase === 'screens')), null, { timeout: 180000 });
  return { ctx, page, log };
}

const QUICK = { RUSH_ONLINE_LOBBY: '', RUSH_VENUE: 'track1', RUSH_CAR: '2', RUSH_PAK: 'none', RUSH_FIXEDSTEP: '1', RUSH_AUDIO: '0' };
const RACING = 0x400000;

/** The player's car: [speed (ft/s), game state]. */
const car = (page) => page.evaluate(() => {
  const m = window.rushModule;
  const p = m._web_malloc(64);
  m._web_view_car_state(p);
  const speed = new Int32Array(m.HEAPU8.buffer, p, 9)[8];
  m._web_free(p);
  return [speed, m._web_game_state() >>> 0];
});
const field = (page) => page.evaluate(() => window.rushModule._web_field());
async function fieldsPass(page, n) {
  const from = await field(page);
  const end = Date.now() + 600000;
  while (Date.now() < end && (await field(page)) < from + n) await sleep(100);
}
async function waitRacing(page) {
  const end = Date.now() + 600000;
  while (Date.now() < end) {
    const [, gs] = await car(page);
    if (gs === RACING) break;
    await sleep(500);
  }
  await fieldsPass(page, 300);   // the countdown: GO
}
/** The car's top speed while `hold` holds something for 150 fields, after it stopped; and whether port 0 had A meanwhile. */
async function speedWhile(page, label, hold, release, fields = 150) {
  // stop first: brake with S until the car is still (the brake keys are untouched by the remaps here)
  await page.keyboard.down('KeyS');
  for (let k = 0; k < 60 && (await car(page))[0] > 2; k++) await sleep(250);
  await page.keyboard.up('KeyS');
  await fieldsPass(page, 10);
  const before = (await car(page))[0];
  await hold();
  let top = 0, a = false;
  const from = await field(page);
  const end = Date.now() + 600000;
  while (Date.now() < end && (await field(page)) < from + fields) {
    top = Math.max(top, (await car(page))[0]);
    a ||= await page.evaluate(() => (Math.floor(window.rushControls.portPads()[0] / 65536) & 0x8000) !== 0);
    await sleep(100);
  }
  await release();
  say(`${label}: speed ${before} -> top ${top} ft/s over ${fields} fields; port 0 pressed A: ${a}`);
  return { before, top, gain: top - before, a };
}
async function shot(page, name) {
  const file = path.join(out, name + '.png');
  await page.screenshot({ path: file });
  report.shots.push(file);
  say(`frame ${file}`);
}
const controls = (page) => page.evaluate(() => {
  const c = window.rushControls.controls;
  return [0, 1, 2, 3].map((p) => c.player(p));
});
const screenState = (page) => page.evaluate(() => window.rushControls.screen);
async function openControls(page) {
  await page.evaluate(() => window.RushSite.openSettings());
  await page.click('#settings-customize');
  await page.waitForSelector('.controls-panel:not([hidden])');
}
const chip = (action, input) => `.remap-row[data-action="${action}"] .chip[data-input="${input}"]`;
const addChip = (action, device) => `.remap-row[data-action="${action}"] .chip-add[data-add="${device}"]`;

try {
  // ---- 1-4: the quick start, keys and a gamepad
  {
    const { ctx, page, log } = await newPage({ width: 1600, height: 900 }, QUICK, { gamepad: true });
    await waitRacing(page);
    const defaults = await controls(page);
    check('the default controls: Gas is Up / W, RT', JSON.stringify(defaults[0].keys.gas) === '["key:ArrowUp","key:KeyW"]' && defaults[0].pad.gas[0] === 'button:7', defaults[0].keys.gas);
    const wDefault = await speedWhile(page, 'W (default Gas)', () => page.keyboard.down('KeyW'), () => page.keyboard.up('KeyW'));
    check('W drives under the defaults', wDefault.gain > 20 && wDefault.a, wDefault);

    // 2. remap Gas's W -> G on the screen
    await openControls(page);
    await shot(page, 'controls_16x9_default');
    await page.click(chip('gas', 'key:KeyW'));
    const listening = await screenState(page);
    check('clicking W listens for a key', listening.listening && listening.listening.action === 'gas' && listening.listening.replacing === 'key:KeyW', listening.listening);
    await shot(page, 'controls_16x9_listening');
    const suspended = await page.evaluate(() => window.RushControls.suspended);
    check('the game gets the neutral pad while the screen is up', suspended === true);
    await page.keyboard.press('KeyG');
    let now = await controls(page);
    check('Gas is now Up / G', JSON.stringify(now[0].keys.gas) === '["key:ArrowUp","key:KeyG"]', now[0].keys.gas);
    check('W stays on Up (menus)', now[0].keys.up.includes('key:KeyW'));
    await page.click(chip('gas', 'key:ArrowUp'));
    await page.keyboard.press('KeyH');
    now = await controls(page);
    check('Gas is now H / G', JSON.stringify(now[0].keys.gas) === '["key:KeyH","key:KeyG"]', now[0].keys.gas);
    await shot(page, 'controls_16x9_remapped');

    // 4a. the gamepad: Gas's RT -> LB (L's): a conflict, Swap
    await page.click(chip('gas', 'button:7'));
    await sleep(300);
    await page.evaluate(() => window.__pad.press(4, true));
    await sleep(300);
    await page.evaluate(() => window.__pad.press(4, false));
    const pending = (await screenState(page)).pending;
    check('LB for Gas names the clash with L', pending && pending.input === 'button:4' && pending.conflicts[0]?.action === 'l', pending);
    await shot(page, 'controls_16x9_conflict_pad');
    await page.click('#controls-swap');
    now = await controls(page);
    check('swapped: Gas is LB, L is RT', now[0].pad.gas[0] === 'button:4' && now[0].pad.l[0] === 'button:7', { gas: now[0].pad.gas, l: now[0].pad.l });
    await page.keyboard.press('Escape');   // back to settings
    await page.keyboard.press('Escape');   // closes settings
    check('settings closed, the game has its pad again', await page.evaluate(() => document.getElementById('settings').hidden && !window.RushControls.suspended));
    const cardText = await page.evaluate(() => [...document.querySelectorAll('#controls-card .controls .keys')][2].innerHTML);
    check('the F1 card shows Gas on H', cardText.includes('key-h'), cardText.slice(0, 120));

    // 3. in the race: W no longer, G yes
    const wAfter = await speedWhile(page, 'W after the remap', () => page.keyboard.down('KeyW'), () => page.keyboard.up('KeyW'));
    check('W no longer presses Gas (port 0 never has A)', wAfter && !wAfter.a, wAfter);
    const gAfter = await speedWhile(page, 'G after the remap', () => page.keyboard.down('KeyG'), () => page.keyboard.up('KeyG'));
    check('G drives', gAfter.gain > 20 && gAfter.a, gAfter);
    const upAfter = await speedWhile(page, 'Up arrow after the remap', () => page.keyboard.down('ArrowUp'), () => page.keyboard.up('ArrowUp'));
    check('the Up arrow no longer presses Gas (port 0 never has A)', upAfter && !upAfter.a, upAfter);
    // 4b. the gamepad in the race
    const rt = await speedWhile(page, 'RT after the remap (L now)', () => page.evaluate(() => { window.__pad.press(7, true); }), () => page.evaluate(() => window.__pad.press(7, false)));
    check('RT no longer presses Gas (port 0 never has A)', rt && !rt.a, rt);
    const lb = await speedWhile(page, 'LB after the remap (Gas now)', () => page.evaluate(() => window.__pad.press(4, true)), () => page.evaluate(() => window.__pad.press(4, false)));
    check('LB drives', lb.gain > 20 && lb.a, lb);
    await page.keyboard.down('KeyG');
    await sleep(1500);
    await shot(page, 'race_driving_with_G');
    await page.keyboard.up('KeyG');

    // 5. a key conflict and Cancel; P2
    await openControls(page);
    await page.click(addChip('gas', 'keys'));
    await page.keyboard.press('Space');
    const keyPending = (await screenState(page)).pending;
    check('Space for Gas names the clash with Wings', keyPending && keyPending.conflicts[0]?.action === 'z', keyPending);
    await shot(page, 'controls_16x9_conflict_key');
    await page.click('.controls-prompt button:last-child');   // Cancel
    now = await controls(page);
    check('Cancel changes nothing', JSON.stringify(now[0].keys.gas) === '["key:KeyH","key:KeyG"]' && now[0].keys.z.includes('key:Space'));
    await page.click('.controls-players button[data-player="1"]');
    await page.click(addChip('gas', 'keys'));
    await page.keyboard.press('Numpad8');
    now = await controls(page);
    check('P2 gets a key of its own', JSON.stringify(now[1].keys.gas) === '["key:Numpad8"]', now[1].keys.gas);
    await shot(page, 'controls_16x9_p2');
    await page.click(addChip('gas', 'keys'));
    await page.keyboard.press('KeyG');
    const crossPending = (await screenState(page)).pending;
    check("P1's G for P2's Gas names P1's Gas", crossPending && crossPending.conflicts[0]?.player === 0 && crossPending.conflicts[0]?.action === 'gas', crossPending);
    await page.keyboard.press('Escape');
    await page.click('.controls-players button[data-player="0"]');
    report.log1 = log.filter((l) => /controls|error/i.test(l)).slice(-30);
    await ctx.close();
  }

  // ---- 6. reload: the controls kept; reset; no storage
  {
    const ctx = await browser.newContext({ viewport: { width: 1600, height: 900 } });
    const first = await newPage(null, QUICK, { ctx, gamepad: true });
    await first.page.evaluate(() => {
      const c = window.rushControls.controls;
      c.bind(0, 'gas', 'key:KeyG', { replacing: 'key:KeyW' });
      c.bind(0, 'gas', 'button:4', { replacing: 'button:7', resolve: 'swap' });
    });
    await first.page.reload();
    await first.page.waitForFunction(() => window.rushControls && window.rushReady, null, { timeout: 180000 });
    let now = await controls(first.page);
    check('after a reload: Gas is still Up / G and LB', JSON.stringify(now[0].keys.gas) === '["key:ArrowUp","key:KeyG"]' && now[0].pad.gas[0] === 'button:4', { keys: now[0].keys.gas, pad: now[0].pad.gas });
    await openControls(first.page);
    await shot(first.page, 'controls_16x9_after_reload');
    const storedNote = await first.page.textContent('.controls-storage');
    check('the screen says the controls are saved', /Saved in this browser/.test(storedNote), storedNote);
    await first.page.click('#controls-reset');
    now = await controls(first.page);
    check('Reset P1 to defaults', JSON.stringify(now[0].keys.gas) === '["key:ArrowUp","key:KeyW"]' && now[0].pad.gas[0] === 'button:7');
    await first.page.reload();
    await first.page.waitForFunction(() => window.rushControls && window.rushReady, null, { timeout: 180000 });
    now = await controls(first.page);
    check('the reset is kept after a reload', JSON.stringify(now[0].keys.gas) === '["key:ArrowUp","key:KeyW"]');
    await ctx.close();

    const off = await newPage({ width: 1600, height: 900 }, QUICK, { noStorage: true });
    await openControls(off.page);
    await off.page.click(chip('gas', 'key:KeyW'));
    await off.page.keyboard.press('KeyG');
    now = await controls(off.page);
    check('no storage: the page starts and remaps in memory', JSON.stringify(now[0].keys.gas) === '["key:ArrowUp","key:KeyG"]');
    const offNote = await off.page.textContent('.controls-storage');
    check('no storage: the screen says so', /keeps no settings/.test(offNote), offNote);
    await shot(off.page, 'controls_16x9_no_storage');
    await off.ctx.close();
  }

  // ---- 8. two players: the quick start through PLAYERS = 2 (a split-screen race); the second gamepad is player 2 (port 1)
  {
    const two = await newPage({ width: 1600, height: 900 }, { ...QUICK, RUSH_PLAYERS: '2' }, { gamepad: true, gamepads: 2 });
    await waitRacing(two.page);
    const ports = () => two.page.evaluate(() => window.rushControls.portPads());
    const before = await ports();
    await two.page.evaluate(() => { window.__pad.press(7, true, 1); window.__pad.axis(0, -1, 1); });
    await fieldsPass(two.page, 120);
    const held = await ports();
    await shot(two.page, 'two_players_pad2_driving');
    await two.page.evaluate(() => { window.__pad.press(7, false, 1); window.__pad.axis(0, 0, 1); });
    const word = (w) => ({ buttons: Math.floor(w / 65536), x: ((Math.floor(w / 256) & 255) << 24) >> 24, y: ((w & 255) << 24) >> 24 });
    check('two players: pad 2 (RT, stick left) reaches port 1, port 0 untouched', (word(held[1]).buttons & 0x8000) && word(held[1]).x === -80 && held[0] === before[0],
          { before: before.map(word), held: held.map(word) });
    await two.ctx.close();
  }

  // ---- 7. the screen's sizes, on the online page when there is a lobby
  const sizes = [['16x9', { width: 1600, height: 900 }], ['4x3', { width: 1024, height: 768 }], ['phone', { width: 390, height: 844 }]];
  for (const [name, viewport] of sizes) {
    const q = lobbyUrl ? { RUSH_ONLINE_LOBBY: lobbyUrl, RUSH_ONLINE_NAME: 'REMAP', RUSH_PAK: 'none', RUSH_ICE: 'none' } : QUICK;
    const ctx = await browser.newContext({ viewport, ...(name === 'phone' ? { isMobile: true, hasTouch: true, deviceScaleFactor: 2 } : {}) });
    const p = await newPage(null, q, { ctx, gamepad: true });
    await sleep(4000);
    await p.page.evaluate(() => window.rushControls.controls.bind(0, 'gas', 'key:KeyG', { replacing: 'key:KeyW' }));
    await openControls(p.page);
    await sleep(500);
    await shot(p.page, `controls_${name}${lobbyUrl ? '_online' : ''}`);
    if (name !== '16x9') {
      await p.page.click(chip('gas', 'key:KeyG'));
      await shot(p.page, `controls_${name}_listening`);
      await p.page.keyboard.press('Escape');
    }
    await p.page.evaluate(() => { document.querySelector('.controls-panel .remap').scrollTop = 99999; });
    await shot(p.page, `controls_${name}_scrolled`);
    await p.page.keyboard.press('Escape');
    await sleep(300);
    await shot(p.page, `settings_${name}`);
    const fits = await p.page.evaluate(() => document.documentElement.scrollWidth <= innerWidth);
    check(`${name}: no horizontal scroll`, fits);
    await ctx.close();
  }
} catch (e) {
  check('the run finished', false, String(e && e.stack || e));
}
report.ok = failures === 0;
fs.writeFileSync(path.join(out, 'report.json'), JSON.stringify(report, null, 2));
say(report.ok ? 'PASS' : `FAIL (${failures})`);
await browser.close();
process.exit(report.ok ? 0 : 1);
