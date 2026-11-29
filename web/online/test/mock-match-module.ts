/**
 * A stand-in for the game's Wasm module in tests: the export list of MatchModuleExports, implemented in TypeScript
 * with the semantics of gcb_match.c (gcb.h "the online match"), its state kept in a real WebAssembly.Memory so that
 * LinearMemorySnapshots saves and restores it as it will the game's.
 *
 * Memory: the simulation's statics at STATICS (the last tick, per-seat positions and modes, the sim zone's top),
 * a view counter inside them that the snapshot ranges leave out (as gcb_view_regions are), and a sim zone from
 * ZONE_BASE that grows by 16 bytes every 100 ticks (as the program heap's sim zone does).
 */
import { EV_AI_TAKEOVER, EV_HUMAN_RETURN, EV_PARK } from '../../../online/lib/protocol/types.js';
import {
  MATCH_SEATS,
  TICK_INPUTS,
  type MatchModuleExports,
  type SnapshotImports,
} from '../src/wasm-game-timeline.js';

const STATICS = 1024;
const TICK = STATICS; // i32: the last simulated tick
const POS = STATICS + 4; // i32[16]
const MODE = POS + 4 * MATCH_SEATS; // i32[16]: 0 human, 1 drone, 2 parked
const TOP = MODE + 4 * MATCH_SEATS; // u32: the sim zone's top
const STATICS_END = TOP + 4;
export const VIEW_COUNTER = 1400; // u32: frames drawn (view side, outside the ranges)
const ZONE_BASE = 4096;
const HEAP_BASE = 32768;

export class MockMatchModule implements MatchModuleExports {
  readonly memory = new WebAssembly.Memory({ initial: 1 });
  private heapTop = HEAP_BASE;
  private snapshots: SnapshotImports | null = null;
  private highest = -1;
  private hashInterval = 30;
  private readonly hashes = new Map<number, bigint>();
  private seed = 0;
  resimulated = 0;

  /** The env imports, as the instantiation would pass them. */
  link(imports: SnapshotImports): void {
    this.snapshots = imports;
  }

  private get view(): DataView {
    return new DataView(this.memory.buffer);
  }

  /** A bump allocator with free lists by size (the snapshot code mallocs and frees small blocks every tick). */
  private readonly freeBlocks = new Map<number, number[]>();
  private readonly blockSize = new Map<number, number>();
  _malloc(bytes: number): number {
    const size = (bytes + 7) & ~7;
    const reused = this.freeBlocks.get(size)?.pop();
    if (reused !== undefined) return reused;
    const p = this.heapTop;
    this.heapTop += size;
    if (this.heapTop > this.memory.buffer.byteLength) throw new Error('mock module heap exhausted');
    this.blockSize.set(p, size);
    return p;
  }
  _free(ptr: number): void {
    const size = this.blockSize.get(ptr);
    if (size === undefined) return;
    const list = this.freeBlocks.get(size) ?? [];
    list.push(ptr);
    this.freeBlocks.set(size, list);
  }

  _gcb_web_match_begin(
    _res: number,
    _venue: number,
    _car: number,
    _players: number,
    seed: number,
    _startAfter: number,
    hashInterval: number,
  ): number {
    if (!this.snapshots) return -1;
    this.seed = seed >>> 0;
    this.hashInterval = hashInterval;
    const v = this.view;
    new Uint8Array(this.memory.buffer).fill(0, STATICS, ZONE_BASE + 4096);
    v.setInt32(TICK, -1, true);
    for (let s = 0; s < MATCH_SEATS; s++) v.setInt32(POS + 4 * s, (this.seed >>> s) & 0xff, true);
    v.setUint32(TOP, ZONE_BASE, true);
    this.highest = -1;
    this.hashes.clear();
    this.snapshots.rush_snapshot_save(-1);
    return 0;
  }

  _gcb_web_snapshot_ranges(out: number, max: number): number {
    const v = this.view;
    const ranges: [number, number][] = [
      [STATICS, STATICS_END],
      [ZONE_BASE, v.getUint32(TOP, true)],
    ];
    const n = Math.min(ranges.length, max);
    for (let i = 0; i < n; i++) {
      v.setUint32(out + 8 * i, ranges[i][0], true);
      v.setUint32(out + 8 * i + 4, ranges[i][1], true);
    }
    return ranges.length;
  }

  _gcb_match_simulated_tick(): number {
    return this.view.getInt32(TICK, true);
  }

  _gcb_match_advance(p: number): number {
    const v = this.view;
    const tick = v.getInt32(p + TICK_INPUTS.tick, true);
    if (tick !== this._gcb_match_simulated_tick() + 1) return -1;
    const resimulating = tick <= this.highest;
    // events first, at the start of the tick
    const nevents = v.getInt32(p + TICK_INPUTS.nevents, true);
    for (let e = 0; e < nevents; e++) {
      const type = v.getInt32(p + TICK_INPUTS.events + 8 * e, true);
      const seat = v.getInt32(p + TICK_INPUTS.events + 8 * e + 4, true);
      const mode = type === EV_AI_TAKEOVER ? 1 : type === EV_PARK ? 2 : type === EV_HUMAN_RETURN ? 0 : -1;
      if (mode >= 0) v.setInt32(MODE + 4 * seat, mode, true);
    }
    // then the pads, one field
    const seats = v.getInt32(p + TICK_INPUTS.seatCount, true);
    for (let s = 0; s < seats; s++) {
      const mode = v.getInt32(MODE + 4 * s, true);
      const pad =
        mode === 1
          ? (tick * 7 + s) & 0xffff
          : mode === 2
            ? 0
            : v.getUint32(p + TICK_INPUTS.inputs + 4 * s, true);
      const pos = v.getInt32(POS + 4 * s, true);
      v.setInt32(POS + 4 * s, (Math.imul(pos, 31) + pad + tick) | 0, true);
    }
    v.setInt32(TICK, tick, true);
    if (tick > 0 && tick % 100 === 0) {
      const top = v.getUint32(TOP, true);
      for (let i = 0; i < 16; i++) v.setUint8(top + i, (tick + i) & 0xff);
      v.setUint32(TOP, top + 16, true);
    }
    if (resimulating) this.resimulated++;
    else v.setUint32(VIEW_COUNTER, v.getUint32(VIEW_COUNTER, true) + 1, true);
    this.highest = Math.max(this.highest, tick);
    this.snapshots!.rush_snapshot_save(tick);
    if (tick % this.hashInterval === 0) {
      const out = this._malloc(8);
      this.snapshots!.rush_snapshot_hash(out);
      this.hashes.set(tick, v.getBigUint64(out, true));
      this._free(out);
    }
    return 0;
  }

  _gcb_match_rollback_to(tick: number): number {
    if (!this.snapshots!.rush_snapshot_restore(tick - 1)) return -1;
    for (const t of [...this.hashes.keys()]) if (t >= tick) this.hashes.delete(t);
    return 0;
  }

  _gcb_match_state_hash(tick: number, out: number): number {
    const h = this.hashes.get(tick);
    if (h === undefined) return 0;
    this.view.setBigUint64(out, h, true);
    return 1;
  }

  _gcb_match_reset_to_start(): number {
    if (!this.snapshots!.rush_snapshot_restore(-1)) return -1;
    this.hashes.clear();
    return 0;
  }

  _gcb_match_over(): number {
    return 0;
  }

  zoneTop(): number {
    return this.view.getUint32(TOP, true);
  }
}
