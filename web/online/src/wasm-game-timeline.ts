/**
 * The game behind NetMatch's GameTimeline in the web build: the online match calls of the game's bridge
 * (gcb.h "the online match", Rush2049-Mac/Sources/GameCoreBridge/gcb_match.c) through the Wasm module's exports,
 * and the snapshots of the module's linear memory that those calls ask for.
 *
 * The C side keeps the timeline (gcb_match_advance re-simulates a tick at or below the highest one simulated, with
 * the view off). The snapshots are the host's: gcb_match_begin takes GcbSnapshotOps, and in the web build a small C
 * glue of the web host (lane wasm) passes ops whose save / restore / hash call back into JavaScript through the
 * module's imports (`snapshotImports` below). What a snapshot holds is the list of byte ranges the glue reports
 * (`_gcb_web_snapshot_ranges`): the simulation's statics less the view regions (gcb_view_regions, the match host
 * record) and the kernel's host region, then, last, the sim zone [base, top) of the program heap. A restore writes
 * the ranges back and zeroes what the sim zone had grown past the restored top.
 *
 * The export list this file expects (MatchModuleExports) is the contract with lane wasm.
 */
import type { PackedInput } from '../../../online/lib/protocol/types.js';
import type { TickInputs } from '../../../online/lib/protocol/timeline.js';
import type { GameTimeline } from './net-match.js';

/** The Wasm exports the web host needs for an online match (Emscripten names, leading underscore). */
export interface MatchModuleExports {
  memory: WebAssembly.Memory;
  _malloc(bytes: number): number;
  _free(ptr: number): void;
  /**
   * Web glue over gcb_match_begin: the GcbMatchConfig from these values and GcbSnapshotOps that call the imports
   * rush_snapshot_save(tick), rush_snapshot_restore(tick) -> 0 | 1 and rush_snapshot_hash(outPtr). 0: at tick -1.
   */
  _gcb_web_match_begin(
    resourcesPtr: number,
    venue: number,
    car: number,
    players: number,
    seed: number,
    startAfter: number,
    hashInterval: number,
  ): number;
  /** Web glue: the snapshot's [start, end) byte ranges as u32 pairs at outPtr, the sim zone last; returns the count. */
  _gcb_web_snapshot_ranges(outPtr: number, max: number): number;
  _gcb_match_advance(tickInputsPtr: number): number;
  _gcb_match_rollback_to(tick: number): number;
  _gcb_match_state_hash(tick: number, outPtr: number): number;
  _gcb_match_reset_to_start(): number;
  _gcb_match_simulated_tick(): number;
  _gcb_match_over(): number;
}

/** The function exports of MatchModuleExports (everything but memory). */
export const MATCH_EXPORT_FUNCTIONS = [
  '_malloc',
  '_free',
  '_gcb_web_match_begin',
  '_gcb_web_snapshot_ranges',
  '_gcb_match_advance',
  '_gcb_match_rollback_to',
  '_gcb_match_state_hash',
  '_gcb_match_reset_to_start',
  '_gcb_match_simulated_tick',
  '_gcb_match_over',
] as const;

/** An export that takes or returns a 64-bit value (BigInt in JS) where the web host passes u32 numbers. */
export class ExportSignatureError extends Error {}

/**
 * The module's exports with every call checked: the game module is built with -sMEMORY64=2 (wasm32 underneath, but
 * pointer, size_t and long parameters are i64, so BigInt in JS). The web host calls the u32 wrapper exports lane wasm
 * provides under these names; every argument goes in as a u32 number, and an export that still takes or returns a
 * BigInt fails loudly here, naming itself, instead of corrupting a pointer.
 */
