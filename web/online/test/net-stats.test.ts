import { describe, expect, it } from 'vitest';
import { Bins, JITTER_EDGES, NetStats, type ShownCar } from '../src/net-stats.js';

const car = (x: number, cls: ShownCar['cls'] = 'remote'): ShownCar => ({ x, y: 0, z: 0, cls });

describe('Bins', () => {
  it('counts values by edge and gives quantiles at bin edges', () => {
    const b = new Bins([1, 2, 4]);
    for (const v of [0.5, 1, 1.5, 3, 3, 10]) b.add(v);
    expect(b.counts).toEqual([1, 2, 2, 1]);
    expect(b.quantile(0.5)).toBe(2);
    expect(b.quantile(1)).toBe(10);
    expect(b.atLeast(2)).toBe(3);
    expect(b.max).toBe(10);
  });
});

describe('NetStats', () => {
  it('counts display frames and simulation steps apart, and leaves a capture frame out of the freezes', () => {
    const s = new NetStats();
    s.displayFrame(0, 3);
    s.displayFrame(16.7, 4);
    for (let i = 0; i < 3; i++) s.simStep({ stepMs: 2, ticks: 1, resimTicks: 0, resimMs: 0, rollbackDepth: null, stalled: i === 2, behindTicks: 0 });
    expect(s.frames).toBe(2);
    expect(s.steps).toBe(3);
    expect(s.stallFrames).toBe(1);
    s.shown(2, 0);
    s.skipGap();                // a test capture held this frame
    s.shown(4, 400);
    s.shown(6, 433);
    expect(s.freezes).toEqual([]);
    expect(s.summary().captureGaps).toBe(1);
  });

  it('measures no jitter for a car at constant speed, whatever the frame intervals', () => {
    const s = new NetStats();
    let t = 0;
    for (const dt of [16.7, 16.7, 8.3, 25, 16.7, 33.3, 16.7]) {
      t += dt;
      s.cars([car(t * 0.15)], t); // 150 ft/s
    }
    expect(s.jitter.remote.n).toBe(5);
    expect(s.jitter.remote.max).toBeLessThan(1e-9);
  });

  it('measures a 30 fps game frame shown twice at 60 Hz as judder of one step a frame', () => {
    const s = new NetStats();
    for (let i = 0; i < 12; i++) s.cars([car(5 * Math.floor(i / 2), 'local')], i * 16.7); // 5 ft every other frame
    expect(s.jitter.local.quantile(0.5)).toBe(JITTER_EDGES[JITTER_EDGES.indexOf(8)]);
    expect(s.jitter.local.atLeast(4)).toBe(s.jitter.local.n);
  });

  it('counts a respawn as a teleport, not as jitter, and leaves far drones out', () => {
    const s = new NetStats();
    s.cars([car(0), car(0, 'far')], 0);
    s.cars([car(1), car(0, 'far')], 16);
    s.cars([car(2), car(9, 'far')], 32);
    s.cars([car(500), car(9, 'far')], 48);
    expect(s.teleports).toBe(1);
    expect(s.jitter.remote.n).toBe(1);
    expect(s.jitter.ai.n).toBe(0);
  });

  it('takes an input once per new tick and summarises in a few KB', () => {
    const s = new NetStats();
    s.inputArrived(1, 10, 1.5);
    s.inputArrived(1, 10, 0.5); // a resend of tick 10: no new input
    s.inputArrived(1, 11, -3);
    expect(s.inputLead.get(1)!.n).toBe(2);
    for (let i = 0; i < 1000; i++)
      s.frame({ intervalMs: 16.7, stepMs: 3, drawMs: 4, ticks: 1, resimTicks: i % 3, resimMs: 1, rollbackDepth: i % 3 ? 4 : null, stalled: i % 50 === 0, behindTicks: 1 });
    s.clock(0);
    s.clock(5);
    const json = JSON.stringify(s.summary());
    expect(json.length).toBeLessThan(8000);
    const sum = s.summary() as { rollbacks: number; stallFrames: number; clock: { steps: number } };
    expect(sum.rollbacks).toBe(666);
    expect(sum.stallFrames).toBe(20);
    expect(sum.clock.steps).toBe(1);
    expect(s.overlayLines().length).toBeGreaterThan(5);
  });
});
