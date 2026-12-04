// tools/render2/bench.mjs — render2's frame time at a review camera in Chrome (WebGPU, Metal), vsync and the frame-rate limit off:
//   node tools/render2/bench.mjs --url http://127.0.0.1:8093/render2/web/viewer.html --cam f1600_straight [--w 1920 --h 1080] [--headed 1]
import { createRequire } from 'node:module';
import path from 'node:path';
const args = Object.fromEntries(process.argv.slice(2).reduce((acc, a, i, all) => (a.startsWith('--') ? [...acc, [a.slice(2), all[i + 1]]] : acc), []));
const require = createRequire(path.join(process.env.PLAYWRIGHT_DIR || '/tmp/online-tools/pw', 'package.json'));
const { chromium } = require('playwright');
const browser = await chromium.launch({ headless: args.headed !== '1', executablePath: '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome',
  args: ['--enable-unsafe-webgpu', '--enable-gpu', '--ignore-gpu-blocklist', '--use-angle=metal', '--enable-features=WebGPU',
         '--disable-gpu-vsync', '--disable-frame-rate-limit'] });
const page = await (await browser.newContext({ viewport: { width: Number(args.w || 1920), height: Number(args.h || 1080) }, deviceScaleFactor: 1 })).newPage();
await page.goto(`${args.url}?cam=${args.cam || 'f1600_straight'}&w=${args.w || 1920}&h=${args.h || 1080}&quiet=1&frames=4&bench=${args.frames || 300}${args.query ? '&' + args.query : ''}`);
let result = null;
const deadline = Date.now() + 240000;
while (!result && Date.now() < deadline) { await page.waitForTimeout(500); result = await page.evaluate(() => window.r2Bench || null); }
console.log(JSON.stringify(result));
await browser.close();
