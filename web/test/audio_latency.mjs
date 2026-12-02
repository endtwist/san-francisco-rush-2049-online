// web/test/audio_latency.mjs -- how far the sound plays behind the game in the single-player race, in Chromium or Firefox: the quick start
// races (RUSH_VENUE track1, gas held: wall-time pace), the page's sound runs through its AudioContext and AudioWorklet, and every second
// the worklet's queue (shell.js window.rushAudioStats: the frames waiting to play, the peak since the last report, the trims) is
// sampled for --seconds. --hitch-ms H --hitch-every MS holds the page's main thread for H ms every MS ms (a garbage collection, a
// slow laptop's hitch): each hitch is followed by the game's catch-up, a burst of sound, which without the worklet's trims stays queued
// as delay for the rest of the session.
//
//   node web/test/audio_latency.mjs --url http://localhost:8049/ --browser firefox|chromium [--seconds 180] [--hitch-ms 150 --hitch-every 3000]
//        [--settings K=V,...]   (RUSH_AUDIO_TRIM=0: the worklet without its trims, the queue as it was before them)
//
// Prints one JSON line: the browser, the context's latencies, the queue (ms) p50 / p95 / max over the samples after the first 10 s, the
// last one, trims and underruns. Exit 1 when the queue's p95 after the first 10 s is over --max-ms (default 150).
import { createRequire } from 'node:module';
import path from 'node:path';

const args = Object.fromEntries(process.argv.slice(2).reduce((acc, a, i, all) => (a.startsWith('--') ? [...acc, [a.slice(2), all[i + 1]]] : acc), []));
const url = args.url || 'http://localhost:8049/';
const which = args.browser || 'chromium';
const seconds = Number(args.seconds || 180);
const hitchMs = Number(args['hitch-ms'] || 0), hitchEvery = Number(args['hitch-every'] || 3000);
const maxMs = Number(args['max-ms'] || 150);
process.env.PLAYWRIGHT_BROWSERS_PATH ||= '/tmp/online-tools/pw/browsers';
const require = createRequire(path.join(process.env.PLAYWRIGHT_DIR || '/tmp/online-tools/pw', 'package.json'));
const pw = require('playwright');

const browser = which === 'firefox'
  ? await pw.firefox.launch({ headless: true, firefoxUserPrefs: { 'media.autoplay.default': 0, 'media.autoplay.blocking_policy': 0 } })
  : await pw.chromium.launch({ headless: true, args: ['--autoplay-policy=no-user-gesture-required', '--use-angle=metal', '--ignore-gpu-blocklist', '--enable-gpu'] });
try {
  const page = await browser.newPage({ viewport: { width: 800, height: 640 } });
  page.on('pageerror', (e) => console.error('page error: ' + e.message));
  const q = new URLSearchParams({ RUSH_VENUE: 'track1', RUSH_CAR: '2', RUSH_PAK: 'none', RUSH_AUTOGAS: '1',
    ...Object.fromEntries((args.settings || '').split(',').filter(Boolean).map((kv) => kv.split('='))) });
  await page.goto(url + '?' + q.toString());
  await page.waitForFunction(() => window.rushModule && window.rushModule._web_field() > 60, null, { timeout: 300000, polling: 500 });
  await page.mouse.click(400, 320);   // the gesture that starts the AudioContext
  await page.keyboard.press('Space');
  await page.waitForFunction(() => window.rushAudioStats && window.rushAudioStats.reports > 4, null, { timeout: 60000, polling: 250 });
  if (hitchMs > 0)
    await page.evaluate(([ms, every]) => { setInterval(() => { const end = performance.now() + ms; while (performance.now() < end); }, every); }, [hitchMs, hitchEvery]);
  const samples = [];
  for (let s = 0; s < seconds; s++) {
    await new Promise((r) => setTimeout(r, 1000));
    samples.push(await page.evaluate(() => ({ ...window.rushAudioStats, state: window.RushApp.audio.ctx && window.RushApp.audio.ctx.state })));
  }
  const after = samples.slice(10).map((x) => x.queuedMaxMs).sort((a, b) => a - b);
  const at = (p) => after[Math.min(after.length - 1, Math.floor(p * after.length))];
  const last = samples[samples.length - 1];
  const result = { browser: which, hitchMs, hitchEvery, seconds, state: last.state, sampleRate: last.sampleRate, baseLatencyMs: last.baseLatencyMs,
    outputLatencyMs: last.outputLatencyMs, queuePeakMs: { p50: at(0.5), p95: at(0.95), max: after[after.length - 1] }, lastQueuedMs: last.queuedMs,
    trims: last.trims, trimmedMs: last.trimmedMs, underruns: last.underruns, overflowMs: last.overflowMs,
    perMinute: [0, 1, 2].map((m) => samples.slice(m * 60, m * 60 + 60).reduce((a, x) => Math.max(a, x.queuedMaxMs), 0)) };
  console.log(JSON.stringify(result));
  process.exitCode = at(0.95) > maxMs ? 1 : 0;
} finally {
  await browser.close();
}
