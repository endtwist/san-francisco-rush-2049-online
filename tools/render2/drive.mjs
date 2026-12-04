// tools/render2/drive.mjs — the game page driven by hand-style keyboard input (no autopilot) with render2 on: full throttle with
// weaving, wall scrapes, hard steering into the scenery (crashes, respawns), braking and reversing, for --seconds; every --every ms a
// screenshot (a frame strip in --out) and, at the end, render2's per-frame count of who drew the player's car (r2_game.js stats:
// render2 frames with the car drawn / missing, frames the game's own renderer drew).
//   node tools/render2/drive.mjs --url http://127.0.0.1:8094/ --query 'RUSH_VENUE=track4&RUSH_HQ=1&RUSH_RENDER=wgpu' --out DIR [--seconds 120]
import { createRequire } from 'node:module';
import fs from 'node:fs';
import path from 'node:path';
const args = Object.fromEntries(process.argv.slice(2).reduce((acc, a, i, all) => (a.startsWith('--') ? [...acc, [a.slice(2), all[i + 1]]] : acc), []));
const require = createRequire(path.join(process.env.PLAYWRIGHT_DIR || '/tmp/online-tools/pw', 'package.json'));
const { chromium } = require('playwright');
const out = args.out || '.';
fs.mkdirSync(out, { recursive: true });
const browser = await chromium.launch({ headless: args.headed !== '1', executablePath: '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome',
  args: ['--enable-unsafe-webgpu', '--enable-gpu', '--ignore-gpu-blocklist', '--use-angle=metal', '--enable-features=WebGPU',
         '--autoplay-policy=no-user-gesture-required', '--mute-audio'] });
const page = await (await browser.newContext({ viewport: { width: Number(args.w || 1280), height: Number(args.h || 720) }, deviceScaleFactor: 1 })).newPage();
const log = [];
page.on('console', (m) => { log.push(m.text()); if (/error|abort|missing|\[drive\]/i.test(m.text())) console.log('page: ' + m.text().slice(0, 300)); });
page.on('pageerror', (e) => { log.push('PAGEERROR ' + e.message); console.log('page error: ' + e.message); });
await page.goto(args.url + '?' + args.query + '&RUSH_PAK=none');
// wait for the race (render2 drawing frames)
const t0 = Date.now();
while (Date.now() - t0 < 300000) {
  const n = await page.evaluate(() => (globalThis.rushRender2 && globalThis.rushRender2.stats ? globalThis.rushRender2.stats().r2 : -1)).catch(() => 0);
  if (n > 30) break;
  if (n === -1 && Date.now() - t0 > Number(args.wait || 60) * 1000) break;   // a build without the stats (before): by time
  await page.waitForTimeout(500);
}
const statsOf = () => page.evaluate(() => (globalThis.rushRender2 && globalThis.rushRender2.stats ? globalThis.rushRender2.stats() : {}));
await page.evaluate(() => globalThis.rushRender2 && globalThis.rushRender2.resetStats && globalThis.rushRender2.resetStats());
const seconds = Number(args.seconds || 120), every = Number(args.every || 400);
const keyboard = page.keyboard;
let held = new Set();
const hold = async (keys) => {
  for (const k of [...held]) if (!keys.includes(k)) { await keyboard.up(k); held.delete(k); }
  for (const k of keys) if (!held.has(k)) { await keyboard.down(k); held.add(k); }
};
// a script of driving styles, cycled: [ms, keys]
const plan = [
  [2500, ['ArrowUp']], [600, ['ArrowUp', 'ArrowLeft']], [500, ['ArrowUp', 'ArrowRight']], [1800, ['ArrowUp', 'ArrowLeft']],   // into the left wall
  [1500, ['ArrowUp']], [2200, ['ArrowUp', 'ArrowRight']],                                                                       // across, scrape right
  [1200, ['ArrowDown']], [1500, ['ArrowDown', 'ArrowLeft']],                                                                    // brake, reverse
  [3000, ['ArrowUp']], [400, ['ArrowUp', 'ArrowLeft']], [400, ['ArrowUp', 'ArrowRight']], [400, ['ArrowUp', 'ArrowLeft']],
  [2500, ['ArrowUp', 'ArrowRight']], [800, []], [2500, ['ArrowUp']],
];
const start = Date.now();
let step = 0, nextShot = start, shot = 0, stepEnd = start + plan[0][0];
await hold(plan[0][1]);
const samples = [];
while (Date.now() - start < seconds * 1000) {
  const now = Date.now();
  if (now >= stepEnd) { step = (step + 1) % plan.length; stepEnd = now + plan[step][0]; await hold(plan[step][1]); }
  if (now >= nextShot) {
    nextShot += every;
    const name = `drive_${String(shot).padStart(4, '0')}.png`;
    await page.screenshot({ path: path.join(out, name) });
    const s = await statsOf();
    samples.push({ shot: name, t: now - start, keys: plan[step][1].join('+'), ...s });
    shot++;
  }
  await page.waitForTimeout(30);
}
await hold([]);
const stats = await statsOf();
fs.writeFileSync(path.join(out, 'samples.json'), JSON.stringify(samples, null, 1));
fs.writeFileSync(path.join(out, 'console.log'), log.join('\n') + '\n');
console.log('[drive] ' + JSON.stringify(stats));
await browser.close();
process.exit(0);
