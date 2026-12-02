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
/** The room the snapshot range list starts with (it grows to what the glue reports). */
const MIN_RANGES = 64;

const FNV_OFFSET = 0xcbf29ce484222325n;
const FNV_PRIME = 0x100000001b3n;
const MASK64 = (1n << 64n) - 1n;

/** Snapshot granularity: states are compared and kept in pieces of at most one 4 KB page of the linear memory's address space. */
export const SNAPSHOT_PAGE = 4096;

/**
 * The page compare, in Wasm: `differs(a, b, n)` is 1 when the n bytes at a in the game's memory ("live") differ from the n
 * bytes at b in an image memory ("base": the anchor or the start), 16 bytes at a time (SIMD, two memories). Assembled from:
 *
 *   (module (import "env" "live" (memory $live 1)) (import "env" "base" (memory $base 1))
 *     (func (export "differs") (param $a i32) (param $b i32) (param $n i32) (result i32)
 *       ;; while n >= 16: if any_true(xor(v128.load $live a, v128.load $base b)) return 1; a, b += 16; n -= 16
 *       ;; then byte by byte: if load8_u $live a != load8_u $base b return 1
 *       (i32.const 0)))
 *
 * (wasm-as --enable-multimemory --enable-simd). A JS compare of the ~35 MB state costs about 20 times a copy of it; this costs
 * about as much as the copy. Where the engine has no multi-memory or SIMD, the JS compare stands in (sameBytes).
 */
const PAGE_DIFF_WASM =
  'AGFzbQEAAAABCAFgA39/fwF/AhkCA2VudgRsaXZlAgABA2VudgRiYXNlAgABAwIBAAcLAQdkaWZmZXJzAAAKdwF1AAJAA0AgAkEQSQ0BIAD9AAQAIAH9AEQBAP1R/VMEQEEBDwsgAEEQaiEAIAFBEGohASACQRBrIQIMAAsACwJAA0AgAkUNASAALQAAIAEtQAEARwRAQQEPCyAAQQFqIQAgAUEBaiEBIAJBAWshAgwACwALQQAL';
let pageDiffModule: WebAssembly.Module | null | undefined;
function pageDiffFor(live: WebAssembly.Memory, base: WebAssembly.Memory): ((a: number, b: number, n: number) => number) | null {
  if (pageDiffModule === undefined) {
    try {
      const bin = atob(PAGE_DIFF_WASM);
      const bytes = new Uint8Array(bin.length);
      for (let i = 0; i < bin.length; i++) bytes[i] = bin.charCodeAt(i);
      pageDiffModule = new WebAssembly.Module(bytes);
    } catch {
      pageDiffModule = null;
    }
  }
  if (!pageDiffModule) return null;
  try {
    const inst = new WebAssembly.Instance(pageDiffModule, { env: { live, base } });
    return inst.exports.differs as (a: number, b: number, n: number) => number;
  } catch {
    return null;
  }
}

/** The start state (tick -1): every range in full, in a memory of its own (the page compare reads it). Each range's bytes sit at
 * an offset congruent to its address mod 8. */

/** A memory that mirrors the game's address space (a byte of state at its own address): only the pages written are resident. */
class MirrorMemory {
  readonly memory = new WebAssembly.Memory({ initial: 1 });
  bytes = new Uint8Array(this.memory.buffer);
  /** The page compare against the game's memory, or null (JS compare). */
  readonly differs: ((a: number, b: number, n: number) => number) | null;

  constructor(private readonly live: WebAssembly.Memory | null) {
    this.differs = live ? pageDiffFor(live, this.memory) : null;
  }

  /** Room for addresses below `top`. */
  reach(top: number): void {
    const need = Math.ceil(top / 65536) - this.memory.buffer.byteLength / 65536;
    if (need > 0) {
      this.memory.grow(need);
      this.bytes = new Uint8Array(this.memory.buffer);
    }
  }

  /** Whether len bytes at address a differ between the game's memory and this one. */
  differ(mem: Uint8Array, a: number, len: number): boolean {
    if (this.differs) return this.differs(a, a, len) !== 0;
    const m = this.bytes;
    for (let i = a, e = a + len; i < e; i++) if (mem[i] !== m[i]) return true;
    return false;
  }
}