export function checkedMatchExports(raw: MatchModuleExports): MatchModuleExports {
  if (!(raw.memory instanceof WebAssembly.Memory))
    throw new ExportSignatureError('the module exports no memory');
  const checked: Record<string, unknown> = { memory: raw.memory };
  for (const name of MATCH_EXPORT_FUNCTIONS) {
    const fn = raw[name] as unknown;
    if (typeof fn !== 'function') throw new ExportSignatureError(`the module exports no ${name}`);
    checked[name] = (...args: number[]): number => {
      let result: unknown;
      try {
        result = (fn as (...a: number[]) => unknown).apply(
          raw,
          args.map((a) => a >>> 0),
        );
      } catch (e) {
        if (e instanceof TypeError && /bigint/i.test(e.message))
          throw new ExportSignatureError(
            `${name} takes a 64-bit (BigInt) argument; the web host needs its u32 wrapper export (${e.message})`,
          );
        throw e;
      }
      if (typeof result === 'bigint')
        throw new ExportSignatureError(
          `${name} returns a 64-bit (BigInt) value; the web host needs its u32 wrapper export`,
        );
      return result === undefined ? 0 : (result as number);
    };
  }
  return checked as unknown as MatchModuleExports;
}

/** The imports the web glue's snapshot ops call (module `env`). */
export interface SnapshotImports {
  rush_snapshot_save(tick: number): void;
  rush_snapshot_restore(tick: number): number;
  rush_snapshot_hash(outPtr: number): void;
}

export const MATCH_SEATS = 16;
/** GcbTickInputs (gcb.h): tick, canonical, seat_count, inputs[16] u32, nevents, events[16] {type, seat}. */
export const TICK_INPUTS = {
  tick: 0,
  canonical: 4,
  seatCount: 8,
  inputs: 12,
  nevents: 12 + 4 * MATCH_SEATS,
  events: 16 + 4 * MATCH_SEATS,
  size: 16 + 4 * MATCH_SEATS + 8 * MATCH_SEATS,
} as const;
const MAX_RANGES = 64;

const FNV_OFFSET = 0xcbf29ce484222325n;
const FNV_PRIME = 0x100000001b3n;
const MASK64 = (1n << 64n) - 1n;

interface Snapshot {
  tick: number;
  /** [start, end) of every range, in order; their bytes back to back in buf. */
  ranges: [number, number][];
  /** Reused from save to save (it grows when a state needs more): no garbage at every save. */
  buf: Uint8Array;
  bytes: number;
}

/**
 * Snapshots of the module's linear memory, kept in a ring by tick. The ranges are re-read at every save (the sim
 * zone's top moves).
 */
export class LinearMemorySnapshots {
  private readonly ring: (Snapshot | undefined)[];
  private start: Snapshot | undefined;
  saves = 0;
  restores = 0;
  /** Time spent in save() and restore() (ms), for the cost per call. */
  saveMs = 0;
  restoreMs = 0;

  /**
   * `saveEvery`: keep the state of every Nth tick only (and the start). A rollback to a tick whose previous state was
   * not kept goes back to the newest kept tick before it and simulates the ticks between again
   * (WasmGameTimeline.rollbackTo). Copying tens of MB at every tick costs more than re-simulating a few ticks.
   */
  constructor(
    private exports: Pick<MatchModuleExports, 'memory' | '_malloc' | '_free' | '_gcb_web_snapshot_ranges'>,
    ringSize = 64,
    readonly saveEvery = 1,
  ) {
    if ('_gcb_match_advance' in exports) this.exports = checkedMatchExports(exports as MatchModuleExports);
    this.ring = new Array<Snapshot | undefined>(ringSize);
  }

  /** The newest kept tick at or before `tick` (-1: the start), or null when none is kept. */
  keptAtOrBefore(tick: number): number | null {
    let best: number | null = null;
    for (const snap of this.ring) if (snap && snap.tick <= tick && (best === null || snap.tick > best)) best = snap.tick;
    if (best === null && this.start && tick >= -1) best = -1;
    return best;
  }

  /** The [start, end) ranges the glue reports now, the sim zone last. */
  ranges(): [number, number][] {
    const out = this.exports._malloc(MAX_RANGES * 8);
    try {
      const n = Math.min(this.exports._gcb_web_snapshot_ranges(out, MAX_RANGES), MAX_RANGES);
      const view = new DataView(this.exports.memory.buffer);
      const list: [number, number][] = [];
      for (let i = 0; i < n; i++)
        list.push([view.getUint32(out + i * 8, true), view.getUint32(out + i * 8 + 4, true)]);
      return list;
    } finally {
      this.exports._free(out);
    }
  }

