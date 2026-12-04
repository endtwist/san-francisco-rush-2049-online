// tools/render2/ingame_fps.mjs — the game's frame rate with render2 drawing (RUSH_RENDER=wgpu) in Chrome on this machine (WebGPU, Metal):
// the recorded drive (tools/parity/record.sh's pad script) at one field per display frame, vsync and the frame-rate limit off (so a
// frame's time is the work of one: the game's field, its look, render2), the display frames' times between two fields measured in
// the page (requestAnimationFrame), render2's own GPU pass times at the end.
//   node tools/render2/ingame_fps.mjs --url http://127.0.0.1:8095/ --script drive.script --from 1300 --to 1600 [--w 1920 --h 1080]
//          [--vsync 1: with vsync and the limit, as a player sees it]
import { createRequire } from 'node:module';
import fs from 'node:fs';
import path from 'node:path';
const args = Object.fromEntries(process.argv.slice(2).reduce((acc, a, i, all) => (a.startsWith('--') ? [...acc, [a.slice(2), all[i + 1]]] : acc), []));
const require = createRequire(path.join(process.env.PLAYWRIGHT_DIR || '/tmp/online-tools/pw', 'package.json'));
const { chromium } = require('playwright');
const from = Number(args.from || 1300), to = Number(args.to || 1600), w = Number(args.w || 1920), h = Number(args.h || 1080);
const lines = fs.readFileSync(args.script, 'utf8').split('\n').filter((l) => l.trim() && !l.startsWith('#')).join(';');
const flags = ['--enable-unsafe-webgpu', '--enable-gpu', '--ignore-gpu-blocklist', '--use-angle=metal', '--enable-features=WebGPU', '--mute-audio'];
if (args.vsync !== '1') flags.push('--disable-gpu-vsync', '--disable-frame-rate-limit');
const browser = await chromium.launch({ headless: true, executablePath: '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome', args: flags });
const page = await (await browser.newContext({ viewport: { width: w, height: h }, deviceScaleFactor: 1 })).newPage();
await page.addInitScript((s) => { window.rushBootScriptLines = s; }, lines);
const q = new URLSearchParams({ RUSH_VENUE: 'track4', RUSH_HQ: '1', RUSH_FIXEDSTEP: '1', RUSH_PAK: '1:rumble', RUSH_AUTO_QUALITY: '0', RUSH_AUDIO: '0',
  RUSH_RENDER: 'wgpu', RUSH_WINDOW_SIZE: `${w}x${h}` });
if (args.query) for (const [k, v] of new URLSearchParams(args.query)) q.set(k, v);
await page.goto(args.url + '?' + q);
await page.waitForFunction(() => window.rushReady && window.rushModule, null, { timeout: 300000 });
// the game held until render2 has its scene (as tools/parity/replay.mjs)
await page.focus('canvas').catch(() => {});
await page.keyboard.press('KeyP');
await page.waitForFunction(() => globalThis.rushRender2 && globalThis.rushRender2.ready(), null, { timeout: 600000, polling: 500 });
await page.keyboard.press('KeyP');
const result = await page.evaluate(([from, to]) => new Promise((done) => {
  const field = () => window.rushModule._web_field();
  const times = [];
  let last = 0, r2at = null;
  const tick = (t) => {
    const f = field();
    if (f >= from) {
      if (last) times.push(t - last);
      if (r2at === null) { r2at = globalThis.rushRender2.stats().r2; }
      last = t;
    }
    if (f >= to) {
      const s = [...times].sort((a, b) => a - b);
      const mean = times.reduce((a, b) => a + b, 0) / times.length;
      done({ fields: [from, to], frames: times.length, mean_ms: mean, fps: 1000 / mean, p50_ms: s[Math.floor(s.length * 0.5)],
             p95_ms: s[Math.floor(s.length * 0.95)], p99_ms: s[Math.floor(s.length * 0.99)], max_ms: s[s.length - 1],
             render2_frames: globalThis.rushRender2.stats().r2 - r2at, gpu_passes_ms: globalThis.rushRender2.passTimes() });
      return;
    }
    requestAnimationFrame(tick);
  };
  requestAnimationFrame(tick);
}), [from, to]);
result.gpu = await page.evaluate(() => { try { return navigator.gpu ? 'webgpu' : 'none'; } catch (e) { return 'unknown'; } });
result.vsync = args.vsync === '1';
result.size = [w, h];
console.log(JSON.stringify(result, null, 1));
if (args.out) fs.writeFileSync(args.out, JSON.stringify(result, null, 1));
await browser.close();
