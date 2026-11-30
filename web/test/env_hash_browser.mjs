// web/test/env_hash_browser.mjs -- the environment of an instance does not reach its sim state.
//
//   web/serve.py &
//   node web/test/env_hash_browser.mjs [--ticks 600] [--out DIR]
//
// The page hands its settings (the URL's RUSH_* query) to the instance as environment variables, which Emscripten's C library copies
// into the instance's memory before main(). Peers of an online match can have different settings (a name, a debug flag, a pack), so
// that copy must stay out of the hashed and snapshotted state: game/native/program_heap.c puts the C library's own allocations (the
// environment among them) in the view zone. Two runs of the same solo race (web/online/src/browser/rollback-test-page.ts, no
// rollbacks) in fresh browser profiles, one with a few more variables of odd lengths in the match instance's environment
// (RUSH_ROLLBACK_MATCH_ENV); passes when every hashed tick has the same state hash and the audio is the same.
import { createRequire } from 'node:module';
import fs from 'node:fs';
import path from 'node:path';

const args = Object.fromEntries(process.argv.slice(2).reduce((acc, a, i, all) => (a.startsWith('--') ? [...acc, [a.slice(2), all[i + 1]]] : acc), []));
const url = args.url || 'http://localhost:8049/';
const ticks = Number(args.ticks || 600);
const out = args.out || '/tmp/online-e2e/env-hash';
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
  const q = new URLSearchParams({ RUSH_ROLLBACK_TEST: '1', RUSH_ROLLBACK_TICKS: String(ticks), RUSH_AUDIO_CAPTURE: '1', RUSH_ROLLBACK_PLAYERS: '1', ...extra });
  await page.goto(url + '?' + q);
  await page.waitForFunction(() => window.rushRollbackTest && window.rushRollbackTest.done, null, { timeout: 900000 });
  const r = await page.evaluate(() => ({ ...window.rushRollbackTest, audio: window.rushAudio }));
  fs.writeFileSync(path.join(out, `${name}.log`), log.join('\n') + '\n');
  await page.context().close();
  console.log(`${name}: ${r.error ? 'ERROR ' + r.error : `${r.ticks} ticks, ${Object.keys(r.stateHashes || {}).length} hashed ticks`}`);
  return r;
}

// variables no host reads, of odd lengths: they only lengthen the environment
const plain = await run('plain', {});
const extra = await run('extra-env', { RUSH_ROLLBACK_MATCH_ENV: ['RUSH_ENV_TEST_NAME=a-player-name-of-some-length', 'RUSH_ENV_TEST_FLAG=1',
  'RUSH_ENV_TEST_PATH=' + '/x'.repeat(37)].join(';') });
const ticksHashed = Object.keys(plain.stateHashes || {});
const diffs = ticksHashed.filter((t) => plain.stateHashes[t] !== extra.stateHashes[t]);
const report = {
  ticks, stateTicks: ticksHashed.length, stateDiffs: diffs.length, firstDiff: diffs[0] ?? null,
  audioSame: plain.audio.hash === extra.audio.hash && plain.audio.frames === extra.audio.frames,
};
report.ok = !plain.error && !extra.error && report.stateTicks > 0 && report.stateDiffs === 0 && report.audioSame;
fs.writeFileSync(path.join(out, 'report.json'), JSON.stringify(report, null, 2));
console.log(JSON.stringify(report, null, 2));
console.log(report.ok ? 'PASS: the environment stays out of the sim state' : 'FAIL');
await browser.close();
process.exit(report.ok ? 0 : 1);
