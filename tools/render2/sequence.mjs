// tools/render2/sequence.mjs — a moving camera through the rebuilt stretch in render2's viewer, frame by frame (the viewer's ?seq mode:
// TAA and the reflections' history run as in play), each frame saved; then the frame-to-frame change over the road (the lower
// half of the picture), a measure of sparkle: a still-looking surface that flickers changes from frame to frame more than the
// camera's motion alone makes it.
//   node tools/render2/sequence.mjs --url http://127.0.0.1:8093/render2/web/viewer.html --seq f1600_straight,f1750_wide,90 --out DIR [--set reflection_resolve:0]
import { createRequire } from 'node:module';
import { execFileSync } from 'node:child_process';
import fs from 'node:fs';
import path from 'node:path';
const args = Object.fromEntries(process.argv.slice(2).reduce((acc, a, i, all) => (a.startsWith('--') ? [...acc, [a.slice(2), all[i + 1]]] : acc), []));
const require = createRequire(path.join(process.env.PLAYWRIGHT_DIR || '/tmp/online-tools/pw', 'package.json'));
const { chromium } = require('playwright');
const out = args.out || '.';
fs.mkdirSync(out, { recursive: true });
const w = Number(args.w || 1280), h = Number(args.h || 720);
const browser = await chromium.launch({ headless: true, executablePath: '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome',
  args: ['--enable-unsafe-webgpu', '--enable-gpu', '--ignore-gpu-blocklist', '--use-angle=metal', '--enable-features=WebGPU'] });
const page = await (await browser.newContext({ viewport: { width: w, height: h }, deviceScaleFactor: 1 })).newPage();
page.on('console', (m) => { if (/error/i.test(m.text())) console.log('page: ' + m.text()); });
await page.goto(`${args.url}?w=${w}&h=${h}&quiet=1&seq=${args.seq}${args.set ? '&set=' + args.set : ''}`);
const deadline = Date.now() + 240000;
while (Date.now() < deadline && !(await page.evaluate(() => window.r2State === 'seq'))) await page.waitForTimeout(500);
const n = Number(args.seq.split(',')[2]);
for (let i = 0; i < 30; i++) await page.evaluate(() => window.r2Seq(0));   // history settles at the first camera
const files = [];
for (let i = 0; i < n; i++) {
  await page.evaluate((k) => window.r2Seq(k), i);
  const f = path.join(out, `seq_${String(i).padStart(3, '0')}.png`);
  await page.screenshot({ path: f });
  files.push(f);
}
await browser.close();
// frame-to-frame change over the lower half (mean absolute difference, 0..1)
let sum = 0, count = 0;
for (let i = 1; i < files.length; i++) {
  const r = execFileSync('magick', [files[i - 1], files[i], '-crop', `${w}x${h / 2}+0+${h / 2}`, '+repage', '-compose', 'difference', '-composite',
    '-colorspace', 'gray', '-format', '%[fx:mean]', 'info:']).toString();
  sum += Number(r); count++;
}
console.log(JSON.stringify({ frames: files.length, meanFrameDelta: sum / count }));
