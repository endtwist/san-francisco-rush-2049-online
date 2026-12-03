// tools/parity/replay.mjs — the recorded drive (tools/parity/record.c's pad script) played back by the game's web build in headless
// Chrome, fixed step (one field per frame: the same race every run), captured at the same game fields (RUSH_SHOT_FIELDS):
//   --mode gl   the game's renderer, high quality, the original N64 track (RUSH_REBUILD=0): the reference; gl_f<field>.png
//   --mode r2   render2 (RUSH_RENDER=wgpu): r2_f<field>.png (render2's own canvas, the HUD in it) and r2_f<field>.json (the camera, the
//               cars as render2 placed them and their contact with the rebuilt ground: render2/web/r2_game.js shot()); stats.json
//               (r2_game.js stats: who drew the player's car, clipEye / clipCar)
//   node tools/parity/replay.mjs --url http://127.0.0.1:8095/ --mode r2 --script drive.script --fields 3000:30:400 --out DIR
// Runs on the page the given server serves; the build needs the parity hooks (RUSH_SHOT_FIELDS, window.rushBootScriptLines, shot()).
import { createRequire } from 'node:module';
import fs from 'node:fs';
import path from 'node:path';
const args = Object.fromEntries(process.argv.slice(2).reduce((acc, a, i, all) => (a.startsWith('--') ? [...acc, [a.slice(2), all[i + 1]]] : acc), []));
const require = createRequire('/tmp/online-tools/pw/package.json');
const { chromium } = require('playwright');
const out = args.out || '.';
fs.mkdirSync(out, { recursive: true });
const mode = args.mode || 'gl';
const [first, step, count] = args.fields.split(':').map(Number);
const lines = fs.readFileSync(args.script, 'utf8').split('\n').filter((l) => l.trim() && !l.startsWith('#')).join(';');
const w = Number(args.w || 1280), h = Number(args.h || 720);
const q = new URLSearchParams({ RUSH_VENUE: 'track4', RUSH_HQ: '1', RUSH_FIXEDSTEP: '1', RUSH_PAK: 'none', RUSH_AUTO_QUALITY: '0', RUSH_AUDIO: '0',
  RUSH_SHOT_FIELDS: `${first}:${step}:${count}`, RUSH_WINDOW_SIZE: `${w}x${h}` });
if (mode === 'gl') { q.set('RUSH_REBUILD', '0'); q.set('RUSH_DRESS', '0'); } else q.set('RUSH_RENDER', 'wgpu');   // the reference: the original track, undressed
if (args.query) for (const [k, v] of new URLSearchParams(args.query)) q.set(k, v);
const browser = await chromium.launch({ headless: true, executablePath: '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome',
  args: ['--enable-unsafe-webgpu', '--enable-gpu', '--ignore-gpu-blocklist', '--use-angle=metal', '--enable-features=WebGPU',
         '--autoplay-policy=no-user-gesture-required', '--mute-audio'] });
const page = await (await browser.newContext({ viewport: { width: w, height: h }, deviceScaleFactor: 1 })).newPage();
await page.addInitScript((s) => { window.rushBootScriptLines = s; }, lines);
const log = [];
page.on('console', (m) => { log.push(m.text()); if (/error|abort|PAGEERROR/i.test(m.text())) console.log('page: ' + m.text().slice(0, 300)); });
page.on('pageerror', (e) => { log.push('PAGEERROR ' + e.message); console.log('page error: ' + e.message); });
await page.goto(args.url + '?' + q);
let gl = 0, r2 = 0;
const t0 = Date.now(), deadline = t0 + Number(args.timeout || 2400) * 1000;
while (Date.now() < deadline) {
  let got;
  try {
    got = await page.evaluate(() => {
      const a = (window.rushShots || []).splice(0).map((s) => ({ name: s.name, field: s.field, png: Array.from(s.png) }));
      const b = (globalThis.rushR2Shots || []).splice(0).map((s) => ({ ...s, png: Array.from(s.png) }));
      return { a, b };
    });
  } catch (e) { console.log('page gone: ' + e.message); break; }
  for (const s of got.a) {
    if (!/^f\d+\.png$/.test(s.name)) continue;
    // the game's canvas: the whole picture in gl mode; in r2 mode the picture wherever render2 does not draw (outside the stretch,
    // unless RUSH_RENDER2_TRACK=1), the HUD alone where it does
    fs.writeFileSync(path.join(out, (mode === 'gl' ? 'gl_' : 'r2gl_') + s.name), Buffer.from(s.png));
    gl++;
  }
  for (const s of got.b) {
    const base = 'r2_' + s.name.replace(/\.png$/, '');
    fs.writeFileSync(path.join(out, base + '.png'), Buffer.from(s.png));
    const { png, ...info } = s;
    fs.writeFileSync(path.join(out, base + '.json'), JSON.stringify(info));
    r2++;
  }
  if (gl >= count) { if (mode === 'gl') break; await page.waitForTimeout(1500); if (!got.b.length) break; }
  await page.waitForTimeout(250);
}
const stats = await page.evaluate(() => (globalThis.rushRender2 ? globalThis.rushRender2.stats() : null)).catch(() => null);
fs.writeFileSync(path.join(out, `stats_${mode}.json`), JSON.stringify({ mode, captured: gl, render2_frames: r2, wanted: count, seconds: (Date.now() - t0) / 1000, stats }, null, 1));
fs.writeFileSync(path.join(out, `console_${mode}.log`), log.join('\n') + '\n');
console.log(`[replay] ${mode}: ${gl} of ${count} frames (render2 drew ${r2}) in ${((Date.now() - t0) / 1000).toFixed(0)} s`);
await browser.close();
process.exit(gl >= count ? 0 : 1);
