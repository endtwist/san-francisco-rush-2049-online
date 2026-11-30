// web/test/frame_time.mjs -- the browser's per-frame time of the single-player race: Chromium with the GPU (ANGLE on Metal) or
// SwiftShader, headed or headless. The quick start drives the game's menus to a race; once the race runs, every _web_frame call is
// timed (the game's frame: simulation fields and the WebGL drawing) together with the display refresh interval (requestAnimationFrame).
//
//   node web/test/frame_time.mjs --url http://localhost:8049/ [--gl metal|swiftshader] [--headed 1] [--frames 600] [--pack DIR]
//        [--hq 1|0] [--car N]
//
// --pack: a pack (tools/remaster/build_pack.sh) in the page's store first, as "Choose folder…" keeps it; --hq: the page's high
// quality (?RUSH_HQ); --car: the quick start's car (default 2).
//
// Prints one JSON line: the GL renderer, frame time mean / p50 / p95 / p99 / max (ms), refresh interval mean / p95 (ms).
import { createRequire } from 'node:module';
import path from 'node:path';
import { packFiles, storePack } from './pack_store.mjs';

const args = Object.fromEntries(process.argv.slice(2).reduce((acc, a, i, all) => (a.startsWith('--') ? [...acc, [a.slice(2), all[i + 1]]] : acc), []));
const url = args.url || 'http://localhost:8049/';
const gl = args.gl || 'metal';
const headed = args.headed === '1';
const frames = Number(args.frames || 600);
process.env.PLAYWRIGHT_BROWSERS_PATH ||= '/tmp/online-tools/pw/browsers';
const require = createRequire(path.join(process.env.PLAYWRIGHT_DIR || '/tmp/online-tools/pw', 'package.json'));
const { chromium } = require('playwright');

const glArgs = gl === 'swiftshader' ? ['--enable-unsafe-swiftshader', '--use-angle=swiftshader'] : ['--use-angle=metal', '--ignore-gpu-blocklist', '--enable-gpu'];
const browser = await chromium.launch({ headless: !headed, args: ['--autoplay-policy=no-user-gesture-required', ...glArgs] });
const page = await browser.newPage({ viewport: { width: 800, height: 640 } });
page.on('pageerror', (e) => console.error('page error: ' + e.message));
if (args.pack) await storePack(page, url, packFiles(args.pack));
const q = new URLSearchParams({ RUSH_VENUE: 'track1', RUSH_CAR: args.car || '2', RUSH_PAK: 'none' });
if (args.hq === '1' || args.hq === '0') q.set('RUSH_HQ', args.hq);
await page.goto(url + '?' + q.toString());
const renderer = await page.evaluate(() => {
  const c = document.createElement('canvas').getContext('webgl2');
  const ext = c && c.getExtension('WEBGL_debug_renderer_info');
  return c ? (ext ? c.getParameter(ext.UNMASKED_RENDERER_WEBGL) : c.getParameter(c.RENDERER)) : 'no webgl2';
});
await page.waitForFunction(() => window.rushModule && window.rushModule._web_field() > 2400, null, { timeout: 600000, polling: 500 });
const r = await page.evaluate((n) => new Promise((resolve) => {
  const m = window.rushModule;
  const inner = m._web_frame.bind(m);
  const work = [], refresh = [];
  let last = 0;
  m._web_frame = () => {
    const t = performance.now();
    if (last) refresh.push(t - last);
    last = t;
    inner();
    work.push(performance.now() - t);
    if (work.length === n) { m._web_frame = inner; resolve({ work, refresh, field: m._web_field() }); }
  };
}), frames);
const stats = (xs) => { const s = [...xs].sort((a, b) => a - b); const q = (p) => s[Math.min(s.length - 1, Math.floor(p * s.length))]; return { mean: +(s.reduce((a, b) => a + b, 0) / s.length).toFixed(2), p50: +q(0.5).toFixed(2), p95: +q(0.95).toFixed(2), p99: +q(0.99).toFixed(2), max: +s[s.length - 1].toFixed(2) }; };
console.log(JSON.stringify({ gl, headed, renderer, pack: args.pack || null, hq: args.hq ?? null, frames, endField: r.field, frameMs: stats(r.work), refreshMs: stats(r.refresh) }));
await browser.close();
