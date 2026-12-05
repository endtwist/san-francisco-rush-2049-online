// tools/parity/replay.mjs — the recorded drive (tools/parity/record.c's pad script) played back by the game's web build in headless
// Chrome, fixed step (one field per frame: the same race every run), captured at the same game fields (RUSH_SHOT_FIELDS):
//   --mode gl   the game's renderer, high quality, the original N64 track (RUSH_REBUILD=0): the reference; gl_f<field>.png
//   --mode r2   render2 (RUSH_RENDER=wgpu): r2_f<field>.png (render2's own canvas, the HUD in it) and r2_f<field>.json (the camera, the
//               cars as render2 placed them and their contact with the rebuilt ground: render2/web/r2_game.js shot()); stats.json
//               (r2_game.js stats: who drew the player's car, clipEye / clipCar)
//   node tools/parity/replay.mjs --url http://127.0.0.1:8095/ --mode r2 --script drive.script --fields 3000:30:400 --out DIR
// Runs on the page the given server serves; the build needs the parity hooks (RUSH_SHOT_FIELDS, window.rushBootScriptLines, shot()).
import { createRequire } from 'node:module';
import fs from 'node:fs';
import path from 'node:path';
const args = Object.fromEntries(process.argv.slice(2).reduce((acc, a, i, all) => (a.startsWith('--') ? [...acc, [a.slice(2), all[i + 1]]] : acc), []));
const require = createRequire(path.join(process.env.PLAYWRIGHT_DIR || '/tmp/online-tools/pw', 'package.json'));
const { chromium } = require('playwright');
const out = args.out || '.';
fs.mkdirSync(out, { recursive: true });
const mode = args.mode || 'gl';
const [first, step, count] = args.fields.split(':').map(Number);
const lines = fs.readFileSync(args.script, 'utf8').split('\n').filter((l) => l.trim() && !l.startsWith('#')).join(';');
const w = Number(args.w || 1280), h = Number(args.h || 720);
const q = new URLSearchParams({ RUSH_VENUE: 'track4', RUSH_HQ: '1', RUSH_FIXEDSTEP: '1', RUSH_PAK: '1:rumble', RUSH_AUTO_QUALITY: '0', RUSH_AUDIO: '0',
  RUSH_SHOT_FIELDS: `${first}:${step}:${count}`, RUSH_WINDOW_SIZE: `${w}x${h}` });
if (mode === 'gl') { q.set('RUSH_REBUILD', '0'); q.set('RUSH_DRESS', '0'); } else q.set('RUSH_RENDER', 'wgpu');   // the reference: the original track, undressed
if (args.query) for (const [k, v] of new URLSearchParams(args.query)) q.set(k, v);
const browser = await chromium.launch({ headless: true, executablePath: '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome',
  args: ['--enable-unsafe-webgpu', '--enable-gpu', '--ignore-gpu-blocklist', '--use-angle=metal', '--enable-features=WebGPU',
         '--autoplay-policy=no-user-gesture-required', '--mute-audio'] });
