// web/test/pack_browser.mjs -- the remaster pack in the browser app is view only, and what it costs to draw.
//
//   web/serve.py &
//   node web/test/pack_browser.mjs --pack DIR [--ticks 900] [--gl swiftshader|metal] [--out DIR]
//
// DIR is a pack written by tools/remaster/build_pack.sh (DIR/textures/*.png + aliases.json; built from your own discs, it is not in
// the repository). Two runs of the same solo race (web/online/src/browser/rollback-test-page.ts, no rollbacks, one tick per display
// frame, the car on the drone pilot) in fresh browser profiles:
//   plain  no pack;
//   pack   the pack stored in the page's IndexedDB first, as the page's "Choose folder…" does (web/shell/shell.js).
// Passes when both runs have the same state hashes at every hashed tick and the same audio, and the pack run draws different pixels
// (the pack is in use). Reports the drawing time per frame of each run, and writes <out>/report.json and the last frame of each run.
import { createRequire } from 'node:module';
import fs from 'node:fs';
import path from 'node:path';

const args = Object.fromEntries(process.argv.slice(2).reduce((acc, a, i, all) => (a.startsWith('--') ? [...acc, [a.slice(2), all[i + 1]]] : acc), []));
const url = args.url || 'http://localhost:8049/';
const ticks = Number(args.ticks || 900);
const out = args.out || '/tmp/online-e2e/pack';
const gl = args.gl || 'swiftshader';
if (!args.pack) { console.error('usage: node web/test/pack_browser.mjs --pack DIR [--ticks N] [--gl swiftshader|metal]'); process.exit(2); }
process.env.PLAYWRIGHT_BROWSERS_PATH ||= '/tmp/online-tools/pw/browsers';
const require = createRequire(path.join(process.env.PLAYWRIGHT_DIR || '/tmp/online-tools/pw', 'package.json'));
const { chromium } = require('playwright');
fs.mkdirSync(out, { recursive: true });

const texDir = path.join(args.pack, 'textures');
const packFiles = fs.readdirSync(texDir).filter((f) => /\.(png|json)$/i.test(f))
  .map((f) => [f, fs.readFileSync(path.join(texDir, f)).toString('base64')]);

const glArgs = gl === 'swiftshader' ? ['--enable-unsafe-swiftshader', '--use-angle=swiftshader'] : ['--use-angle=metal', '--ignore-gpu-blocklist', '--enable-gpu'];
const browser = await chromium.launch({ headless: true, args: ['--autoplay-policy=no-user-gesture-required', ...glArgs] });
async function run(name, withPack) {
  const page = await (await browser.newContext()).newPage();
  const log = [];
  page.on('console', (m) => log.push(m.text()));
  page.on('pageerror', (e) => log.push('PAGEERROR ' + e.message));
  const q = new URLSearchParams({ RUSH_ROLLBACK_TEST: '1', RUSH_ROLLBACK_TICKS: String(ticks), RUSH_AUDIO_CAPTURE: '1', RUSH_ROLLBACK_PLAYERS: '1' });
  if (withPack) {
    // the page's own store (shell.js PACK_DB / PACK_STORE), filled on the page's origin before the run
    await page.goto(url + '?RUSH_PACK=0');
    await page.evaluate((files) => new Promise((resolve, reject) => {
      const req = indexedDB.open('rush2049-texture-pack', 1);
      req.onupgradeneeded = () => req.result.createObjectStore('files');
      req.onsuccess = () => {
        const tx = req.result.transaction('files', 'readwrite');
        const store = tx.objectStore('files');
        for (const [name, b64] of files) store.put(Uint8Array.from(atob(b64), (c) => c.charCodeAt(0)).buffer, name);
        tx.oncomplete = () => { req.result.close(); resolve(); };
        tx.onerror = () => reject(tx.error);
      };
      req.onerror = () => reject(req.error);
    }), packFiles);
  }
  await page.goto(url + '?' + q);
  await page.waitForFunction(() => window.rushRollbackTest && window.rushRollbackTest.done, null, { timeout: 900000 });
  const r = await page.evaluate(() => ({ ...window.rushRollbackTest, audio: window.rushAudio }));
  // the instance's heap zones at the end (game/native/program_heap.c): MB of each zone's top above its base, and its peak live bytes
  r.zonesMB = await page.evaluate(() => {
    const m = window.rushMatchModule;
    if (!m || !m._web_heap_zone) return null;
    const at = m._web_malloc(20), zones = {};
    for (const z of [0, 1]) {
      m._web_heap_zone(z, at);
      const v = new Uint32Array(m.HEAPU8.buffer, at, 5);
      zones[z ? 'view' : 'sim'] = { top: +((v[1] - v[0]) / 1048576).toFixed(1), peak: +(v[4] / 1048576).toFixed(1) };
    }
    m._web_free(at);
    return zones;
  }).catch(() => null);
  fs.writeFileSync(path.join(out, `${name}.log`), log.join('\n') + '\n');
  if (r.finalFrame) fs.writeFileSync(path.join(out, `${name}_last.png`), Buffer.from(r.finalFrame.split(',')[1], 'base64'));
  await page.context().close();
  r.packLine = log.find((l) => l.includes('[texture pack]')) || null;
  console.log(`${name}: ${r.error ? 'ERROR ' + r.error : `${r.ticks} ticks, ${(r.drawMs / r.ticks).toFixed(2)} ms per frame drawn`}${r.packLine ? '; ' + r.packLine : ''}`);
  return r;
}

const plain = await run('plain', false);
const packed = await run('pack', true);
const n = Math.min(plain.pixelHashes?.length || 0, packed.pixelHashes?.length || 0);
let pixelDiffs = 0;
for (let i = 0; i < n; i++) if (plain.pixelHashes[i] !== packed.pixelHashes[i]) pixelDiffs++;
const stateTicks = Object.keys(plain.stateHashes || {});
const stateDiffs = stateTicks.filter((t) => plain.stateHashes[t] !== packed.stateHashes[t]).length;
const report = {
  ticks, gl, packFiles: packFiles.length, packLine: packed.packLine,
  frames: n, pixelDiffs, stateTicks: stateTicks.length, stateDiffs,
  audioSame: plain.audio.hash === packed.audio.hash && plain.audio.frames === packed.audio.frames,
  drawMsPerFrame: { plain: plain.drawMs / plain.ticks, pack: packed.drawMs / packed.ticks },
  tickMsPerTick: { plain: plain.tickMs / plain.ticks, pack: packed.tickMs / packed.ticks },
  zonesMB: { plain: plain.zonesMB, pack: packed.zonesMB },
};
report.ok = !plain.error && !packed.error && n === ticks && stateTicks.length > 0 && stateDiffs === 0 && report.audioSame && pixelDiffs > 0 && !!packed.packLine;
fs.writeFileSync(path.join(out, 'report.json'), JSON.stringify(report, null, 2));
console.log(JSON.stringify(report, null, 2));
console.log(report.ok ? 'PASS: the pack changes the drawing only' : 'FAIL');
await browser.close();
process.exit(report.ok ? 0 : 1);