/** Pieces of memory (address, length, offset of their bytes in buf), back to back in a reusable buffer. */
export class PieceList {
  pieces = new Int32Array(3 * 64);
  buf = new Uint8Array(16 * SNAPSHOT_PAGE);
  count = 0;
  bytes = 0;

  clear(): void {
    this.count = 0;
    this.bytes = 0;
  }

  add(src: Uint8Array, a: number, len: number): void {
    this.push(a, src.subarray(a, a + len));
  }

  /** A piece of len bytes for address a whose bytes are at `off` in `buf` (another list's buffer). */
  addFrom(buf: Uint8Array, off: number, a: number, len: number): void {
    this.push(a, buf.subarray(off, off + len));
  }

  private push(a: number, bytes: Uint8Array): void {
    const len = bytes.length;
    if (3 * (this.count + 1) > this.pieces.length) {
      const grown = new Int32Array(this.pieces.length * 2);
      grown.set(this.pieces);
      this.pieces = grown;
    }
    if (this.bytes + len > this.buf.length) {
      const grown = new Uint8Array(Math.max(this.buf.length * 2, this.bytes + len));
      grown.set(this.buf.subarray(0, this.bytes));
      this.buf = grown;
    }
    const p = 3 * this.count++;
    this.pieces[p] = a;
    this.pieces[p + 1] = len;
    this.pieces[p + 2] = this.bytes;
    this.buf.set(bytes, this.bytes);
    this.bytes += len;
  }

  /** Write every piece back at its address (newest piece last: an address in two pieces gets the later one). */
  writeTo(dst: Uint8Array): void {
    for (let k = 0; k < this.count; k++) {
      const a = this.pieces[3 * k], len = this.pieces[3 * k + 1], off = this.pieces[3 * k + 2];
      dst.set(this.buf.subarray(off, off + len), a);
    }
  }

  get allocated(): number {
    return this.buf.length + this.pieces.byteLength;
  }
}

/** A kept tick after the start. `undo` turns the anchor from the next newer kept tick's state back into this one's. */
interface KeptTick {
  tick: number;
  /** The ranges at the save (the last one, the sim zone, ends at its top then). */
  ranges: [number, number][];
  undo: PieceList;
}

/** Kept ticks at most while a verdict is awaited (the ring keeps every kept tick from the agreed one on; past this the oldest go). */
const MAX_KEPT_FROM_AGREED = 1024;
/** And at most these bytes of undo log while it does (verdicts that lag for long: the agreed tick is given up, the start remains). */
const MAX_UNDO_BYTES_FROM_AGREED = 64 << 20;
/** Undo lists kept for reuse. */
const SPARE_LISTS = 32;

/** Each [start, end) range in pieces cut at the page boundaries of the address space. */
function forEachPiece(ranges: [number, number][], fn: (a: number, len: number) => void): void {
  for (const [s, e] of ranges)
    for (let a = s; a < e; ) {
      const end = Math.min(e, (Math.floor(a / SNAPSHOT_PAGE) + 1) * SNAPSHOT_PAGE);
      fn(a, end - a);
      a = end;
    }
}

/**
 * Snapshots of the module's linear memory, as an undo log. Two images mirror the game's address space in memories of their own:
 * the start (tick -1), and the anchor, the state of the newest kept tick. Each older kept tick holds only the anchor's bytes that
 * the next save overwrote: the pages that changed between the two (a few dozen of the ~8,500 pages of a race's state, against the
 * full ~35 MB copy per kept tick a plain ring costs). The ranges are re-read at every save (the sim zone's top moves).
 *
 * - A save compares every page of the ranges with the anchor (Wasm SIMD over the two memories: about the cost of one copy), keeps
 *   the anchor's old bytes of the pages that differ as the previous kept tick's undo, and copies the new bytes into the anchor.
 * - A restore undoes the anchor back to that tick, drops the newer kept ticks (the re-simulation keeps them again), writes the
 *   anchor over the tick's ranges, and zeroes what the sim zone had grown past the restored top.
 * - The start is written only where it is not zero (a fresh memory reads zero), and a restore of the start writes it back the same
 *   way the anchor is written.
 */
