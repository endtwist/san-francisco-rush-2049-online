// tools/render2/gameshot.mjs — the game's web build in headless Chrome with WebGPU (render2 on with RUSH_RENDER=wgpu): at each of the
// page's RUSH_SHOT fields, a screenshot of the page (render2's canvas under the game's transparent HUD canvas), the game's own capture
// and render2's pass times.   node tools/render2/gameshot.mjs --url http://127.0.0.1:8094/ --query '...' --out DIR
import { createRequire } from 'node:module';
import fs from 'node:fs';
import path from 'node:path';
const args = Object.fromEntries(process.argv.slice(2).reduce((acc, a, i, all) => (a.startsWith('--') ? [...acc, [a.slice(2), all[i + 1]]] : acc), []));
const require = createRequire('/tmp/online-tools/pw/package.json');
const { chromium } = require('playwright');
const out = args.out || '.';
fs.mkdirSync(out, { recursive: true });
const wanted = (new URLSearchParams(args.query).get('RUSH_SHOT') || '').split(',').filter(Boolean).length;
const browser = await chromium.launch({ headless: true, executablePath: '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome',
  args: ['--enable-unsafe-webgpu', '--enable-gpu', '--ignore-gpu-blocklist', '--use-angle=metal', '--enable-features=WebGPU',
         '--autoplay-policy=no-user-gesture-required', '--mute-audio'] });
const page = await (await browser.newContext({ viewport: { width: Number(args.w || 1920), height: Number(args.h || 1080) }, deviceScaleFactor: 1 })).newPage();
const log = [];
page.on('console', (m) => { log.push(m.text()); if (/error|abort|render2|\[shot\]|webgpu/i.test(m.text())) console.log('page: ' + m.text().slice(0, 300)); });
page.on('pageerror', (e) => { log.push('PAGEERROR ' + e.message); console.log('page error: ' + e.message); });
await page.goto(args.url + '?' + args.query + '&RUSH_FIXEDSTEP=1');
let saved = 0;
const deadline = Date.now() + Number(args.timeout || 900) * 1000;
while (Date.now() < deadline) {
  let n = 0;
  try { n = await page.evaluate(() => (window.rushShots || []).length); } catch (e) { break; }
  if (n > saved) {
    await page.screenshot({ path: path.join(out, `page_${saved}.png`) });
    const shots = await page.evaluate(() => (window.rushShots || []).map((s) => ({ name: s.name, png: Array.from(s.png) })));
    for (const s of shots.slice(saved)) fs.writeFileSync(path.join(out, 'gl_' + s.name), Buffer.from(s.png));
    fs.renameSync(path.join(out, `page_${saved}.png`), path.join(out, 'page_' + shots[saved].name));
    const times = await page.evaluate(() => (globalThis.rushRender2 ? globalThis.rushRender2.passTimes() : ''));
    console.log('saved ' + shots[saved].name + ' render2 ' + times);
    saved++;
    if (saved >= wanted) break;
  }
  await page.waitForTimeout(100);
}
fs.writeFileSync(path.join(out, 'console.log'), log.join('\n') + '\n');
await browser.close();
process.exit(saved >= wanted ? 0 : 1);