  private slotOf(tick: number): number {
    return Math.floor(tick / this.saveEvery) % this.ring.length;
  }

  save(tick: number): void {
    if (tick >= 0 && tick % this.saveEvery !== 0) return;
    const t0 = performance.now();
    const mem = new Uint8Array(this.exports.memory.buffer);
    const ranges = this.ranges();
    const total = ranges.reduce((a, [s, e]) => a + e - s, 0);
    const old = tick < 0 ? this.start : this.ring[this.slotOf(tick)];
    const buf = old && old.buf.length >= total ? old.buf : new Uint8Array(Math.ceil(total * 1.125));
    let at = 0;
    for (const [s, e] of ranges) {
      buf.set(mem.subarray(s, e), at);
      at += e - s;
    }
    const snap: Snapshot = { tick, ranges, buf, bytes: total };
    if (tick < 0) this.start = snap;
    else this.ring[this.slotOf(tick)] = snap;
    this.saves++;
    this.saveMs += performance.now() - t0;
  }

  /** 1 when the state after `tick` was kept and is back, else 0. */
  restore(tick: number): number {
    const snap = tick < 0 ? this.start : this.ring[this.slotOf(tick)];
    if (!snap || snap.tick !== tick) return 0;
    const t0 = performance.now();
    const current = this.ranges();
    const mem = new Uint8Array(this.exports.memory.buffer);
    let at = 0;
    for (const [s, e] of snap.ranges) {
      mem.set(snap.buf.subarray(at, at + e - s), s);
      at += e - s;
    }
    const zone = snap.ranges[snap.ranges.length - 1];
    const liveTop = current.length ? current[current.length - 1][1] : 0;
    const keptTop = zone ? zone[1] : liveTop;
    if (liveTop > keptTop) mem.fill(0, keptTop, liveTop);
    this.restores++;
    this.restoreMs += performance.now() - t0;
    return 1;
  }

  /** The bytes the kept snapshots hold. */
  get keptBytes(): number {
    return [this.start, ...this.ring].reduce((a, s) => a + (s ? s.buf.length : 0), 0);
  }

  /** FNV-1a 64 over the live ranges. */
  hash(): bigint {
    const mem = new Uint8Array(this.exports.memory.buffer);
    let h = FNV_OFFSET;
    for (const [s, e] of this.ranges())
      for (let i = s; i < e; i++) h = ((h ^ BigInt(mem[i])) * FNV_PRIME) & MASK64;
    return h;
  }

  /** The `env` imports the web glue's snapshot ops call. */
  imports(): SnapshotImports {
    return {
      rush_snapshot_save: (tick) => this.save(tick),
      rush_snapshot_restore: (tick) => this.restore(tick),
      rush_snapshot_hash: (outPtr) => {
        new DataView(this.exports.memory.buffer).setBigUint64(outPtr, this.hash(), true);
      },
    };
  }
}

export interface WasmMatchConfig {
  /** The quick start's venue (0-5 TRACK 1-6, 6-13 BATTLE 1-8, 14-17 STUNT 1-4) and car, the players on screen. */
  venue: number;
  car: number;
  players: number;
  /** MatchRequest.seed. */
  seed: number;
  startAfter?: number;
  hashInterval?: number;
  /** The resources folder inside the module's file system. */
  resources?: string;
}

/** The online match calls of the Wasm module as NetMatch's GameTimeline. */
export class WasmGameTimeline implements GameTimeline {
  private readonly ticks: number;
  private readonly hashOut: number;

  private readonly exports: MatchModuleExports;

  constructor(
    exports: MatchModuleExports,
    private readonly localPad: () => PackedInput,
  ) {
    this.exports = checkedMatchExports(exports);
    this.ticks = this.exports._malloc(TICK_INPUTS.size);
    this.hashOut = this.exports._malloc(8);
  }