export class LinearMemorySnapshots {
  private kept: KeptTick[] = [];
  private start: { ranges: [number, number][]; image: MirrorMemory } | undefined;
  private anchor: MirrorMemory | undefined;
  private spare: PieceList[] = [];
  saves = 0;
  restores = 0;
  /** Time spent in save() and restore() (ms), for the cost per call. */
  saveMs = 0;
  restoreMs = 0;
  /** Pages the last save found changed. */
  lastSavePieces = 0;

  /**
   * `saveEvery`: keep the state of every Nth tick only (and the start). A rollback to a tick whose previous state was
   * not kept goes back to the newest kept tick before it and simulates the ticks between again
   * (WasmGameTimeline.rollbackTo). `ringSize`: how many kept ticks after the start (LinearMemorySnapshots.ringFor).
   */
  constructor(
    private exports: Pick<MatchModuleExports, 'memory' | '_malloc' | '_free' | '_gcb_web_snapshot_ranges'>,
    private readonly ringSize = 64,
    readonly saveEvery = 1,
  ) {
    if ('_gcb_match_advance' in exports) this.exports = checkedMatchExports(exports as MatchModuleExports);
  }

  /**
   * The kept ticks a match needs: a rollback goes back at most `rollbackWindow` ticks past the last canonical one (the protocol
   * stalls rather than predict further), plus up to saveEvery - 1 ticks to the kept tick before it; `margin` more kept ticks
   * cover a rollback a little deeper (a host change). Anything deeper goes back to the start and simulates forward.
   */
  static ringFor(rollbackWindow: number, saveEvery: number, margin = 1): number {
    return Math.ceil((rollbackWindow + 1) / saveEvery) + 1 + margin;
  }

  /** The newest kept tick at or before `tick` (-1: the start), or null when none is kept. */
  keptAtOrBefore(tick: number): number | null {
    let best: number | null = null;
    for (const k of this.kept) if (k.tick <= tick && (best === null || k.tick > best)) best = k.tick;
    if (best === null && this.start && tick >= -1) best = -1;
    return best;
  }

  /** The [start, end) ranges the glue reports now, the sim zone last. */
  ranges(): [number, number][] {
    for (;;) {
      const room = this.rangeRoom;
      const out = this.exports._malloc(room * 8);
      try {
        const n = this.exports._gcb_web_snapshot_ranges(out, room);
        // a range list that did not fit: again with room for all of them (the view regions grow with the game's)
        if (n > room) {
          this.rangeRoom = n + 16;
          continue;
        }
        const view = new DataView(this.exports.memory.buffer);
        const list: [number, number][] = [];
        for (let i = 0; i < n; i++)
          list.push([view.getUint32(out + i * 8, true), view.getUint32(out + i * 8 + 4, true)]);
        return list;
      } finally {
        this.exports._free(out);
      }
    }
  }
  /** Room for this many ranges in the glue's list (grown when the glue reports more). */
  private rangeRoom = MIN_RANGES;

  private liveMemory(): WebAssembly.Memory | null {
    return this.exports.memory instanceof WebAssembly.Memory ? this.exports.memory : null;
  }

  /**
   * Which ticks to keep, in place of every saveEvery-th one (the start is always kept): the match run keeps the newest canonical
   * tick of a step and, between those, one tick in so many (OnlineMatchRun.keepTick). The rollbacks then go back to the newest
   * kept tick before their tick and simulate forward from there, as with saveEvery.
   */
  keepTick: ((tick: number) => boolean) | null = null;

  /** The newest kept tick (-1: the start), or null when nothing is kept. */
  get newestKept(): number | null {
    if (this.kept.length) return this.kept[this.kept.length - 1].tick;
    return this.start ? -1 : null;
  }

  save(tick: number): void {
    // keepTick decides (OnlineMatchRun keeps the hash ticks it simulates on canonical inputs among others); without it every saveEvery-th
    // tick and every hash tick: the newest hash tick every peer agreed on is where a desync re-syncs from (hashAgreed)
    if (tick >= 0 && !(this.keepTick ? this.keepTick(tick) : tick % this.saveEvery === 0 || tick % this.hashInterval === 0)) return;
    const t0 = performance.now();
    if (tick < 0) this.saveStart();
    else this.saveKept(tick);
    this.saves++;
    this.saveMs += performance.now() - t0;
  }

