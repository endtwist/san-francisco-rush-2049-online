// web/test/browser_capture.mjs -- runs the web build in headless Chromium and saves the frames it captures.
//
//   node web/test/browser_capture.mjs --url http://localhost:8049/ --query 'RUSH_SHOT=600:attract.png' --out DIR [--timeout 300] [--gl metal]
//
// Needs Playwright (PLAYWRIGHT_DIR: the folder whose node_modules holds it, default /tmp/online-tools/pw) and its Chromium
// (PLAYWRIGHT_BROWSERS_PATH, default /tmp/online-tools/pw/browsers). The page runs with RUSH_FIXEDSTEP=1 (one field per display
// frame) so a frame number names the same game field on every run; the captures are the page's own (web/src/web_main.c RUSH_SHOT:
// the WebGL framebuffer read back after the frame is drawn). Exit 0 when every requested capture arrived.
import { createRequire } from 'node:module';
import fs from 'node:fs';
import path from 'node:path';

const args = Object.fromEntries(process.argv.slice(2).reduce((acc, a, i, all) => (a.startsWith('--') ? [...acc, [a.slice(2), all[i + 1]]] : acc), []));
const url = args.url || 'http://localhost:8049/';
const query = args.query || '';
const out = args.out || '.';
const timeoutS = Number(args.timeout || 300);
process.env.PLAYWRIGHT_BROWSERS_PATH ||= '/tmp/online-tools/pw/browsers';
const require = createRequire(path.join(process.env.PLAYWRIGHT_DIR || '/tmp/online-tools/pw', 'package.json'));
const { chromium } = require('playwright');

const wanted = (new URLSearchParams(query).get('RUSH_SHOT') || '').split(',').filter(Boolean).map((s) => s.split(':')[1].split('/').pop());
fs.mkdirSync(out, { recursive: true });

// --gl metal: the GPU (ANGLE on Metal) instead of SwiftShader, for large high-quality captures
const glArgs = args.gl === 'metal' ? ['--use-angle=metal', '--ignore-gpu-blocklist', '--enable-gpu'] : ['--enable-unsafe-swiftshader', '--use-angle=swiftshader'];
const browser = await chromium.launch({ headless: true, args: ['--autoplay-policy=no-user-gesture-required', '--mute-audio', ...glArgs] });
const page = await browser.newPage({ viewport: { width: 800, height: 640 } });
const log = [];
page.on('console', (m) => { log.push(m.text()); if (/error|abort|failed|\[shot\]|\[gl\]|\[boot\]|\[audio\]/i.test(m.text())) console.log('page: ' + m.text()); });
page.on('pageerror', (e) => { log.push('PAGEERROR ' + e.message); console.log('page error: ' + e.message); });
const sep = query ? (url.includes('?') ? '&' : '?') : '';
const full = url + sep + query + (query.includes('RUSH_FIXEDSTEP') ? '' : (query ? '&' : (url.includes('?') ? '&' : '?')) + 'RUSH_FIXEDSTEP=1');
const t0 = Date.now();
await page.goto(full);
let saved = 0;
const deadline = t0 + timeoutS * 1000;
while (Date.now() < deadline) {
  const shots = await page.evaluate(() => (window.rushShots || []).map((s) => ({ name: s.name, frame: s.frame, field: s.field, png: Array.from(s.png) })));
  for (const s of shots.slice(saved)) {
    const file = path.join(out, s.name);
    fs.writeFileSync(file, Buffer.from(s.png));
    console.log(`saved ${file} (display frame ${s.frame}, game field ${s.field}, ${((Date.now() - t0) / 1000).toFixed(1)} s)`);
  }
  saved = shots.length;
  if (saved >= wanted.length) break;
  await page.waitForTimeout(500);
}
const fps = await page.evaluate(() => window.rushReady ? window.rushModule._web_field() : -1);
console.log(`field at the end: ${fps}; ${((Date.now() - t0) / 1000).toFixed(1)} s`);
fs.writeFileSync(path.join(out, 'console.log'), log.join('\n') + '\n');
await browser.close();
process.exit(saved >= wanted.length ? 0 : 1);
