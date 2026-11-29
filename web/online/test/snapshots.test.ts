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

  it('keeps the newest agreed hash tick, goes back to it, and finds where a desynced state differed', () => {
    const m = fakeModule();
    let seed = 11;
    const rnd = () => ((seed = (Math.imul(seed, 1103515245) + 12345) >>> 0) / 2 ** 32);
    for (const [s, e] of m.ranges()) for (let a = s; a < e; a++) m.bytes()[a] = Math.floor(rnd() * 256);
    const snaps = new LinearMemorySnapshots(m.exports, 4, 1);
    snaps.save(-1);
    expect(snaps.agreedTick).toBe(-1); // the start, until a hash tick is agreed
    const touch = (n: number) => {
      for (let k = 0; k < n; k++) m.bytes()[MB + Math.floor(rnd() * MB)] ^= 1 + Math.floor(rnd() * 255);
    };
    touch(30);
    const at30 = m.image();
    snaps.captureCandidate(30);
    touch(30);
    m.bytes()[MB + 5 * SNAPSHOT_PAGE] ^= 0x40; // a page tick 60 changes and tick 30 did not: the rebase must keep tick 30's byte there
    const at60 = m.image();
    snaps.captureCandidate(60);
    expect(snaps.promoteAgreed(60)).toBe(true); // 60's verdict first: 30 is dropped with it
    expect(snaps.agreedTick).toBe(60);
    expect(snaps.promoteAgreed(30)).toBe(false);
    touch(30);
    const at90 = m.image();
    snaps.captureCandidate(90);
    touch(10);
    snaps.captureCandidate(120);
    // tick 90 agreed after 120 was captured: 120 is rebased on the new agreed image
    expect(snaps.promoteAgreed(90)).toBe(true);
    touch(10);
    const good150 = m.image();
    const flipped = MB + 77 * SNAPSHOT_PAGE + 5;
    m.bytes()[flipped] ^= 0x01; // this peer's state goes wrong
    snaps.captureCandidate(150);
    // the desync at 150: back to 90
    snaps.markSuspect(150);
    expect(snaps.withAgreedRestore(() => snaps.restore(90))).toBe(1);
    expect(m.image()).toEqual(at90);
    // the re-simulation: the same state at 150 but for the flipped byte (and a view-state byte, which the compare leaves out)
    m.ranges().forEach(([lo], i) => m.bytes().set(good150[i], lo));
    m.bytes()[MB + 300 * SNAPSHOT_PAGE + 1] ^= 0x10;
    snaps.captureCandidate(150);
    expect(snaps.desyncDiff(150, [[MB + 300 * SNAPSHOT_PAGE, MB + 300 * SNAPSHOT_PAGE + 8]])).toEqual([[flipped, flipped + 1]]);
    // the rebase: tick 120's candidate, restored through the agreed image of 90, would be at120; here: 60 and 90 restore exactly
    expect(snaps.withAgreedRestore(() => snaps.restore(90))).toBe(1);
    expect(m.image()).toEqual(at90);
    void at30;
    void at60;
  });

  it('rebases the newer candidates when an older one is agreed', () => {
    const m = fakeModule();
    const snaps = new LinearMemorySnapshots(m.exports, 4, 1);
    snaps.save(-1);
    m.bytes()[MB + 3 * SNAPSHOT_PAGE] = 1; // tick 30 changes page 3 ...
    snaps.captureCandidate(30);
    m.bytes()[MB + 3 * SNAPSHOT_PAGE] = 0; // ... and tick 60 has it as the start had it: not a page of 60's candidate
    m.bytes()[MB + 8 * SNAPSHOT_PAGE] = 2;
    const at60 = m.image();
    snaps.captureCandidate(60);
    expect(snaps.promoteAgreed(30)).toBe(true);
    expect(snaps.promoteAgreed(60)).toBe(true);
    m.bytes()[MB + 20 * SNAPSHOT_PAGE] = 5;
    expect(snaps.withAgreedRestore(() => snaps.restore(60))).toBe(1);
    expect(m.image()).toEqual(at60);
  });

  it('candidates rebased again and again stay one piece per page', () => {
    const m = fakeModule();
    const snaps = new LinearMemorySnapshots(m.exports, 4, 1);
    snaps.save(-1);
    // the same 50 pages change at every hash tick; five verdicts are always pending
    const tick = (t: number) => {
      for (let p = 0; p < 50; p++) m.bytes()[MB + p * SNAPSHOT_PAGE] = t & 255;
      snaps.captureCandidate(t);
    };
    for (let t = 30; t <= 150; t += 30) tick(t);
    for (let t = 180; t <= 3000; t += 30) {
      tick(t);
      expect(snaps.promoteAgreed(t - 150)).toBe(true);
    }
    // 6 candidates of at most 50 pages each (their own, or the agreed state's old bytes)
    expect(snaps.candidateBytes).toBeLessThanOrEqual(6 * 50 * SNAPSHOT_PAGE);
    const at3000 = m.image();
    for (let t = 2880; t <= 3000; t += 30) expect(snaps.promoteAgreed(t)).toBe(true);
    m.bytes()[MB] = 99;
    expect(snaps.withAgreedRestore(() => snaps.restore(3000))).toBe(1);
    expect(m.image()).toEqual(at3000);
  });

  it('a desync diff names the bytes that differed', () => {
    const m = fakeModule();
    const snaps = new LinearMemorySnapshots(m.exports, 4, 1);
    snaps.save(-1);
    m.bytes()[MB + 10] = 1;
    snaps.captureCandidate(30);
    expect(snaps.promoteAgreed(30)).toBe(true);
    m.bytes()[MB + 2 * SNAPSHOT_PAGE + 3] = 9; // the wrong state
    m.bytes()[MB + 2 * SNAPSHOT_PAGE + 4] = 9;
    m.bytes()[MB + 9 * SNAPSHOT_PAGE] = 7; // a change both states share
    snaps.captureCandidate(60);
    snaps.markSuspect(60);
    expect(snaps.withAgreedRestore(() => snaps.restore(30))).toBe(1);
    expect(m.bytes()[MB + 2 * SNAPSHOT_PAGE + 3]).toBe(0);
    m.bytes()[MB + 9 * SNAPSHOT_PAGE] = 7;
    snaps.captureCandidate(60);
    expect(snaps.desyncDiff(60, [])).toEqual([[MB + 2 * SNAPSHOT_PAGE + 3, MB + 2 * SNAPSHOT_PAGE + 5]]);
  });

  it('sizes the ring to the deepest rollback the protocol asks for', () => {
    // 10 ticks back past the last canonical one, every 5th tick kept: 3 kept ticks reach back 15, one more as margin
    expect(LinearMemorySnapshots.ringFor(10, 5)).toBe(5);
    expect(LinearMemorySnapshots.ringFor(10, 1)).toBe(13);
  });
});