  private saveStart() {
    const mem = new Uint8Array(this.exports.memory.buffer);
    const ranges = this.ranges();
    const image = new MirrorMemory(this.liveMemory());
    image.reach(top(ranges));
    forEachPiece(ranges, (a, len) => {
      if (image.differ(mem, a, len)) image.bytes.set(mem.subarray(a, a + len), a); // only what is not zero
    });
    this.start = { ranges, image };
    for (const k of this.kept) this.recycle(k.undo);
    this.kept = [];
  }

  private saveKept(tick: number) {
    const mem = new Uint8Array(this.exports.memory.buffer);
    const ranges = this.ranges();
    if (!this.anchor) this.anchor = new MirrorMemory(this.liveMemory());
    const anchor = this.anchor;
    anchor.reach(top(ranges));
    const newest = this.kept[this.kept.length - 1];
    // a save that does not follow the newest kept tick (no restore between): the kept ticks no longer chain to it
    if (newest && newest.tick >= tick) this.dropFrom(0);
    const prev = this.kept[this.kept.length - 1];
    const undo = prev ? prev.undo : null;
    undo?.clear();
    let changed = 0;
    forEachPiece(ranges, (a, len) => {
      if (!anchor.differ(mem, a, len)) return;
      undo?.add(anchor.bytes, a, len);
      anchor.bytes.set(mem.subarray(a, a + len), a);
      changed++;
    });
    this.kept.push({ tick, ranges, undo: this.spare.pop() ?? new PieceList() });
    this.kept[this.kept.length - 1].undo.clear();
    // the oldest go past the ring's size, but not the agreed tick or any after it (a restore of it undoes every newer one), up to a bound
    let undoBytes = this.deltaBytes;
    while (
      this.kept.length > this.ringSize &&
      (this.agreed === null ||
        this.kept[0].tick < this.agreed ||
        this.kept.length > MAX_KEPT_FROM_AGREED ||
        undoBytes > MAX_UNDO_BYTES_FROM_AGREED)
    ) {
      if (this.kept[0].tick === this.agreed) {
        this.agreed = null;
        this.agreedDropped++;
      }
      const gone = this.kept.shift()!;
      undoBytes -= gone.undo.bytes;
      this.recycle(gone.undo);
    }
    this.lastSavePieces = changed;
    if (this.kept.length > this.peakKept) this.peakKept = this.kept.length;
    if (undoBytes > this.peakUndoBytes) this.peakUndoBytes = undoBytes;
    const held = this.keptBytes;
    if (held > this.peakKeptBytes) this.peakKeptBytes = held;
  }

  /** An undo list no kept tick uses any more: reused by the next save, or left to the collector past a few (after a long wait for a
   *  verdict the ring shrinks back, and so does what it holds). */
  private recycle(u: PieceList) {
    if (this.spare.length < SPARE_LISTS) this.spare.push(u);
  }

  /** Forget the kept ticks from index i on (their undo buffers are reused). */
  private dropFrom(i: number) {
    for (const k of this.kept.splice(i)) {
      if (k.tick === this.agreed) this.agreed = null;
      this.recycle(k.undo);
    }
  }

  /** 1 when the state after `tick` was kept and is back, else 0. */
  restore(tick: number): number {
    const i = tick < 0 ? -1 : this.kept.findIndex((k) => k.tick === tick);
    if (!this.start || (tick >= 0 && i < 0)) return 0;
    const t0 = performance.now();
    const current = this.ranges();
    const mem = new Uint8Array(this.exports.memory.buffer);
    let ranges: [number, number][];
    let image: Uint8Array;
    if (tick < 0) {
      ranges = this.start.ranges;
      image = this.start.image.bytes;
      this.dropFrom(0); // the next save compares with the anchor as it is and keeps no undo
    } else {
      // the anchor back to that tick: the undo of every newer kept tick, newest first
      const anchor = this.anchor!;
      for (let k = this.kept.length - 2; k >= i; k--) this.kept[k].undo.writeTo(anchor.bytes);
      this.dropFrom(i + 1);
      this.kept[i].undo.clear();
      ranges = this.kept[i].ranges;
      image = anchor.bytes;
    }
    for (const [s, e] of ranges) mem.set(image.subarray(s, e), s);
    const keptTop = top(ranges);
    const liveTop = top(current);
    if (liveTop > keptTop) mem.fill(0, keptTop, liveTop);
    this.restores++;
    this.restoreMs += performance.now() - t0;
    return 1;
  }

