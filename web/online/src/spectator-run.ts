/**
 * SpectatorRun: a spectator's race on the game module (web/online spectator; online/lib/protocol/spectate.ts). The machine begins the match
 * as every peer does (the canonical start from the OnlineMatch of the room's running match), takes the timeline host's snapshot of the
 * state after a canonical tick (spectate-snapshot.ts: written over its start), and from there simulates the canonical ticks only: no
 * prediction, no rollback, no input, no hash vote. Its hashes are kept for comparison (the end-to-end test: they must be every racer's), and
 * the race's end and results are found as a racer finds them (OnlineMatchRun), from the same state at the same tick.
 *
 * The view watches any car of the race (gcb_set_view_car: game/race/race_spectate.h), switched by the page's left / right.
 */
import type { TickInputs } from '../../../online/lib/protocol/timeline.js';
import { DEFAULT_CONFIG } from '../../../online/lib/protocol/types.js';
import type { OnlineMatchModule } from './online-match-run.js';
import type { OnlineResults } from './online-types.js';
import type { SnapshotPieces } from './spectate-snapshot.js';
import { MATCH_SIZE, RESULTS_SIZE, decodeResults } from './state-layout.js';
import { LinearMemorySnapshots, WasmGameTimeline } from './wasm-game-timeline.js';

/** The module's spectator exports (web/src/web_match.c "a spectator", match_exports.js). */
export interface SpectatorModule extends OnlineMatchModule {
  _gcb_web_match_reserve(end: number): number;
  _gcb_web_match_state_adopted(): number;
  _gcb_web_set_view_car(car: number): number;
  _gcb_web_view_car_step(direction: number): number;
  _gcb_web_spectate_info(outPtr: number): void;
}

/** The watched car (web_spectate_info). */
export interface WatchedCar {
  car: number;
  cars: number;
  place: number;
  lap: number;
  laps: number;
  /** The car's player (its seat's racer), -1: a drone's car. */
  player: number;
  name: string;
}

export interface SpectatorRunOptions {
  module: SpectatorModule;
  /** The OnlineMatch record (MATCH_SIZE bytes) of the room's running match (this machine has no seat in it). */
  onlineMatch: Uint8Array;
  resources?: string;
  hashInterval?: number;
}

const SPECTATE_INFO_WORDS = 6;
const NAME_BYTES = 16;

export class SpectatorRun {
  readonly snapshots: LinearMemorySnapshots;
  readonly timeline: WasmGameTimeline;
  /** The hash after every hash tick simulated (hex). */
  readonly hashes = new Map<number, string>();
  /** The canonical tick the state came from (the snapshot's), -1 before. */
  startTick = -1;
  overTick: number | null = null;
  results: OnlineResults | null = null;
  ticksSimulated = 0;
  readonly hashInterval: number;
  private readonly m: SpectatorModule;
  private readonly matchPtr: number;
  private readonly resultsPtr: number;
  /** The watched car's buffer, made after the start (web_malloc: the view's memory) */
  private infoPtr = 0;
  private readonly resources: string;
  private recording = true;

  /**
   * What is made here before the start is what a racer's OnlineMatchRun makes, in its order: the machine's memory then lies as a racer's
   * does, and so does what the game's start leaves of it in its state (a few of the game's records keep addresses of the view's memory,
   * the sound side's buffers: equal on every racer, since every racer's instance made the same allocations before them).
   */
  constructor(opts: SpectatorRunOptions) {
    this.m = opts.module;
    if (opts.onlineMatch.length !== MATCH_SIZE) throw new Error(`an OnlineMatch is ${MATCH_SIZE} bytes, not ${opts.onlineMatch.length}`);
    this.resources = opts.resources ?? '/res';
    this.hashInterval = opts.hashInterval ?? DEFAULT_CONFIG.hashInterval;
    // the start is the one state kept (the spectator's snapshot is written over it); nothing after it: a spectator never rolls back
    this.snapshots = new LinearMemorySnapshots(this.m, 1);
    this.snapshots.keepTick = () => false;
    this.m.rushSnapshotImports = this.snapshots.imports();
    this.timeline = new WasmGameTimeline(this.m, () => 0);
    this.timeline.snapshots = this.snapshots;
    this.matchPtr = this.m._malloc(MATCH_SIZE);
    this.resultsPtr = this.m._malloc(RESULTS_SIZE);
    new Uint8Array(this.m.memory.buffer).set(opts.onlineMatch, this.matchPtr);
  }

  /** The canonical start (gcb_match_begin from the OnlineMatch): the machine waits before tick 0, as every peer's did. */
  begin(): void {
    const bytes = new TextEncoder().encode(this.resources);
    const res = this.m._malloc(bytes.length + 1);
    const mem = new Uint8Array(this.m.memory.buffer);
    mem.set(bytes, res);
    mem[res + bytes.length] = 0;
    try {
      const rc = this.m._gcb_web_match_begin_online(res, this.matchPtr);
      if (rc === -2) throw new Error('the canonical start cannot build this match (mode or human count)');
      if (rc !== 0) throw new Error(`gcb_match_begin failed (${rc})`);
    } finally {
      this.m._free(res);
    }
  }

