/**
 * The device's speed before an online match's instance is made: a fixed piece of CPU work, timed, decides whether that match's look is
 * the default (high quality) or the original (the frame governor's bench step, web/shell/shell.js governorBench).
 */
import type { RushApp } from './online-page.js';

/** cpuBenchMs over this is a slow device's (deviceBench; ?RUSH_SLOW_DEVICE_BENCH_MS=N moves it). */
export const SLOW_DEVICE_BENCH_MS = 25;   // measured: 12-13 ms on the M3 Max the look was tuned on, 53 ms at a 4x CPU throttle
/**
 * The device's speed before a match instance is made, for its look (shell.js governorBench). A bench over the line is run again a moment
 * later and the faster of the two counts: one slow run (a busy moment, a background task) is not a slow device. A hidden tab's bench (the
 * browser may run it at a low priority) never finds a slow device. Returns the bench's ms.
 */
export async function deviceBench(app: RushApp, thresholdMs: number): Promise<number> {
  let ms = cpuBenchMs();
  if (ms > thresholdMs) {
    await new Promise((r) => setTimeout(r, 200));
    ms = Math.min(ms, cpuBenchMs());
  }
  const hidden = typeof document !== 'undefined' && document.visibilityState === 'hidden';
  console.log(`[online] CPU bench ${ms.toFixed(1)} ms${hidden ? ' (hidden tab: not counted)' : ''}`);
  app.governorBench?.(!hidden && ms > thresholdMs, `CPU bench ${ms.toFixed(1)} ms`);
  return ms;
}
/** A fixed piece of integer and float work (the best of three runs, ms): the CPU's speed for the look's choice before a match. */
export function cpuBenchMs(): number {
  let best = Infinity, sink = 0;
  for (let run = 0; run < 3; run++) {
    const t0 = performance.now();
    let x = 0x2049 + run, f = 1.5;
    for (let i = 0; i < 2_000_000; i++) {
      x = Math.imul(x ^ (x >>> 13), 0x5bd1e995) + i;
      f = f * 0.999999 + (x & 7);
    }
    sink += f + x;
    best = Math.min(best, performance.now() - t0);
  }
  return sink === 0.5 ? -1 : best;
}
