// Screenshot an object in the review inspector (http://localhost:4173/#<id>): the whole page and each viewer pane.
// usage: PLAYWRIGHT_BROWSERS_PATH=... node --experimental-default-type=module tools/objects/shot.mjs <id> <outdir>
//        (run from a directory whose node_modules has playwright, e.g. ~/Source/rush-2049-online-lanes/hostfix/tools/pw)
import { createRequire } from 'module';
const require = createRequire(process.env.PLAYWRIGHT_DIR ? process.env.PLAYWRIGHT_DIR + '/' : import.meta.url);
const { chromium } = require('playwright');
const [id, out] = process.argv.slice(2);
const browser = await chromium.launch({ args: ['--use-gl=angle', '--use-angle=swiftshader', '--enable-unsafe-swiftshader'] });
const page = await browser.newPage({ viewport: { width: 1800, height: 1000 }, deviceScaleFactor: 1 });
const logs = [];
page.on('console', m => logs.push(m.type() + ': ' + m.text()));
await page.goto('http://localhost:4173/#' + encodeURIComponent(id), { waitUntil: 'networkidle' });
await page.waitForTimeout(8000);
await page.screenshot({ path: `${out}/${id}_page.png` });
for (const sel of ['#vOld', '#vNew']) {
  const el = await page.$(sel);
  if (el) await el.screenshot({ path: `${out}/${id}_${sel.slice(1)}.png` });
}
console.log(logs.filter(l => /error|warn/i.test(l)).slice(0, 10).join('\n'));
await browser.close();