  /**
   * The renderer's warm-up as every racer's instance ran it (OnlineMatchRun.warmUpView): the race's first ticks on neutral pads with the
   * view on, then back to the start. Besides the frames (the drawing instance meets the start's textures), it leaves this machine's view zone
   * as a racer's: what the views load there in a race's first ticks, which the state the host sends may point at.
   */
  warmUp(seatCount: number, draw: () => void, frames: () => number, maxTicks: number, deadlineMs: number): number {
    let ticks = 0, seen = frames();
    while (ticks < maxTicks && Date.now() < deadlineMs) {
      this.timeline.advance({ tick: ticks, inputs: new Array<number>(seatCount).fill(0), events: [], canonical: false });
      ticks++;
      const now = frames();
      if (now !== seen) {
        seen = now;
        draw();
      }
    }
    this.timeline.resetToStart();
    this.m._gcb_match_forget_shown?.();
    return ticks;
  }

  /** The timeline host's state after canonical tick state.tick, written over the start; the machine is then at that tick. */
  adopt(state: SnapshotPieces): void {
    if (this.timeline.simulatedTick !== -1) throw new Error('a spectator adopts a snapshot over its start only');
    this.snapshots.writeImage(state.top, state.pieces, (end) => this.m._gcb_web_match_reserve(end) !== 0);
    if (this.m._gcb_web_match_state_adopted() !== 0) throw new Error('gcb_match_state_adopted: no match');
    const at = this.timeline.simulatedTick;
    if (at !== state.tick) throw new Error(`the snapshot of tick ${state.tick} left the game at tick ${at}`);
    this.startTick = state.tick;
    this.adoptedHash = this.liveHash();
  }

  /** The sim hash of the state right after the snapshot was written (the racers' hash at its tick, when the snapshot is right). */
  adoptedHash: string | null = null;

  private liveHash(): string | null {
    const live = this.m._gcb_web_live_hash;
    if (!live) return null;
    const p = this.m._malloc(8);
    live(p);
    const h = new DataView(this.m.memory.buffer).getBigUint64(p, true);
    this.m._free(p);
    return h.toString(16).padStart(16, '0');
  }

  /** One canonical tick; `record`: it may be shown (the frame it builds is recorded; the ticks of a catch-up before the last two are not). */
  advance(inputs: TickInputs, record: boolean): void {
    if (record !== this.recording) {
      this.m._gcb_web_frame_recording(record ? 1 : 0);
      this.recording = record;
    }
    this.timeline.advance(inputs);
    this.ticksSimulated++;
    const t = inputs.tick;
    if (t % this.hashInterval === 0 && this.timeline.hasStateHash(t))
      this.hashes.set(t, this.timeline.stateHash(t).toString(16).padStart(16, '0'));
    if (this.overTick === null && this.m._gcb_match_over() !== 0) {
      this.overTick = t;
      this.m._gcb_web_match_results(this.matchPtr, this.resultsPtr);
      this.results = decodeResults(new Uint8Array(this.m.memory.buffer).slice(this.resultsPtr, this.resultsPtr + RESULTS_SIZE));
    }
  }

  get simulatedTick(): number {
    return this.timeline.simulatedTick;
  }

  /** Watch car slot `car` (the view's camera moves to it); returns the car watched. */
  watch(car: number): number {
    return this.m._gcb_web_set_view_car(car);
  }

  /** Watch the next car of the race in `direction` (+1 / -1); returns the car watched. */
  stepCar(direction: number): number {
    return this.m._gcb_web_view_car_step(direction < 0 ? -1 : 1);
  }

  /** The watched car now. */
  watched(): WatchedCar {
    if (!this.infoPtr) this.infoPtr = this.m._malloc(4 * SPECTATE_INFO_WORDS + NAME_BYTES);
    this.m._gcb_web_spectate_info(this.infoPtr);
    const v = new Int32Array(this.m.memory.buffer, this.infoPtr, SPECTATE_INFO_WORDS);
    const nameBytes = new Uint8Array(this.m.memory.buffer, this.infoPtr + 4 * SPECTATE_INFO_WORDS, NAME_BYTES);
    const end = nameBytes.indexOf(0);
    const name = new TextDecoder().decode(nameBytes.slice(0, end < 0 ? NAME_BYTES : end));
    return { car: v[0], cars: v[1], place: v[2], lap: v[3], laps: v[4], player: v[5], name };
  }

  dispose(): void {
    this.timeline.dispose();
    this.m._free(this.matchPtr);
    this.m._free(this.resultsPtr);
    if (this.infoPtr) this.m._free(this.infoPtr);
  }
}