  // ---- the agreed state: the newest hash tick every peer's hash agreed on (desync re-sync, WasmGameTimeline.rewindToAgreed)
  //
  // Hash ticks are kept (OnlineMatchRun.keepTick: those simulated on canonical inputs). When the verdict for a kept one is unanimous, it becomes the agreed tick, and the ring keeps it and every
  // kept tick after it: a desync then restores it as a rollback restores any kept tick (the undo of every newer one), instead of
  // going back to the start. Nothing is copied for it: the saves already keep what a restore needs.
  // For the record of a desync, the state at the tick it was found at is kept aside (markSuspect) for the pages that changed since the
  // agreed tick; once the re-simulation has kept that tick again, desyncDiff compares the two.

  /** The protocol's hash interval: without keepTick, those ticks are always kept. */
  hashInterval = 30;
  private agreed: number | null = null;
  /** The state at the desync's tick, for the pages that changed after the agreed tick (page -> its bytes). */
  private suspect: { tick: number; agreed: number; pages: Map<number, Uint8Array> } | null = null;
  /** Hash ticks agreed, unanimous verdicts for a tick the ring no longer kept, agreed ticks given up for the ring's bounds. */
  agreedPromotions = 0;
  agreedMissed = 0;
  agreedDropped = 0;
  /** The most kept ticks, undo-log bytes and bytes held in all (keptBytes) the ring has had. */
  peakKept = 0;
  peakUndoBytes = 0;
  peakKeptBytes = 0;

  /** The newest agreed tick (-1: the start, until a hash tick is agreed), or null before the start was saved. */
  get agreedTick(): number | null {
    return this.agreed ?? (this.start ? -1 : null);
  }

  /** Every peer's hash after `tick` agreed (this peer's among them): the state there is the one a desync goes back to. */
  hashAgreed(tick: number): boolean {
    if (this.agreed !== null && tick <= this.agreed) return false;
    if (!this.kept.some((k) => k.tick === tick)) {
      this.agreedMissed++;
      return false;
    }
    this.agreed = tick;
    this.agreedPromotions++;
    return true;
  }

  /** The pages the saves found changed from kept tick index `from` to `to` (the undo of each kept tick between), address order. */
  private changedPages(from: number, to: number): Map<number, [number, number, number, PieceList][]> {
    const pages = new Map<number, [number, number, number, PieceList][]>();
    for (let k = from; k < to; k++) {
      const u = this.kept[k].undo;
      for (let q = 0; q < u.count; q++) {
        const a = u.pieces[3 * q], len = u.pieces[3 * q + 1], off = u.pieces[3 * q + 2];
        const page = Math.floor(a / SNAPSHOT_PAGE);
        const list = pages.get(page);
        if (list) list.push([a, len, off, u]);
        else pages.set(page, [[a, len, off, u]]);
      }
    }
    return pages;
  }

  /**
   * A desync was found at hash tick `tick`, and the game goes back to the agreed tick: keep aside the state at `tick` (restored from
   * the ring) for the pages that changed after the agreed tick. The caller restores the agreed tick next.
   */
  markSuspect(tick: number): void {
    this.suspect = null;
    const agreed = this.agreed;
    const iA = agreed === null ? -1 : this.kept.findIndex((k) => k.tick === agreed);
    const iD = this.kept.findIndex((k) => k.tick === tick);
    if (agreed === null || iA < 0 || iD <= iA) return;
    const changed = this.changedPages(iA, iD);
    this.restore(tick);
    const mem = new Uint8Array(this.exports.memory.buffer);
    const pages = new Map<number, Uint8Array>();
    for (const page of changed.keys()) pages.set(page, mem.slice(page * SNAPSHOT_PAGE, (page + 1) * SNAPSHOT_PAGE));
    this.suspect = { tick, agreed, pages };
  }

