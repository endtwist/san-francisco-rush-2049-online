// tools/render2/shoot.mjs — render2's viewer in headless Chrome (WebGPU on the Mac's GPU): one still per review camera, plus the GPU
// pass times.   node tools/render2/shoot.mjs --url http://127.0.0.1:8093/render2/web/viewer.html --out DIR [--cams a,b] [--query ...]
import { createRequire } from 'node:module';
import fs from 'node:fs';
import path from 'node:path';
const args = Object.fromEntries(process.argv.slice(2).reduce((acc, a, i, all) => (a.startsWith('--') ? [...acc, [a.slice(2), all[i + 1]]] : acc), []));
const require = createRequire(path.join(process.env.PLAYWRIGHT_DIR || '/tmp/online-tools/pw', 'package.json'));
const { chromium } = require('playwright');
const out = args.out || '.';
fs.mkdirSync(out, { recursive: true });
const cams = (args.cams || 'f1150_start_line,f1600_straight,f1750_wide').split(',');
const browser = await chromium.launch({ headless: true, executablePath: args.chrome || '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome',
  args: ['--enable-unsafe-webgpu', '--enable-gpu', '--ignore-gpu-blocklist', '--enable-webgpu-developer-features', '--use-angle=metal', '--enable-features=WebGPU'] });
const log = [];
for (const cam of cams) {
  const page = await (await browser.newContext({ viewport: { width: 1920, height: 1080 }, deviceScaleFactor: 1 })).newPage();
  page.on('console', (m) => { log.push(cam + ': ' + m.text()); if (/error|render2\]|webgpu|viewer/i.test(m.text())) console.log(cam + ': ' + m.text()); });
  page.on('pageerror', (e) => console.log(cam + ' page error: ' + e.message));
  await page.goto(`${args.url}?cam=${cam}&w=1920&h=1080&quiet=1&frames=${args.frames || 64}${args.query ? '&' + args.query : ''}`);
  const deadline = Date.now() + Number(args.timeout || 240) * 1000;
  let state = '';
  while (Date.now() < deadline) { state = await page.evaluate(() => window.r2State); if (state !== 'loading') break; await page.waitForTimeout(250); }
  if (state === 'ready') {
    await page.waitForTimeout(1500);
    await page.locator('#render2').screenshot({ path: path.join(out, `${args.prefix || 'r2'}_${cam}.png`) });
    const times = await page.evaluate(() => window.r2Times);
    console.log(cam + ' saved; GPU ms ' + JSON.stringify(times));
    fs.writeFileSync(path.join(out, `${args.prefix || 'r2'}_${cam}.times.json`), JSON.stringify(times, null, 1));
  } else console.log(cam + ' not rendered: ' + state);
  await page.close();
}
fs.writeFileSync(path.join(out, 'console.log'), log.join('\n') + '\n');
await browser.close();
