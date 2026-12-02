// web/test/quality_governor.mjs -- the frame governor (web/shell/shell.js) on a machine that runs high quality: it stays high quality
// through a one-off slow stretch and a hidden tab's, across a reload; a kept "high quality off" of an older release is dropped; a
// sustained slow frame cost still steps down and is kept; Enhanced picked in the settings wins over it. Single player, headless Chromium.
//
//   web/serve.py &
//   node web/test/quality_governor.mjs [--url http://localhost:8049/] [--gl metal|swiftshader] [--out DIR]
//
// The slow frames are made by the test: the instance's web_frame is wrapped so that each frame also spins for --spin-ms (default 20,
// over the governor's 14 ms frame cost line). Writes <out>/report.json. Exit 0 when every check passes.
import { createRequire } from 'node:module';
import fs from 'node:fs';
import path from 'node:path';

const args = Object.fromEntries(process.argv.slice(2).reduce((acc, a, i, all) => (a.startsWith('--') ? [...acc, [a.slice(2), all[i + 1]]] : acc), []));
const url = (args.url || 'http://localhost:8049/') + '?RUSH_GATE=0&RUSH_PAK=none';
const out = args.out || '/tmp/online-e2e/quality';
const spinMs = Number(args['spin-ms'] || 20);
const glArgs = args.gl === 'swiftshader' ? ['--enable-unsafe-swiftshader', '--use-angle=swiftshader'] : ['--use-angle=metal', '--ignore-gpu-blocklist', '--enable-gpu'];
process.env.PLAYWRIGHT_BROWSERS_PATH ||= '/tmp/online-tools/pw/browsers';
const require = createRequire(path.join(process.env.PLAYWRIGHT_DIR || '/tmp/online-tools/pw', 'package.json'));
const { chromium } = require('playwright');
fs.mkdirSync(out, { recursive: true });

const KEY = 'rush2049-auto-quality';
const browser = await chromium.launch({ headless: true, args: ['--autoplay-policy=no-user-gesture-required', '--mute-audio', ...glArgs] });
const report = { checks: [], ok: false };
const check = (name, ok, detail) => {
  console.log(`${ok ? 'ok  ' : 'FAIL'} ${name}${detail !== undefined ? ': ' + JSON.stringify(detail) : ''}`);
  report.checks.push({ name, ok, detail });
};
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const context = await browser.newContext({ viewport: { width: 1280, height: 720 } });
const page = await context.newPage();
page.on('console', (m) => { if (/\[quality\]/.test(m.text())) console.log('page: ' + m.text()); });
page.on('pageerror', (e) => console.log('page error: ' + e.message));

async function load(reload) {
  if (reload) await page.reload(); else await page.goto(url);
  await page.waitForFunction(() => window.rushReady && window.rushModule._web_field() > 60, null, { timeout: 240000 });
}
const quality = () => page.evaluate((key) => {
  const g = window.rushGovernor;
  let stored = null;
  try { stored = localStorage.getItem(key); } catch (e) { /* none */ }
  return { level: g.level, hqOff: g.hqOff, storedLow: g.storedLow, dropped: g.dropped, steps: g.steps, highQuality: g.highQuality(), stored };
}, KEY);
/** Every frame of the running instance costs spinMs more for ms (its work, as the governor measures it). */
const slowFor = (ms) => page.evaluate(async ([spin, ms]) => {
  const m = window.rushModule;
  const frame = m._web_frame;
  m._web_frame = (...a) => { const end = performance.now() + spin; while (performance.now() < end); return frame(...a); };
  await new Promise((r) => setTimeout(r, ms));
  m._web_frame = frame;
}, [spinMs, ms]);

try {
  // 1. a kept "high quality off" of an older release (the plain 'low') is dropped at load: high quality again
  await load(false);
  await page.evaluate((key) => localStorage.setItem(key, 'low'), KEY);
  await load(true);
  let q = await quality();
  check('an older release\'s kept "low" is dropped', q.dropped === 'low' && q.stored === null && !q.storedLow && !q.hqOff && q.highQuality, q);

  // 2. a one-off slow stretch (6 s of slow frames: under the governor's 10 s sustained) steps nothing down, and a reload is high quality
  await sleep(5000);   // past the warm-up
  await slowFor(6000);
  await sleep(3000);
  q = await quality();
  check('a 6 s slow stretch steps nothing down', q.level === 0 && q.stored === null, q);
  await load(true);
  q = await quality();
  check('high quality after a reload that follows the slow stretch', !q.hqOff && q.highQuality && q.stored === null, q);

  // 3. a hidden tab's slow frames do not count (12 s of them, which would be sustained)
  await sleep(5000);
  await page.evaluate(() => {
    Object.defineProperty(document, 'visibilityState', { configurable: true, get: () => 'hidden' });
    document.dispatchEvent(new Event('visibilitychange'));
  });
  await slowFor(12000);
  await page.evaluate(() => {
    delete document.visibilityState;
    document.dispatchEvent(new Event('visibilitychange'));
  });
  await sleep(2000);
  q = await quality();
  check('a hidden tab\'s slow frames step nothing down', q.level === 0 && q.stored === null, q);

  // 4. a sustained slow frame cost (16 s) steps high quality off, kept for the next visit with this release's version
  await sleep(5000);
  await slowFor(16000);
  q = await quality();
  const rec = q.stored ? JSON.parse(q.stored) : null;
  check('a sustained slow frame cost steps high quality off and keeps it', q.level === 2 && rec && rec.v === 2 && typeof rec.at === 'number', q);
  await load(true);
  q = await quality();
  check('the next load runs with high quality off', q.storedLow && q.hqOff && !q.highQuality, q);
  await page.screenshot({ path: path.join(out, 'settings_reduced_before.png') });
  await page.evaluate(() => window.RushSite.openSettings());   // the gear's own action (it shows over the game on pointer movement)
  await sleep(400);
  const note = await page.textContent('#graphics-note');
  await page.screenshot({ path: path.join(out, 'settings_reduced.png') });
  check('the settings say the graphics run reduced', /reduced/i.test(note || ''), note);

  // 5. Enhanced picked in the settings wins: the kept record goes, a restart is offered, the next load is high quality
  await page.evaluate(() => document.querySelector('[data-graphics="enhanced"]').click());
  const restart = await page.evaluate(() => !document.getElementById('graphics-restart').hidden);
  q = await quality();
  check('Enhanced picked: the kept "off" is gone and a restart is offered', restart && q.stored === null, { restart, stored: q.stored });
  await load(true);
  await sleep(5000);
  await slowFor(16000);
  q = await quality();
  check('Enhanced picked: high quality, and a sustained slow stretch does not turn it off', q.highQuality && !q.hqOff && q.stored === null, q);
} catch (e) {
  check('run', false, String(e.message || e));
}
report.ok = report.checks.every((c) => c.ok);
fs.writeFileSync(path.join(out, 'report.json'), JSON.stringify(report, null, 2));
console.log(report.ok ? 'PASS' : 'FAIL');
await browser.close();
process.exit(report.ok ? 0 : 1);