  /** The canonical start (tick -1). Call once the module is instantiated with LinearMemorySnapshots' imports. */
  begin(config: WasmMatchConfig): void {
    const res = this.cString(config.resources ?? '/resources');
    try {
      const rc = this.exports._gcb_web_match_begin(
        res,
        config.venue,
        config.car,
        config.players,
        config.seed >>> 0,
        config.startAfter ?? 60,
        config.hashInterval ?? 30,
      );
      if (rc !== 0) throw new Error(`gcb_match_begin failed (${rc})`);
    } finally {
      this.exports._free(res);
    }
  }

  readLocalPad(): PackedInput {
    return this.localPad();
  }

  get simulatedTick(): number {
    return this.exports._gcb_match_simulated_tick() | 0; // an i32: -1 before tick 0
  }

  get over(): boolean {
    return this.exports._gcb_match_over() !== 0;
  }

  advance(ti: TickInputs): void {
    const view = new DataView(this.exports.memory.buffer);
    const p = this.ticks;
    if (ti.inputs.length > MATCH_SEATS || ti.events.length > MATCH_SEATS)
      throw new Error(`tick ${ti.tick}: more than ${MATCH_SEATS} seats or events`);
    view.setInt32(p + TICK_INPUTS.tick, ti.tick, true);
    view.setInt32(p + TICK_INPUTS.canonical, ti.canonical ? 1 : 0, true);
    view.setInt32(p + TICK_INPUTS.seatCount, ti.inputs.length, true);
    for (let s = 0; s < MATCH_SEATS; s++)
      view.setUint32(p + TICK_INPUTS.inputs + 4 * s, (ti.inputs[s] ?? 0) >>> 0, true);
    view.setInt32(p + TICK_INPUTS.nevents, ti.events.length, true);
    for (let e = 0; e < MATCH_SEATS; e++) {
      const ev = ti.events[e];
      view.setInt32(p + TICK_INPUTS.events + 8 * e, ev ? ev.type : 0, true);
      view.setInt32(p + TICK_INPUTS.events + 8 * e + 4, ev ? ev.seat : 0, true);
    }
    if (this.exports._gcb_match_advance(p) !== 0)
      throw new Error(`gcb_match_advance: tick ${ti.tick} is not ${this.simulatedTick + 1}`);
  }

  /**
   * Back to the state after tick - 1, or, when that one was not kept (LinearMemorySnapshots saveEvery), after the newest
   * kept tick before it: simulatedTick then says where the game is, and the caller simulates forward from there.
   */
  rollbackTo(tick: number): void {
    if (this.exports._gcb_match_rollback_to(tick) === 0) return;
    const kept = this.snapshots?.keptAtOrBefore(tick - 1);
    if (kept !== null && kept !== undefined && this.exports._gcb_match_rollback_to(kept + 1) === 0) return;
    throw new Error(`gcb_match_rollback_to(${tick}): the state before it was not kept`);
  }

  /** The snapshot store behind the module's snapshot ops (for rollbacks to a tick between kept ones). */
  snapshots: LinearMemorySnapshots | null = null;

  hasStateHash(tick: number): boolean {
    return this.exports._gcb_match_state_hash(tick, this.hashOut) === 1;
  }

  stateHash(tick: number): bigint {
    if (this.exports._gcb_match_state_hash(tick, this.hashOut) !== 1)
      throw new Error(`gcb_match_state_hash(${tick}): no hash held for that tick`);
    return new DataView(this.exports.memory.buffer).getBigUint64(this.hashOut, true);
  }

  resetToStart(): void {
    if (this.exports._gcb_match_reset_to_start() !== 0) throw new Error('gcb_match_reset_to_start failed');
  }

  dispose(): void {
    this.exports._free(this.ticks);
    this.exports._free(this.hashOut);
  }

  private cString(s: string): number {
    const bytes = new TextEncoder().encode(s);
    const p = this.exports._malloc(bytes.length + 1);
    const mem = new Uint8Array(this.exports.memory.buffer);
    mem.set(bytes, p);
    mem[p + bytes.length] = 0;
    return p;
  }
}
