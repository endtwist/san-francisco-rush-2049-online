// Screenshot an object in the review inspector (http://localhost:4173/#<id>): the whole page and each viewer pane, from the
// inspector's default view and from named views around the object.
// usage: PLAYWRIGHT_DIR=... PLAYWRIGHT_BROWSERS_PATH=... node tools/objects/shot.mjs <id> <outdir> [view ...]
//        (run from a directory whose node_modules has playwright, e.g. ~/Source/rush-2049-online-lanes/hostfix/tools/pw)
// views (the inspector's frame: glTF +X = Blender +X (east), +Z = Blender -Y (south), +Y up):
//   default             the inspector's own fitted view (from the south-east, above)
//   nw, ne, sw, se      from that corner, a little above street level
//   n, s, e, w          square on to that side
//   <view>_zoom         closer, at the upper storeys
// No views given: default nw n w nw_zoom.
import { createRequire } from 'module';
const require = createRequire(process.env.PLAYWRIGHT_DIR ? process.env.PLAYWRIGHT_DIR + '/' : import.meta.url);
const { chromium } = require('playwright');
const [id, out, ...asked] = process.argv.slice(2);
const views = asked.length ? asked : ['default', 'nw', 'n', 'w', 'nw_zoom'];
const browser = await chromium.launch({ args: ['--use-gl=angle', '--use-angle=swiftshader', '--enable-unsafe-swiftshader'] });
const page = await browser.newPage({ viewport: { width: 1800, height: 1000 }, deviceScaleFactor: 1 });
const logs = [];
page.on('console', m => logs.push(m.type() + ': ' + m.text()));
await page.goto('http://localhost:4173/#' + encodeURIComponent(id), { waitUntil: 'networkidle' });
await page.waitForTimeout(8000);
await page.screenshot({ path: `${out}/${id}_page.png` });
const DIRS = { nw: [-1, -1], ne: [1, -1], sw: [-1, 1], se: [1, 1], n: [0, -1], s: [0, 1], e: [1, 0], w: [-1, 0] };
for (const v of views) {
  if (v !== 'default') {
    const zoom = v.endsWith('_zoom');
    const d = DIRS[v.replace('_zoom', '')];
    if (!d) { console.log('unknown view', v); continue; }
    await page.evaluate(([dx, dz, zoom]) => {
      /* global V, CAM, CTL, THREE */
      const box = new THREE.Box3();
      for (const k of ['old', 'new']) if (V[k] && V[k].M) box.expandByObject(V[k].M);
      const size = box.getSize(new THREE.Vector3()), c = box.getCenter(new THREE.Vector3());
      const r = Math.max(size.x, size.y, size.z);
      const n = Math.hypot(dx, dz), f = zoom ? 1.0 : 2.3;
      const tgt = new THREE.Vector3(c.x, zoom ? box.min.y + size.y * 0.8 : c.y, c.z);
      CAM.position.set(c.x + dx / n * r * f, zoom ? tgt.y + r * 0.05 : box.min.y + size.y * 0.35, c.z + dz / n * r * f);
      CAM.near = r / 500; CAM.far = r * 60; CAM.updateProjectionMatrix();
      CTL.forEach(cc => { cc.target.copy(tgt); cc.update(); });
    }, [d[0], d[1], zoom]);
    await page.waitForTimeout(2500);
  }
  for (const sel of ['#vOld', '#vNew']) {
    const el = await page.$(sel);
    if (el) await el.screenshot({ path: `${out}/${id}_${sel.slice(1)}${v === 'default' ? '' : '_' + v}.png` });
  }
}
console.log(logs.filter(l => /error|warn/i.test(l)).slice(0, 10).join('\n'));
await browser.close();