const page = await (await browser.newContext({ viewport: { width: w, height: h }, deviceScaleFactor: 1 })).newPage();
await page.addInitScript((s) => { window.rushBootScriptLines = s; }, lines);
const log = [];
page.on('console', (m) => { log.push(m.text()); if (/error|abort|PAGEERROR/i.test(m.text())) console.log('page: ' + m.text().slice(0, 300)); });
page.on('pageerror', (e) => { log.push('PAGEERROR ' + e.message); console.log('page error: ' + e.message); });
page.on('framenavigated', (f) => { if (f === page.mainFrame()) console.log('[replay] navigated: ' + f.url().slice(0, 120)); });
page.on('crash', () => console.log('[replay] page crashed'));
await page.goto(args.url + '?' + q);
if (mode === 'r2') {
  // render2 loads its scene (~200 MB) while the game boots: the game is held (the quick start's P: its fields stop, the race is the
  // same) until render2 is ready, so render2 draws from the race's first frame
  await page.waitForFunction(() => window.rushReady && window.rushModule, null, { timeout: 300000 });
  const field = () => page.evaluate(() => window.rushModule._web_field());
  await page.focus('canvas').catch(() => {});
  await page.keyboard.press('KeyP');
  const f0 = await field();
  await page.waitForTimeout(1500);
  const f1 = await field();
  console.log(`[replay] game held at field ${f1} (${f1 === f0 ? 'paused' : 'NOT paused: ' + f0 + ' -> ' + f1})`);
  await page.waitForFunction(() => globalThis.rushRender2 && globalThis.rushRender2.ready(), null, { timeout: 600000, polling: 500 });
  console.log(`[replay] render2 ready at field ${await field()}; the game goes on`);
  if (args.r2set) {   // render2 settings for this run (the coverage pass: no sky, no fog, a bright exposure: the void reads black)
    for (const kv of args.r2set.split(',')) {
      const [k, v] = kv.split(':');
      const ok = await page.evaluate(([k, v]) => (k === 'debug' ? globalThis.rushRender2.debug(Number(v)) : globalThis.rushRender2.set(k, Number(v))), [k, v]);
      console.log(`[replay] render2 ${k} = ${v} (${ok})`);
    }
  }
  await page.keyboard.press('KeyP');
}
let gl = 0, r2 = 0, errors = 0;
const t0 = Date.now(), deadline = t0 + Number(args.timeout || 2400) * 1000;
let lastWait = 0;
while (Date.now() < deadline) {
  let got;
  try {
    got = await page.evaluate(() => {   // two at a time, as base64 (a PNG as a JSON array of numbers is ~4x its size)
      const b64 = (u8) => { let s = ''; for (let i = 0; i < u8.length; i += 0x8000) s += String.fromCharCode.apply(null, u8.subarray(i, i + 0x8000)); return btoa(s); };
      const a = (window.rushShots || []).splice(0, 2).map((s) => ({ name: s.name, field: s.field, png: b64(s.png) }));
      const b = (globalThis.rushR2Shots || []).splice(0, 2).map((s) => ({ ...s, png: b64(s.png) }));
      const c = (globalThis.rushContacts || []).splice(0);   // RUSH_CONTACT_LOG=1: each render2 frame's wheel contacts (r2_game.js)
      const d = (globalThis.rushTrackTextures || []).splice(0);   // and each game track texture render2 was given (its id, texels)
      return { a, b, c, d };
    });
  } catch (e) {   // a context swap (the page's own instance restart) can interrupt one read: retry a few times
    if (++errors > 20) { console.log('page gone: ' + e.message); break; }
    console.log('[replay] read failed (' + e.message.slice(0, 80) + '), retrying');
    await page.waitForTimeout(500);
    continue;
  }
  if (got.c && got.c.length) fs.appendFileSync(path.join(out, 'contacts.ndjson'), got.c.map((r) => JSON.stringify(r)).join('\n') + '\n');
  if (got.d && got.d.length) {
    fs.mkdirSync(path.join(out, 'track_textures'), { recursive: true });
    for (const t of got.d) fs.writeFileSync(path.join(out, 'track_textures', `tex_${t.id}.png`), Buffer.from(t.png.split(',')[1], 'base64'));
    fs.appendFileSync(path.join(out, 'track_textures.ndjson'), got.d.map((t) => JSON.stringify({ id: t.id, w: t.w, h: t.h, fnv: t.fnv })).join('\n') + '\n');
  }
  for (const s of got.a) {
    if (!/^f\d+\.png$/.test(s.name)) continue;
    // the game's canvas: the whole picture in gl mode; in r2 mode the picture wherever render2 does not draw (outside the stretch,
    // unless RUSH_RENDER2_TRACK=1), the HUD alone where it does
    if (!args.prefix) fs.writeFileSync(path.join(out, (mode === 'gl' ? 'gl_' : 'r2gl_') + s.name), Buffer.from(s.png, 'base64'));
    gl++;
  }
  for (const s of got.b) {
    const base = (args.prefix || 'r2_') + s.name.replace(/\.png$/, '');
    fs.writeFileSync(path.join(out, base + '.png'), Buffer.from(s.png, 'base64'));
    const { png, ...info } = s;
    fs.writeFileSync(path.join(out, base + '.json'), JSON.stringify(info));
    r2++;
  }
  // r2: render2's picture is read back after the game's (async, slower under load): wait for it up to 15 s past the game's last
  if (gl >= count) { if (mode === 'gl' || r2 >= count) break; lastWait = lastWait || Date.now(); if (Date.now() - lastWait > 15000) break; await page.waitForTimeout(250); continue; }
  if (!got.a.length && !got.b.length && !(got.c && got.c.length)) await page.waitForTimeout(250);
}
const stats = await page.evaluate(() => (globalThis.rushRender2 ? globalThis.rushRender2.stats() : null)).catch(() => null);
fs.writeFileSync(path.join(out, `stats_${args.prefix ? args.prefix.replace(/_$/, '') : mode}.json`), JSON.stringify({ mode, captured: gl, render2_frames: r2, wanted: count, seconds: (Date.now() - t0) / 1000, stats }, null, 1));
fs.writeFileSync(path.join(out, `console_${args.prefix ? args.prefix.replace(/_$/, '') : mode}.log`), log.join('\n') + '\n');
console.log(`[replay] ${mode}: ${gl} of ${count} frames (render2 drew ${r2}) in ${((Date.now() - t0) / 1000).toFixed(0)} s`);
await browser.close();
process.exit(gl >= count ? 0 : 1);