  /**
   * After a re-sync's re-simulation has kept the suspect's tick again (the live state is that tick's): where the suspect (the state this
   * peer had there) differs from the state now, less the holes (what the hash leaves out), as [start, end) runs in address order, at
   * most `max`. Null when there is no suspect for `tick` or the ring no longer holds the ticks between.
   */
  desyncDiff(tick: number, holes: [number, number][], max = 16): [number, number][] | null {
    const was = this.suspect;
    if (!was || was.tick !== tick) return null;
    const iA = this.kept.findIndex((k) => k.tick === was.agreed);
    const iD = this.kept.findIndex((k) => k.tick === tick);
    if (iA < 0 || iD <= iA) return null;
    const mem = new Uint8Array(this.exports.memory.buffer);
    const ranges = this.ranges();
    const sortedHoles = [...holes].sort((a, b) => a[0] - b[0]);
    const counted = (a: number) => ranges.some(([lo, hi]) => a >= lo && a < hi) && !sortedHoles.some(([lo, hi]) => a >= lo && a < hi);
    const runs: [number, number][] = [];
    const differs = (a: number) => {
      const last = runs[runs.length - 1];
      if (last && last[1] === a) last[1] = a + 1;
      else if (runs.length < max) runs.push([a, a + 1]);
    };
    // the pages the first run changed after the agreed tick: their bytes then against now
    for (const [page, bytes] of was.pages)
      for (let i = 0; i < SNAPSHOT_PAGE; i++) {
        const a = page * SNAPSHOT_PAGE + i;
        if (bytes[i] !== mem[a] && counted(a)) differs(a);
      }
    // the pages only the re-simulation changed: the first run had them as at the agreed tick (the oldest undo that holds them)
    const again = this.changedPages(iA, iD);
    for (const [page, pieces] of [...again].sort((x, y) => x[0] - y[0])) {
      if (was.pages.has(page)) continue;
      const seen = new Set<number>();
      for (const [a, len, off, u] of pieces) {
        for (let i = 0; i < len; i++) {
          if (seen.has(a + i)) continue;
          seen.add(a + i);
          if (u.buf[off + i] !== mem[a + i] && counted(a + i)) differs(a + i);
        }
      }
    }
    runs.sort((x, y) => x[0] - y[0]);
    return runs;
  }

  // ---- a spectator's snapshot (web/online spectate-snapshot.ts): the state after a kept tick, as what differs from the start
  //
  // Every peer's start (tick -1) is the same state, less what the hash leaves out, since every peer begins the same match the same way. A
  // spectator begins it too, so the host sends only the pieces of the state after a kept tick that differ from its start: a race's first
  // seconds change a few MB of the ~35 MB, not all of it.

  /**
   * The state after kept tick `tick` (the anchor's bytes, with the undo of every newer kept tick applied to copies of their pages: the
   * anchor and the ring stay as they are), as the pieces of its ranges that differ from the start, in address order, and the top of its
   * ranges (the sim zone's top then). Null when the tick is not kept (or no start).
   */
  imageSinceStart(tick: number): { top: number; pieces: PieceList } | null {
    const i = this.kept.findIndex((k) => k.tick === tick);
    const start = this.start, anchor = this.anchor;
    if (i < 0 || !start || !anchor) return null;
    // the pages the kept ticks after `tick` changed: the anchor's page undone, newest first, back to `tick`
    const older = new Map<number, Uint8Array>();
    for (let k = this.kept.length - 2; k >= i; k--) {
      const u = this.kept[k].undo;
      for (let q = 0; q < u.count; q++) {
        const a = u.pieces[3 * q], len = u.pieces[3 * q + 1], off = u.pieces[3 * q + 2];
        const page = Math.floor(a / SNAPSHOT_PAGE);
        let copy = older.get(page);
        if (!copy) {
          copy = new Uint8Array(SNAPSHOT_PAGE);
          copy.set(anchor.bytes.subarray(page * SNAPSHOT_PAGE, Math.min(anchor.bytes.length, (page + 1) * SNAPSHOT_PAGE)));
          older.set(page, copy);
        }
        copy.set(u.buf.subarray(off, off + len), a - page * SNAPSHOT_PAGE);
      }
    }
    const ranges = this.kept[i].ranges;
    const end = top(ranges);
    start.image.reach(end);   // past the start's top its image reads zero, as a fresh memory does
    anchor.reach(end);
    const differs = pageDiffFor(anchor.memory, start.image.memory);
    const startBytes = start.image.bytes, anchorBytes = anchor.bytes;
    const pieces = new PieceList();
    forEachPiece(ranges, (a, len) => {
      const page = Math.floor(a / SNAPSHOT_PAGE);
      const copy = older.get(page);
      if (copy) {
        const off = a - page * SNAPSHOT_PAGE;
        for (let k = 0; k < len; k++)
          if (copy[off + k] !== startBytes[a + k]) {
            pieces.addFrom(copy, off, a, len);
            return;
          }
        return;
      }
      if (differs ? differs(a, a, len) !== 0 : !sameBytes(anchorBytes, startBytes, a, len)) pieces.add(anchorBytes, a, len);
    });
    return { top: end, pieces };
  }

