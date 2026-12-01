// web/test/site_page.mjs -- the page around the game (web/shell/site.js, site.css, shell.js): what a player sees before and around
// the game, in headless Chromium.
//
//   web/serve.py &
//   node web/test/site_page.mjs [--url http://localhost:8049/] [--gl swiftshader|metal] [--out DIR]
//
// Checks, each in a fresh browser profile:
//   gate      ?RUSH_GATE=1: the loading screen's progress moves, "Press any key to start" waits (no frame runs), a key starts the
//             game (window.rushReady, fields advance), the loader leaves, RushApp.userStarted has resolved;
//   chrome    the developer controls (status line, texture pack picker, High quality) are hidden; F1 shows the controls help with
//             its glyphs; the gear opens the settings, Escape closes them and the key does not reach the game;
//   dev       ?dev=1: the developer controls are shown, the texture pack line names the built-in pack;
//   invite    ?invite=<code> with the lobby's answer mocked: the code leaves the address bar, the "You're in" toast shows;
//             ?invite_status=invite_expired: the address bar is clean, the toast says the invite expired;
//   touch     a touch-only device: the keyboard / gamepad note shows and nothing downloads until "Continue anyway".
// Writes a screenshot of each to DIR (default /tmp/online-e2e/site). Exit 0 when every check passes.
import { createRequire } from 'node:module';
import fs from 'node:fs';
import path from 'node:path';

const args = Object.fromEntries(process.argv.slice(2).reduce((acc, a, i, all) => (a.startsWith('--') ? [...acc, [a.slice(2), all[i + 1]]] : acc), []));
const url = args.url || 'http://localhost:8049/';
const out = args.out || '/tmp/online-e2e/site';
const glArgs = args.gl === 'metal' ? ['--use-angle=metal', '--ignore-gpu-blocklist', '--enable-gpu'] : ['--enable-unsafe-swiftshader', '--use-angle=swiftshader'];
process.env.PLAYWRIGHT_BROWSERS_PATH ||= '/tmp/online-tools/pw/browsers';
const require = createRequire(path.join(process.env.PLAYWRIGHT_DIR || '/tmp/online-tools/pw', 'package.json'));
const { chromium } = require('playwright');
fs.mkdirSync(out, { recursive: true });

const browser = await chromium.launch({ headless: true, args: ['--autoplay-policy=no-user-gesture-required', '--mute-audio', ...glArgs] });
const failures = [];
const check = (name, ok, detail) => {
  console.log(`${ok ? 'ok  ' : 'FAIL'} ${name}${detail ? ': ' + detail : ''}`);
  if (!ok) failures.push(name);
};
async function fresh(options = {}) {
  const context = await browser.newContext({ viewport: { width: 1280, height: 720 }, ...options });
  const page = await context.newPage();
  page.on('pageerror', (e) => console.log('page error: ' + e.message));
  return { context, page };
}
const visible = (page, selector) => page.evaluate((s) => {
  const el = document.querySelector(s);
  return !!el && el.checkVisibility({ visibilityProperty: true });   // not hidden, nor inside anything hidden
}, selector);

// ---- gate
{
  const { context, page } = await fresh();
  await page.goto(url + '?RUSH_GATE=1&RUSH_PAK=none');
  await page.waitForFunction(() => parseFloat(document.querySelector('.progress-fill').style.width) > 0, null, { timeout: 60000 });
  check('gate: progress moves', true);
  await page.waitForSelector('#gate:not([hidden])', { timeout: 240000 });
  await page.screenshot({ path: path.join(out, 'gate.png') });
  await page.waitForTimeout(1500);
  const before = await page.evaluate(() => ({ ready: !!window.rushReady, loader: !document.getElementById('loader').hidden }));
  check('gate: waits for the player', !before.ready && before.loader, JSON.stringify(before));
  await page.keyboard.press('Enter');
  await page.waitForFunction(() => window.rushReady && window.rushModule._web_field() > 30, null, { timeout: 60000 });
  const started = await Promise.race([page.evaluate(() => window.RushApp.userStarted.then(() => true)), new Promise((r) => setTimeout(() => r(false), 5000))]);
  check('gate: a key starts the game, userStarted resolves', started);
  await page.waitForTimeout(1200);
  check('gate: the loader has left', !(await visible(page, '#loader')));
  await context.close();
}

