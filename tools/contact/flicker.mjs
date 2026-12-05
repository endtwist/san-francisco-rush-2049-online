// tools/contact/flicker.mjs -- depth fights seen as flicker: the recorded drive (tools/parity/replay.mjs's set-up) held still at a game
// field (the quick start's P pauses the race, render2 keeps drawing the same scene from the same camera), then N of render2's frames
// in a row as PNGs: a surface fighting another flips between them where nothing moves (tools/contact/flicker.py measures it).
//   node tools/contact/flicker.mjs --url http://127.0.0.1:8097/ --script drive.script --fields 1207,1429 --frames 12 --out DIR
import { createRequire } from 'node:module';
import fs from 'node:fs';
import path from 'node:path';
const args = Object.fromEntries(process.argv.slice(2).reduce((acc, a, i, all) => (a.startsWith('--') ? [...acc, [a.slice(2), all[i + 1]]] : acc), []));
const require = createRequire(path.join(process.env.PLAYWRIGHT_DIR, 'package.json'));
const { chromium } = require('playwright');
const out = args.out; fs.mkdirSync(out, { recursive: true });
const fields = args.fields.split(',').map(Number), frames = Number(args.frames || 12);
const lines = fs.readFileSync(args.script, 'utf8').split('\n').filter((l) => l.trim() && !l.startsWith('#')).join(';');
const w = Number(args.w || 1920), h = Number(args.h || 1080);
const q = new URLSearchParams({ RUSH_VENUE: 'track4', RUSH_HQ: '1', RUSH_FIXEDSTEP: '1', RUSH_PAK: '1:rumble', RUSH_AUTO_QUALITY: '0', RUSH_AUDIO: '0',
  RUSH_WINDOW_SIZE: `${w}x${h}`, RUSH_RENDER: 'wgpu' });
if (args.query) for (const [k, v] of new URLSearchParams(args.query)) q.set(k, v);
const browser = await chromium.launch({ headless: true, executablePath: '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome',
  args: ['--enable-unsafe-webgpu', '--enable-gpu', '--ignore-gpu-blocklist', '--use-angle=metal', '--enable-features=WebGPU', '--mute-audio'] });
const page = await (await browser.newContext({ viewport: { width: w, height: h }, deviceScaleFactor: 1 })).newPage();
await page.addInitScript((s) => { window.rushBootScriptLines = s; }, lines);
await page.goto(args.url + '?' + q);
await page.waitForFunction(() => window.rushReady && window.rushModule, null, { timeout: 300000 });
const field = () => page.evaluate(() => window.rushModule._web_field());
await page.focus('canvas').catch(() => {});
await page.keyboard.press('KeyP');
await page.waitForFunction(() => globalThis.rushRender2 && globalThis.rushRender2.ready(), null, { timeout: 600000, polling: 500 });
await page.keyboard.press('KeyP');
const grab = () => page.evaluate(() => new Promise((res) => requestAnimationFrame(() => requestAnimationFrame(() => {
  const c = [...document.querySelectorAll('canvas')].find((x) => x.style.visibility === 'visible' && x.width > 0) || document.querySelector('canvas');
  res(c.toDataURL('image/png'));
}))));
for (const f of fields) {
  await page.waitForFunction((f) => window.rushModule._web_field() >= f - 1, f, { timeout: 1800000, polling: 4 });
  await page.keyboard.press('KeyP');
  const at = await field();
  await page.waitForTimeout(1500);
  for (let k = 0; k < frames; k++) {
    const d = await grab();
    fs.writeFileSync(path.join(out, `f${f}_${String(k).padStart(2, '0')}.png`), Buffer.from(d.split(',')[1], 'base64'));
  }
  console.log(`[flicker] field ${f}: held at ${at}, ${frames} frames`);
  await page.keyboard.press('KeyP');
}
await browser.close();