  /**
   * A spectator: the state of another machine's kept tick (imageSinceStart's pieces and top) written over this machine's start, which is
   * the live state (just begun). The memory grows to the top first (`reserve`); what lay past the top is zeroed. The ring keeps nothing
   * of it (a spectator never rolls back).
   */
  writeImage(top: number, pieces: { address: number; bytes: Uint8Array }[], reserve: (end: number) => boolean): void {
    const liveTop = this.ranges().reduce((a, [, e]) => Math.max(a, e), 0);
    if (!reserve(Math.max(top, liveTop))) throw new Error(`the memory cannot grow to ${top} bytes for the snapshot`);
    const mem = new Uint8Array(this.exports.memory.buffer);
    for (const p of pieces) mem.set(p.bytes, p.address);
    if (liveTop > top) mem.fill(0, top, liveTop);
    for (const k of this.kept) this.recycle(k.undo);
    this.kept = [];
    this.anchor = undefined;
  }

  /** The bytes the snapshots hold: the start's and the anchor's resident pages (written ones), and the undo buffers. */
  get keptBytes(): number {
    return this.imageBytes + this.kept.reduce((a, k) => a + k.undo.allocated, 0) + this.spare.reduce((a, u) => a + u.allocated, 0);
  }

  /** Bytes of state the start and the anchor hold (what their ranges cover; untouched pages of their memories are not resident). */
  get imageBytes(): number {
    const covered = (r: [number, number][] | undefined) => (r ? r.reduce((a, [s, e]) => a + e - s, 0) : 0);
    return covered(this.start?.ranges) + (this.anchor ? covered(this.kept[this.kept.length - 1]?.ranges ?? this.start?.ranges) : 0);
  }

  /** The bytes of the undo log (the pages the kept ticks hold). */
  get deltaBytes(): number {
    return this.kept.reduce((a, k) => a + k.undo.bytes, 0);
  }

  /** Whether the page compare runs in Wasm (SIMD over two memories) rather than in JS. */
  get wasmCompare(): boolean {
    return !!(this.anchor ?? this.start?.image)?.differs;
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

function sameBytes(a: Uint8Array, b: Uint8Array, at: number, len: number): boolean {
  for (let i = at, e = at + len; i < e; i++) if (a[i] !== b[i]) return false;
  return true;
}

function top(ranges: [number, number][]): number {
  return ranges.length ? ranges[ranges.length - 1][1] : 0;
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

  /** Every peer's hash after `tick` agreed: the state there is the one a desync re-sync goes back to. */
  hashAgreed(tick: number): void {
    this.snapshots?.hashAgreed(tick);
  }

  /**
   * A desync found at hash tick `desyncTick`: back to the state after the newest tick every peer agreed on (the state after it is
   * restored, simulatedTick becomes that tick), and its tick; null when no hash tick was agreed yet (the caller goes back to the start).
   * The ticks after it run again with the view off (the C side re-simulates every tick up to the highest one simulated so).
   */
  rewindToAgreed(desyncTick: number): number | null {
    const snaps = this.snapshots;
    const agreed = snaps?.agreedTick ?? null;
    if (!snaps || agreed === null || agreed < 0 || agreed >= this.simulatedTick + 1) return null;
    snaps.markSuspect(desyncTick);
    const rc = this.exports._gcb_match_rollback_to(agreed + 1);
    if (rc !== 0) throw new Error(`gcb_match_rollback_to(${agreed + 1}): the agreed state was not restored`);
    return agreed;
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