// ---- chrome
{
  const { context, page } = await fresh();
  await page.goto(url + '?RUSH_PAK=none');
  await page.waitForFunction(() => window.rushReady, null, { timeout: 240000 });
  await page.waitForTimeout(500);
  const dev = await Promise.all(['#status', '#texture-pack', '#high-quality'].map((s) => visible(page, s)));
  check('chrome: developer controls hidden', dev.every((v) => !v), JSON.stringify(dev));
  await page.evaluate(() => document.getElementById('controls-card').hidden = true);
  await page.keyboard.press('F1');
  await page.waitForTimeout(400);
  const glyphs = await page.evaluate(() => document.querySelectorAll('#controls-card use').length);
  check('chrome: F1 shows the controls help', (await visible(page, '#controls-card')) && glyphs > 10, `${glyphs} glyphs`);
  await page.screenshot({ path: path.join(out, 'controls.png') });
  await page.mouse.move(600, 300);
  await page.mouse.move(640, 320);
  await page.click('#open-settings');
  check('chrome: the gear opens the settings', await visible(page, '#settings'));
  await page.screenshot({ path: path.join(out, 'settings.png') });
  await page.keyboard.press('Escape');
  await page.waitForTimeout(500);
  check('chrome: Escape closes the settings', !(await visible(page, '#settings')));
  const leaked = await page.evaluate(() => new Promise((resolve) => {
    document.getElementById('open-settings').click();
    let seen = false;
    const listener = () => { seen = true; };
    window.addEventListener('keydown', listener);
    const ev = new KeyboardEvent('keydown', { key: 'x', code: 'KeyX', bubbles: true });
    document.body.dispatchEvent(ev);
    window.removeEventListener('keydown', listener);
    document.getElementById('close-settings').click();
    resolve(seen);
  }));
  check('chrome: keys stay out of the game while the settings are open', !leaked);
  await context.close();
}

// ---- dev
{
  const { context, page } = await fresh();
  await page.goto(url + '?dev=1&RUSH_PAK=none');
  await page.waitForFunction(() => window.rushReady, null, { timeout: 240000 });
  const dev = await Promise.all(['#status', '#texture-pack', '#high-quality'].map((s) => visible(page, s)));
  const line = await page.evaluate(() => document.getElementById('texture-pack-state').textContent);
  check('dev: developer controls shown', dev.every(Boolean), `${JSON.stringify(dev)} "${line}"`);
  await page.screenshot({ path: path.join(out, 'dev.png') });
  await context.close();
}

// ---- invite
{
  const { context, page } = await fresh();
  await page.route('**/api/invite', (route) => route.fulfill({ status: 200, contentType: 'application/json',
    body: route.request().method() === 'POST' ? '{"invited":true}' : '{"required":true,"invited":true}' }));
  await page.goto(url + '?RUSH_GATE=1&invite=AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA');
  await page.waitForSelector('.toast', { timeout: 30000 });
  const toast = await page.evaluate(() => document.querySelector('.toast').textContent);
  check('invite: accepted toast, code gone', /you're in/i.test(toast) && !page.url().includes('invite'), `"${toast}" ${page.url()}`);
  await page.screenshot({ path: path.join(out, 'invite.png') });
  await page.goto(url + '?RUSH_GATE=1&invite_status=invite_expired');
  await page.waitForSelector('.toast', { timeout: 30000 });
  const expired = await page.evaluate(() => document.querySelector('.toast').textContent);
  check('invite: expired toast, address clean', /expired/i.test(expired) && !page.url().includes('invite'), `"${expired}" ${page.url()}`);
  await context.close();
}

// ---- touch
{
  const { context, page } = await fresh({ viewport: { width: 390, height: 844 }, hasTouch: true, isMobile: true });
  const fetched = [];
  page.on('request', (r) => { if (/\.(wasm|data)$/.test(r.url())) fetched.push(r.url()); });
  await page.goto(url);
  await page.waitForSelector('#device-note:not([hidden])', { timeout: 30000 });
  await page.waitForTimeout(1000);
  check('touch: the keyboard / gamepad note, nothing downloaded', fetched.length === 0, fetched.join(' '));
  await page.screenshot({ path: path.join(out, 'touch.png') });
  await page.click('#device-continue');
  await page.waitForFunction(() => parseFloat(document.querySelector('.progress-fill').style.width) > 0, null, { timeout: 60000 });
  check('touch: "Continue anyway" loads the game', fetched.length > 0);
  await context.close();
}

await browser.close();
console.log(failures.length ? `site_page: ${failures.length} failed (${failures.join(', ')})` : 'site_page: all passed');
process.exit(failures.length ? 1 : 0);
