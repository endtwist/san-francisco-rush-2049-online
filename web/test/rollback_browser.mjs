// web/test/rollback_browser.mjs -- rollbacks in the browser app do not disturb its drawing or its sound.
//
//   web/serve.py &
//   node web/test/rollback_browser.mjs [--ticks 900] [--every 7] [--depth 8] [--out DIR]
//
// Three runs of the same solo race in headless Chromium (web/online/src/browser/rollback-test-page.ts: one tick per display frame, the
// car on the drone pilot):
//   control   no rollbacks;
//   rollback  every `every` ticks back `depth` ticks and simulated again with the same inputs (snapshots without the host's statics);
//   host-kept the same rollbacks with snapshots that keep the host's statics (SDL, the renderer, the audio output): what the
//             exclusion is for.
// Passes when "rollback" draws the same pixels after every tick as "control" (hash of the drawn framebuffer), pulls the same audio
// stream (hash of every sample the page pulled from the mixer) and has the same state hashes, and when no draw of any run changed the
// state hash (a page draws at its own times: a draw that wrote a hashed byte splits peers). "host-kept" is reported, not required to
// differ (its hash covers the host's statics, so its draws do change it). --hq 1: high quality on (the look, its wider clip, the view detail), --window-size WxH: the drawing size. Writes
// <out>/report.json and the last frame of each run.
import { createRequire } from 'node:module';
import fs from 'node:fs';
import path from 'node:path';

const args = Object.fromEntries(process.argv.slice(2).reduce((acc, a, i, all) => (a.startsWith('--') ? [...acc, [a.slice(2), all[i + 1]]] : acc), []));
const url = args.url || 'http://localhost:8049/';
const ticks = Number(args.ticks || 900), every = Number(args.every || 7), depth = Number(args.depth || 8);
const out = args.out || '/tmp/online-e2e/rollback';
const players = String(args.players || 1);   // 2+: more human seats (gas held), as an online race
const extraAll = { ...(args.events ? { RUSH_ROLLBACK_EVENTS: '1' } : {}), ...(args.deep ? { RUSH_ROLLBACK_DEEP: '1' } : {}),   // takeover / park events; rollbacks to the start
                   ...(args.hq ? { RUSH_HQ: String(args.hq) } : {}), ...(args['window-size'] ? { RUSH_WINDOW_SIZE: args['window-size'] } : {}) };
process.env.PLAYWRIGHT_BROWSERS_PATH ||= '/tmp/online-tools/pw/browsers';
const require = createRequire(path.join(process.env.PLAYWRIGHT_DIR || '/tmp/online-tools/pw', 'package.json'));
const { chromium } = require('playwright');
fs.mkdirSync(out, { recursive: true });

const browser = await chromium.launch({ headless: true, args: ['--enable-unsafe-swiftshader', '--use-angle=swiftshader'] });
async function run(name, extra) {
  const page = await (await browser.newContext()).newPage();
  const log = [];
  page.on('console', (m) => log.push(m.text()));
  page.on('pageerror', (e) => log.push('PAGEERROR ' + e.message));
  const q = new URLSearchParams({ RUSH_ROLLBACK_TEST: '1', RUSH_ROLLBACK_TICKS: String(ticks), RUSH_AUDIO_CAPTURE: '1', RUSH_ROLLBACK_PLAYERS: players, ...extraAll, ...extra });
  await page.goto(url + '?' + q);
  await page.waitForFunction(() => window.rushRollbackTest && window.rushRollbackTest.done, null, { timeout: 600000 });
  const r = await page.evaluate(() => ({ ...window.rushRollbackTest, audio: window.rushAudio }));
  fs.writeFileSync(path.join(out, `${name}.log`), log.join('\n') + '\n');
  if (r.finalFrame) fs.writeFileSync(path.join(out, `${name}_last.png`), Buffer.from(r.finalFrame.split(',')[1], 'base64'));
  await page.context().close();
  console.log(`${name}: ${r.error ? 'ERROR ' + r.error : `${r.ticks} ticks, ${r.rollbacks} rollbacks (${r.resimulated} ticks again), audio ${r.audio.frames} frames hash ${r.audio.hash.toString(16)}; ` +
    `${r.drawWrites} draws changed the state hash${r.drawWrites ? ` (the first at tick ${r.firstDrawWriteTick})` : ''}; ${(r.tickMs / (r.ticks + r.resimulated)).toFixed(2)} ms per tick simulated, ${(r.drawMs / r.ticks).toFixed(2)} ms per frame drawn`}`);
  return r;
}

const control = await run('control', {});
const rollback = await run('rollback', { RUSH_ROLLBACK_EVERY: String(every), RUSH_ROLLBACK_DEPTH: String(depth) });
const hostKept = await run('host-kept', { RUSH_ROLLBACK_EVERY: String(every), RUSH_ROLLBACK_DEPTH: String(depth), RUSH_ROLLBACK_EXCLUDE_HOST: '0' });

function compare(a, b) {
  if (a.error || b.error) return { error: a.error || b.error };
  const n = Math.min(a.pixelHashes.length, b.pixelHashes.length);
  let pixelDiffs = 0, firstPixelDiff = -1;
  for (let i = 0; i < n; i++) if (a.pixelHashes[i] !== b.pixelHashes[i]) { pixelDiffs++; if (firstPixelDiff < 0) firstPixelDiff = i; }
  const stateTicks = Object.keys(a.stateHashes);
  const stateDiffs = stateTicks.filter((t) => a.stateHashes[t] !== b.stateHashes[t]).length;
  return { frames: n, pixelDiffs, firstPixelDiff, stateTicks: stateTicks.length, stateDiffs,
           audioSame: a.audio.hash === b.audio.hash && a.audio.frames === b.audio.frames, audioFrames: [a.audio.frames, b.audio.frames] };
}
// the control run's drawing, state and sound, for a compare with another build on the same inputs (the frames a change must leave alone)
fs.writeFileSync(path.join(out, 'control.json'), JSON.stringify({ pixelHashes: control.pixelHashes, stateHashes: control.stateHashes,
  audio: control.audio && { frames: control.audio.frames, hash: String(control.audio.hash) } }));
const report = {
  ticks, every, depth,
  rollbacks: rollback.rollbacks, resimulated: rollback.resimulated,
  snapshot: { ranges: rollback.snapshotRanges, bytes: rollback.snapshotBytes, rangesHostKept: hostKept.snapshotRanges, bytesHostKept: hostKept.snapshotBytes },
  rollbackVsControl: compare(control, rollback),
  hostKeptVsControl: compare(control, hostKept),
  drawWrites: { control: control.drawWrites, rollback: rollback.drawWrites, hostKept: hostKept.drawWrites },
};
const c = report.rollbackVsControl;
report.ok = !c.error && c.frames === ticks && c.pixelDiffs === 0 && c.stateDiffs === 0 && c.audioSame && rollback.rollbacks > 0 &&
  control.drawWrites === 0 && rollback.drawWrites === 0;   // host-kept hashes the host's statics too, which every draw writes
fs.writeFileSync(path.join(out, 'report.json'), JSON.stringify(report, null, 2));
console.log(JSON.stringify(report, null, 2));
console.log(report.ok ? 'PASS: rollbacks leave the drawing and the sound as they are' : 'FAIL');
await browser.close();
process.exit(report.ok ? 0 : 1);
