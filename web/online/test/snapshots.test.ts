/**
 * LinearMemorySnapshots on its own, over a plain WebAssembly.Memory with ranges like the game's (misaligned statics, a sim
 * zone whose top grows): the start and the newest kept tick as images, older kept ticks as the pages the next save changed,
 * and every restore exact.
 */
import { describe, expect, it } from 'vitest';
import { LinearMemorySnapshots, SNAPSHOT_PAGE } from '../src/wasm-game-timeline.js';

const MB = 1 << 20;

function fakeModule() {
  const memory = new WebAssembly.Memory({ initial: (4 * MB) / 65536 });
  let zoneTop = 2 * MB + 12345;
  // statics at odd addresses and lengths, then the sim zone from 1 MB to its top; the range list lives at 3.5 MB
  const ranges = (): [number, number][] => [
    [0x10003, 0x10003 + 70001],
    [0x30000 + 6, 0x30000 + 6 + 4],
    [0x40000, 0x40000 + 3 * SNAPSHOT_PAGE + 17],
    [MB, zoneTop],
  ];
  let next = 3.5 * MB;
  const exports = {
    memory,
    _malloc: (n: number) => {
      const p = next;
      next += (n + 7) & ~7;
      return p;
    },
    _free: () => {
      next = 3.5 * MB;
    },
    _gcb_web_snapshot_ranges: (out: number, max: number) => {
      const list = ranges().slice(0, max);
      const v = new DataView(memory.buffer);
      list.forEach(([s, e], i) => {
        v.setUint32(out + 8 * i, s, true);
        v.setUint32(out + 8 * i + 4, e, true);
      });
      return list.length;
    },
  };
  const bytes = () => new Uint8Array(memory.buffer);
  const image = () => ranges().map(([s, e]) => bytes().slice(s, e));
  return { exports, bytes, image, ranges, grow: (n: number) => (zoneTop += n), top: () => zoneTop };
}

