// web/test/title_start.mjs -- the web build starts on the game's own title (web/build.sh WEB_START_AT_TITLE, game/boot/boot_frontend.c
// fe_startup_screen): no MIDWAY legal screen. One page load in headless Chromium: the front end's state is sampled every frame from power-on;
// it must reach the title (state 0x40000000, then 4: "PRESS START" over the city art) with the start-up screen (state 2) up for at most a
// few frames, and with no key the game must go on to its attract demo (state 8) as it does after the title.
//
//   web/serve.py &
//   node web/test/title_start.mjs [--url http://localhost:8049/] [--gl metal|swiftshader] [--out DIR]
//
// Writes <out>/title.png (the title) and <out>/attract.png. Exit 0 when every check passes.
import { createRequire } from 'node:module';
import fs from 'node:fs';
import path from 'node:path';

const args = Object.fromEntries(process.argv.slice(2).reduce((acc, a, i, all) => (a.startsWith('--') ? [...acc, [a.slice(2), all[i + 1]]] : acc), []));
const url = (args.url || 'http://localhost:8049/') + '?RUSH_GATE=0';
const out = args.out || '/tmp/online-e2e/title';
const glArgs = args.gl === 'swiftshader' ? ['--enable-unsafe-swiftshader', '--use-angle=swiftshader'] : ['--use-angle=metal', '--ignore-gpu-blocklist', '--enable-gpu'];
process.env.PLAYWRIGHT_BROWSERS_PATH ||= '/tmp/online-tools/pw/browsers';
const require = createRequire(path.join(process.env.PLAYWRIGHT_DIR || '/tmp/online-tools/pw', 'package.json'));
const { chromium } = require('playwright');
fs.mkdirSync(out, { recursive: true });

const browser = await chromium.launch({ headless: true, args: ['--autoplay-policy=no-user-gesture-required', '--mute-audio', ...glArgs] });
const page = await (await browser.newContext({ viewport: { width: 1280, height: 720 } })).newPage();
page.on('pageerror', (e) => console.log('page error: ' + e.message));
const failures = [];
const check = (name, ok, detail) => {
  console.log(`${ok ? 'ok  ' : 'FAIL'} ${name}${detail !== undefined ? ': ' + JSON.stringify(detail) : ''}`);
  if (!ok) failures.push(name);
};
// every frame's front-end state from the first one on (the page's own frames: one rAF callback after the game's)
await page.addInitScript(() => {
  window.titleStates = [];
  const sample = () => {
    const m = window.rushModule;
    if (m && m._web_game_state) {
      const st = m._web_game_state() >>> 0, field = m._web_field();
      const last = window.titleStates[window.titleStates.length - 1];
      if (!last || last.state !== st) window.titleStates.push({ state: st, field, frames: 1 }); else last.frames++;
    }
    requestAnimationFrame(sample);
  };
  requestAnimationFrame(sample);
});
await page.goto(url);
await page.waitForFunction(() => window.titleStates.some((s) => s.state === 4), null, { timeout: 240000 });
await page.waitForTimeout(1500);   // the title's fly-in
await page.screenshot({ path: path.join(out, 'title.png') });
const states = await page.evaluate(() => window.titleStates);
const startup = states.filter((s) => s.state === 2).reduce((n, s) => n + s.frames, 0);
const title = states.find((s) => s.state === 4);
check('the start-up screen (MIDWAY) is skipped', startup <= 3, { startupFrames: startup });
check('the title comes up', !!title, { atField: title?.field });
check('the title comes up within 2 s of the first field', title && title.field < 120, { atField: title?.field });
// no key: the attract demo after the title (fe_after_title_screen's 5 s), as at a power-on that showed the MIDWAY screen first
await page.waitForFunction(() => window.titleStates.some((s) => s.state === 8), null, { timeout: 60000 }).catch(() => {});
const attract = (await page.evaluate(() => window.titleStates)).find((s) => s.state === 8);
check('the attract demo follows the title', !!attract, { atField: attract?.field });
await page.waitForTimeout(4000);
await page.screenshot({ path: path.join(out, 'attract.png') });
console.log('states: ' + (await page.evaluate(() => window.titleStates)).map((s) => `0x${s.state.toString(16)}@${s.field}x${s.frames}`).join(' '));
await browser.close();
console.log(failures.length ? 'FAIL' : 'PASS');
process.exit(failures.length ? 1 : 0);
