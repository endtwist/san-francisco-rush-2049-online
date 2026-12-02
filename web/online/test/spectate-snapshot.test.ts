/**
 * The spectator's snapshot (spectate-snapshot.ts): the host's state after a kept tick, as what differs from the start, packed, deflated,
 * inflated and written over another machine's start; that machine then holds the host's state at the tick, byte for byte in the ranges.
 * Over plain WebAssembly memories with ranges like the game's (snapshots.test.ts).
 */
import { describe, expect, it } from 'vitest';
import { LinearMemorySnapshots, PieceList, SNAPSHOT_PAGE } from '../src/wasm-game-timeline.js';
import { makeSnapshotImage, packPieces, readSnapshotImage, unpackPieces } from '../src/spectate-snapshot.js';

const MB = 1 << 20;

function fakeModule(fill: (bytes: Uint8Array, ranges: [number, number][]) => void) {
  const memory = new WebAssembly.Memory({ initial: (4 * MB) / 65536, maximum: (8 * MB) / 65536 });
  let zoneTop = 2 * MB + 12345;
  const ranges = (): [number, number][] => [
    [0x10003, 0x10003 + 70001],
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
  fill(bytes(), ranges());
  const image = () => ranges().map(([s, e]) => bytes().slice(s, e));
  return { exports, memory, bytes, image, ranges, setTop: (t: number) => (zoneTop = t), top: () => zoneTop };
}

/** Every peer's start: the same bytes (a seeded fill). */
function startFill(bytes: Uint8Array, ranges: [number, number][]) {
  let seed = 5;
  for (const [s, e] of ranges) for (let a = s; a < e; a++) bytes[a] = (seed = (Math.imul(seed, 1103515245) + 12345) >>> 0) >>> 24;
}

describe('the spectator snapshot', () => {
  it('turns another machine\'s start into the host\'s state at a kept tick', async () => {
    const host = fakeModule(startFill);
    const spectator = fakeModule(startFill);
    const snaps = new LinearMemorySnapshots(host.exports, 64, 1);
    snaps.save(-1);
    let seed = 9;
    const rnd = () => ((seed = (Math.imul(seed, 1103515245) + 12345) >>> 0) / 2 ** 32);
    const at: Record<number, { image: Uint8Array[]; top: number }> = {};
    for (let t = 0; t <= 40; t++) {
      for (let k = 0; k < 30; k++) host.bytes()[MB + Math.floor(rnd() * MB)] ^= 1 + Math.floor(rnd() * 255);
      host.bytes()[0x10003 + Math.floor(rnd() * 70001)] ^= 0x40;
      if (t % 10 === 5) {   // the zone grows by a page now and then
        const top = host.setTop(host.top() + SNAPSHOT_PAGE + 3);
        for (let a = top - SNAPSHOT_PAGE - 3; a < top; a++) host.bytes()[a] = 0x77;
      }
      at[t] = { image: host.image(), top: host.top() };
      snaps.save(t);
    }
    // the state of tick 20 while the ring holds up to 40: the newer ticks' undo applied to copies, the anchor left as it is
    const anchorBefore = host.image();
    const made = await makeSnapshotImage(snaps, 20);
    expect(made).not.toBe(null);
    expect(host.image()).toEqual(anchorBefore);
    const cost = made!.cost;
    expect(cost.tick).toBe(20);
    expect(cost.rawBytes).toBeLessThan(at[20].top - MB);   // what changed since the start, not the whole state
    expect(cost.packedBytes).toBeLessThan(cost.rawBytes);
    // the spectator: its own start, then the image written over it
    const sSnaps = new LinearMemorySnapshots(spectator.exports, 1, 1);
    sSnaps.save(-1);
    const { state } = await readSnapshotImage(made!.image);
    expect(state.tick).toBe(20);
    expect(state.top).toBe(at[20].top);
    let reserved = 0;
    sSnaps.writeImage(state.top, state.pieces, (end) => ((reserved = end), true));
    expect(reserved).toBe(at[20].top);
    spectator.setTop(state.top);   // the zone's top came with the state (the game's statics hold it)
    expect(spectator.image()).toEqual(at[20].image);
    expect(await makeSnapshotImage(snaps, 41)).toBe(null);   // never kept
  });

  it('zeroes what the spectator held past the snapshot\'s top', () => {
    const spectator = fakeModule(startFill);
    const sSnaps = new LinearMemorySnapshots(spectator.exports, 1, 1);
    const top = spectator.top() - 5000;
    sSnaps.writeImage(top, [{ address: MB + 10, bytes: new Uint8Array([1, 2, 3]) }], () => true);
    expect(Array.from(spectator.bytes().subarray(MB + 10, MB + 13))).toEqual([1, 2, 3]);
    expect(spectator.bytes().subarray(top, top + 5000).every((b) => b === 0)).toBe(true);
    expect(() => sSnaps.writeImage(top, [], () => false)).toThrow(/cannot grow/);
  });

  it('packs and unpacks its pieces, and refuses a damaged image', () => {
    const src = new Uint8Array(3 * SNAPSHOT_PAGE).map((_, i) => i & 0xff);
    const pieces = new PieceList();
    pieces.add(src, 100, 50);
    pieces.add(src, SNAPSHOT_PAGE, 7);
    const raw = packPieces(33, 2 * SNAPSHOT_PAGE, pieces);
    const back = unpackPieces(raw);
    expect(back.tick).toBe(33);
    expect(back.pieces.map((p) => [p.address, Array.from(p.bytes)])).toEqual([
      [100, Array.from(src.subarray(100, 150))],
      [SNAPSHOT_PAGE, Array.from(src.subarray(SNAPSHOT_PAGE, SNAPSHOT_PAGE + 7))],
    ]);
    expect(() => unpackPieces(raw.subarray(0, raw.length - 1))).toThrow();
    const bad = raw.slice();
    bad[0] ^= 1;
    expect(() => unpackPieces(bad)).toThrow(/not a spectator snapshot/);
    expect(() => unpackPieces(packPieces(1, 120, pieces))).toThrow(/past the top/);
  });
});