describe('LinearMemorySnapshots', () => {
  it('keeps older ticks as the pages that changed after them, and restores each exactly', () => {
    const m = fakeModule();
    let seed = 7;
    const rnd = () => ((seed = (Math.imul(seed, 1103515245) + 12345) >>> 0) / 2 ** 32);
    for (const [s, e] of m.ranges()) for (let a = s; a < e; a++) m.bytes()[a] = Math.floor(rnd() * 256);
    const snaps = new LinearMemorySnapshots(m.exports, 4, 5);
    snaps.save(-1);
    expect(snaps.wasmCompare).toBe(true); // Node's V8 has multi-memory and SIMD, as Chrome does
    const stateBytes = m.ranges().reduce((a, [s, e]) => a + e - s, 0);
    snaps.save(0); // the first kept tick: the anchor takes every page (they are all not zero here)
    expect(snaps.lastSavePieces).toBeGreaterThan(stateBytes / SNAPSHOT_PAGE);
    const at0 = m.image();
    m.bytes()[0x40000 + 100] ^= 1;

    // tick 5: one byte in each of 3 pages (and the one changed after tick 0) (one of them a 4-byte static at an odd address), and the zone grown by a page
    m.bytes()[0x10003 + 5000] ^= 1;
    m.bytes()[0x30000 + 7] ^= 0x80;
    m.bytes()[MB + 100 * SNAPSHOT_PAGE + 9] ^= 2;
    const topAt5 = m.grow(SNAPSHOT_PAGE);
    for (let a = topAt5 - SNAPSHOT_PAGE; a < topAt5; a++) m.bytes()[a] = 0x5a;
    const at5 = m.image();
    snaps.save(5);
    // the 4 pages, and the grown bytes (the page the old top was in, and the next one)
    expect(snaps.lastSavePieces).toBe(6);
    snaps.save(6); // not a kept tick
    expect(snaps.lastSavePieces).toBe(6);

    // tick 10: more changes, more growth
    for (let k = 0; k < 40; k++) m.bytes()[MB + Math.floor(rnd() * MB)] ^= 0xff;
    m.grow(3 * SNAPSHOT_PAGE + 1);
    for (let a = topAt5; a < m.top(); a++) m.bytes()[a] = 0x33;
    const at10 = m.image();
    snaps.save(10);
    // the undo of tick 0 (6 pieces) and of tick 5 (at most 40 pages and 5 of growth), not full copies
    expect(snaps.deltaBytes).toBeLessThanOrEqual(51 * SNAPSHOT_PAGE);

    // back to 5: the bytes as they were, and what the zone grew past its top then zeroed
    m.bytes()[0x40000 + 3] ^= 0xff; // a change after the last save
    expect(snaps.restore(5)).toBe(1);
    const topLater = m.top();
    m.grow(topAt5 - topLater); // the module's own top goes back with the state (the restored statics hold it)
    expect(m.image()).toEqual(at5);
    expect(m.bytes().subarray(topAt5, topLater).every((b) => b === 0)).toBe(true);

    // tick 10 went with the restore (the re-simulation keeps it again); back to 0, then keep a new tick 5 after it
    expect(snaps.restore(10)).toBe(0);
    expect(snaps.keptAtOrBefore(12)).toBe(5);
    expect(snaps.restore(0)).toBe(1);
    m.grow(-SNAPSHOT_PAGE);
    expect(m.image()).toEqual(at0);
    m.bytes()[MB + 7] ^= 0x11;
    const again5 = m.image();
    snaps.save(5);
    expect(snaps.lastSavePieces).toBe(1);
    m.bytes()[MB + 7] ^= 0x22;
    snaps.save(10);
    expect(snaps.restore(5)).toBe(1);
    expect(m.image()).toEqual(again5);
    void at10;

    // back to the start (its zero pages were never written, and read back as zero)
    expect(snaps.restore(-1)).toBe(1);
    expect(snaps.restore(15)).toBe(0); // never kept
    expect(snaps.keptAtOrBefore(4)).toBe(-1);
    snaps.save(0);
    expect(snaps.restore(0)).toBe(1);
  });

  it('keeps the newest agreed hash tick and every kept tick after it, and goes back to it exactly', () => {
    const m = fakeModule();
    let seed = 11;
    const rnd = () => ((seed = (Math.imul(seed, 1103515245) + 12345) >>> 0) / 2 ** 32);
    for (const [s, e] of m.ranges()) for (let a = s; a < e; a++) m.bytes()[a] = Math.floor(rnd() * 256);
    const snaps = new LinearMemorySnapshots(m.exports, 4, 7); // a ring of 4, every 7th tick kept, and every hash tick (30)
    snaps.save(-1);
    expect(snaps.agreedTick).toBe(-1); // the start, until a hash tick is agreed
    const images: Record<number, Uint8Array[]> = {};
    const tick = (t: number) => {
      for (let k = 0; k < 20; k++) m.bytes()[MB + Math.floor(rnd() * MB)] ^= 1 + Math.floor(rnd() * 255);
      images[t] = m.image();
      snaps.save(t);
    };
    for (let t = 0; t <= 35; t++) tick(t);
    expect(snaps.hashAgreed(30)).toBe(true);
    expect(snaps.hashAgreed(31)).toBe(false); // not kept
    expect(snaps.agreedMissed).toBe(1);
    for (let t = 36; t <= 200; t++) tick(t); // 20 kept ticks more than the ring's 4: the agreed one and all after it stay
    expect(snaps.keptAtOrBefore(29)).toBe(-1); // before the agreed tick the ring's size holds: those went (the start remains)
    expect(snaps.restore(30)).toBe(1);
    expect(m.image()).toEqual(images[30]);
    expect(snaps.agreedTick).toBe(30);
    for (let t = 31; t <= 120; t++) tick(t);
    expect(snaps.hashAgreed(90)).toBe(true);
    expect(snaps.hashAgreed(60)).toBe(false); // older than the agreed one
    for (let t = 121; t <= 130; t++) tick(t);
    expect(snaps.keptAtOrBefore(60)).toBeLessThan(60); // the ticks before the new agreed one went with the ring
    expect(snaps.restore(90)).toBe(1);
    expect(m.image()).toEqual(images[90]);
    // back to the start: nothing is agreed any more
    expect(snaps.restore(-1)).toBe(1);
    expect(snaps.agreedTick).toBe(-1);
  });

  it('gives the agreed tick up when the undo log after it passes its bound in bytes', () => {
    const m = fakeModule();
    const snaps = new LinearMemorySnapshots(m.exports, 4, 1);
    snaps.save(-1);
    snaps.save(0);
    expect(snaps.hashAgreed(0)).toBe(true);
    // every tick rewrites the whole sim zone (about 1 MB): the undo log grows by that much per kept tick
    for (let t = 1; t <= 80; t++) {
      m.bytes().fill(t, MB, m.top());
      snaps.save(t);
    }
    expect(snaps.agreedDropped).toBe(1);
    expect(snaps.agreedTick).toBe(-1);
    expect(snaps.peakUndoBytes).toBeLessThanOrEqual((64 << 20) + 2 * MB);
    expect(snaps.deltaBytes).toBeLessThanOrEqual(5 * 2 * MB);
  });

  it('a desync diff names the bytes where the state at the desync differed from the re-simulated one', () => {
    const m = fakeModule();
    const snaps = new LinearMemorySnapshots(m.exports, 4, 1);
    snaps.save(-1);
    const run = (flip: boolean, onlyAgain: boolean) => {
      for (let t = 31; t <= 60; t++) {
        m.bytes()[MB + (t % 9) * SNAPSHOT_PAGE + t] = t;
        if (flip && t === 45) m.bytes()[MB + 77 * SNAPSHOT_PAGE + 5] ^= 0x10; // this peer's state goes wrong
        if (onlyAgain && t === 50) m.bytes()[MB + 200 * SNAPSHOT_PAGE + 1] ^= 0x01; // a change of the second run only (view state)
        snaps.save(t);
      }
    };
    for (let t = 0; t <= 30; t++) snaps.save(t);
    expect(snaps.hashAgreed(30)).toBe(true);
    run(true, false);
    snaps.markSuspect(60);
    expect(snaps.restore(30)).toBe(1);
    expect(m.bytes()[MB + 77 * SNAPSHOT_PAGE + 5]).toBe(0);
    run(false, true);
    const flipped = MB + 77 * SNAPSHOT_PAGE + 5, view = MB + 200 * SNAPSHOT_PAGE + 1;
    expect(snaps.desyncDiff(60, [])).toEqual([[flipped, flipped + 1], [view, view + 1]]);
    expect(snaps.desyncDiff(60, [[view, view + 8]])).toEqual([[flipped, flipped + 1]]);
  });

  it('sizes the ring to the deepest rollback the protocol asks for', () => {
    // 10 ticks back past the last canonical one, every 5th tick kept: 3 kept ticks reach back 15, one more as margin
    expect(LinearMemorySnapshots.ringFor(10, 5)).toBe(5);
    expect(LinearMemorySnapshots.ringFor(10, 1)).toBe(13);
  });
});
