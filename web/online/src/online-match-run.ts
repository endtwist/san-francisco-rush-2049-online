/**
 * OnlineMatchRun: one peer's online match on the game module, from the ONLINE screens' match request to the
 * race's results. It holds the NetMatch (protocol session + the module's timeline) and watches the timeline:
 *
 *   - every rollback (the tick it went back to, its depth) and every state hash the peer reported, for the logs
 *     and the end-to-end test's desync check;
 *   - the end of the race: the first tick after which gcb_match_over holds. The results are taken from the state
 *     of that tick (gcb_match_results), and they count once that tick is canonical (the protocol's log has every
 *     input up to it), so every peer reports the same tick and the same results. A rollback to or before that tick
 *     voids both, and the re-simulation finds the end again.
 *
 * The game side is the module's exports (MatchModuleExports, plus the web glue's begin from an OnlineMatch and its
 * results: web/src/web_match.c, web/src/match_exports.js).
 */
import type { TickInputs } from '../../../online/lib/protocol/timeline.js';
import { DEFAULT_CONFIG, type PackedInput, type ProtocolConfig } from '../../../online/lib/protocol/types.js';
import type { MatchRequest } from './lobby-client.js';
import { NetMatch, type DatagramSender, type GameTimeline, type StepResult } from './net-match.js';
import type { OnlineResults } from './online-types.js';
import { MATCH_SIZE, RESULTS_SIZE, decodeResults } from './state-layout.js';
import {
  LinearMemorySnapshots,
  WasmGameTimeline,
  type MatchModuleExports,
  type SnapshotImports,
} from './wasm-game-timeline.js';

/** The game module's online-match exports beyond MatchModuleExports (32-bit values only). */
export interface OnlineMatchModule extends MatchModuleExports {
  /** gcb_match_config_from_online + gcb_match_begin; 0: at tick -1, -2: a match the canonical start cannot build. */
  _gcb_web_match_begin_online(resourcesPtr: number, onlineMatchPtr: number): number;
  /** gcb_match_results into the OnlineResults at outPtr; the number of places. */
  _gcb_web_match_results(onlineMatchPtr: number, outPtr: number): number;
  /** 0: the next ticks record no frame for the renderer (gcb_set_frame_recording). */
  _gcb_web_frame_recording(on: number): void;
  /** The drone pilot's stick X for the local player's car on controller `port`. */
  _gcb_web_autopilot_stick(port: number): number;
  /** Where the snapshot ops' imports are looked up (web/src/match_library.js). */
  rushSnapshotImports?: SnapshotImports;
}

export interface RollbackRecord {
  /** The tick the game went back to (the state after tick - 1 was restored). */
  to: number;
  /** Ticks thrown away and simulated again. */
  depth: number;
}

export interface OnlineMatchRunOptions {
  module: OnlineMatchModule;
  request: MatchRequest;
  /** The OnlineMatch record (MATCH_SIZE bytes) of the screens' countdown end. */
  onlineMatch: Uint8Array;
  seat: number;
  transport: DatagramSender;
  /** This machine's clock minus the lobby server's (LobbyScreensHost.localMinusServerMs). */
  serverOffsetMs: number;
  /** The local pad (keyboard / gamepad, or a test driver), packed. */
  localPad: (run: OnlineMatchRun) => PackedInput;
  resources?: string;
  config?: Partial<ProtocolConfig>;
  /** At most this many ticks per host frame (NetMatch maxTicksPerStep). */
  maxTicksPerStep?: number;
  /** Keep the state of every Nth tick (LinearMemorySnapshots saveEvery; default 5; the ring: LinearMemorySnapshots.ringFor). */
  snapshotEvery?: number;
}

/** The module's timeline, watched. */
class WatchedTimeline implements GameTimeline {
  constructor(
    private readonly inner: WasmGameTimeline,
    private readonly run: OnlineMatchRun,
  ) {}
  readLocalPad(): PackedInput {
    return this.inner.readLocalPad();
  }
  get simulatedTick(): number {
    return this.inner.simulatedTick;
  }
  advance(inputs: TickInputs): void {
    if (inputs.tick <= this.run.debugTick) this.run.debugInputs[inputs.tick] = JSON.stringify(inputs);
    this.run.recordFramesFor(inputs.tick);
    this.inner.advance(inputs);
    this.run.afterTick(inputs.tick);
  }
  rollbackTo(tick: number): void {
    this.run.beforeRollback(tick, this.inner.simulatedTick);
    this.inner.rollbackTo(tick);
    // snapshots of every Nth tick: the game may be back further than tick - 1; the ticks between are canonical
    // (a rollback is to the first tick whose canonical inputs differ from the prediction), so they run again here
    while (this.inner.simulatedTick < tick - 1) this.advance(this.run.canonicalInputs(this.inner.simulatedTick + 1));
  }
  hasStateHash(tick: number): boolean {
    return this.inner.hasStateHash(tick);
  }
  stateHash(tick: number): bigint {
    const h = this.inner.stateHash(tick);
    this.run.hashes.set(tick, h.toString(16).padStart(16, '0'));
    return h;
  }
  resetToStart(): void {
    this.run.beforeRollback(0, this.inner.simulatedTick);
    this.inner.resetToStart();
  }
}

export class OnlineMatchRun {
  /** The protocol session: made by startSession, once the machine is at its start (begin blocks the page for seconds). */
  private netMatch: NetMatch | null = null;
  readonly snapshots: LinearMemorySnapshots;
  readonly timeline: WasmGameTimeline;
  /** The hash this peer reported per tick (hex). */
  readonly hashes = new Map<number, string>();
  readonly rollbacks: RollbackRecord[] = [];
  /** The first tick after which every human seat's car has finished, or null. */
  overTick: number | null = null;
  /** The results at overTick. */
  results: OnlineResults | null = null;
  ticksSimulated = 0;
  /** This seat's controller port: the human seats take the ports in seat order (gcb_match_config_from_online). */
  readonly localPort: number;
  private readonly m: OnlineMatchModule;
  private readonly matchPtr: number;
  private readonly resultsPtr: number;
  private readonly resources: string;

  constructor(private readonly opts: OnlineMatchRunOptions) {
    this.m = opts.module;
    if (opts.onlineMatch.length !== MATCH_SIZE) throw new Error(`an OnlineMatch is ${MATCH_SIZE} bytes, not ${opts.onlineMatch.length}`);
    this.resources = opts.resources ?? '/res';
    this.localPort = opts.request.seats
      .filter((s) => s.kind === 'human' || s.kind === 'parked')
      .map((s) => s.seat)
      .sort((a, b) => a - b)
      .indexOf(opts.seat);
    const every = opts.snapshotEvery ?? 5;
    const window = opts.config?.rollbackWindow ?? DEFAULT_CONFIG.rollbackWindow;
    this.snapshots = new LinearMemorySnapshots(this.m, LinearMemorySnapshots.ringFor(window, every), every);
    this.m.rushSnapshotImports = this.snapshots.imports();
    this.timeline = new WasmGameTimeline(this.m, () => opts.localPad(this));
    this.timeline.snapshots = this.snapshots;
    this.matchPtr = this.m._malloc(MATCH_SIZE);
    this.resultsPtr = this.m._malloc(RESULTS_SIZE);
    new Uint8Array(this.m.memory.buffer).set(opts.onlineMatch, this.matchPtr);
  }

  get net(): NetMatch {
    if (!this.netMatch) throw new Error('the match session has not started');
    return this.netMatch;
  }

  /**
   * The protocol session, from now: after begin (which holds the page for seconds, long enough for the other peers
   * to take this one for gone) and once the links are up. Its clock is the lobby's startAt, so a late start catches up.
   */
  startSession(now: number): void {
    this.netMatch = new NetMatch({
      request: this.opts.request,
      seat: this.opts.seat,
      game: new WatchedTimeline(this.timeline, this),
      transport: this.opts.transport,
      now,
      serverOffsetMs: this.opts.serverOffsetMs,
      config: this.opts.config,
      maxTicksPerStep: this.opts.maxTicksPerStep,
    });
  }

  /** The canonical start (gcb_match_begin from the OnlineMatch): the machine waits before tick 0. */
  begin(): void {
    const bytes = new TextEncoder().encode(this.resources);
    const res = this.m._malloc(bytes.length + 1);
    const mem = new Uint8Array(this.m.memory.buffer);
    mem.set(bytes, res);
    mem[res + bytes.length] = 0;
    try {
      const rc = this.m._gcb_web_match_begin_online(res, this.matchPtr);
      if (rc === -2) throw new Error('the canonical start cannot build this match yet (mode or human count)');
      if (rc !== 0) throw new Error(`gcb_match_begin failed (${rc})`);
      if (this.debugTick >= 0) {
        this.debugStartBlocks = this.digestBlocks();
        this.debugTickDigests[-1] = this.debugStartBlocks.reduce((h, r) => r.digests.reduce((a, d) => Math.imul(a ^ d, 16777619), h), 0x811c9dc5) >>> 0;
      }
    } finally {
      this.m._free(res);
    }
  }

  /** A datagram from `seat` (dropped before the session starts: the protocol sends again). */
  receive(seat: number, bytes: Uint8Array, now: number): void {
    this.netMatch?.receive(seat, bytes, now);
  }

  /**
   * One host frame. Only the last two ticks it simulates record a frame for the renderer (one of them starts the game's
   * next frame; the game draws every other field): the frames of the ticks before them would never be shown.
   */
  step(now: number): StepResult {
    this.stepNow = now;
    this.showFrom = null;   // known at the step's first tick: after the session took the datagrams that arrived
    try {
      return this.net.step(now);
    } finally {
      this.m._gcb_web_frame_recording(1);
      this.recording = true;
    }
  }

  private stepNow = 0;
  private showFrom: number | null = null;
  private recording = true;
  /** @internal WatchedTimeline: frames recorded only for the ticks that may be shown (the last two of the step's target) */
  recordFramesFor(tick: number): void {
    if (this.showFrom === null) {
      const s = this.net.session;
      const cap = this.timeline.simulatedTick + (this.opts.maxTicksPerStep ?? Infinity);
      this.showFrom = Math.min(s.currentTick(this.stepNow), s.log.last + s.cfg.rollbackWindow, cap) - 1;
    }
    const on = tick >= this.showFrom;
    if (on !== this.recording) {
      this.m._gcb_web_frame_recording(on ? 1 : 0);
      this.recording = on;
    }
  }

  /** The race is over at a canonical tick: its results are final. */
  get finished(): boolean {
    return this.overTick !== null && !!this.netMatch && this.netMatch.session.log.last >= this.overTick;
  }

  /** The drone pilot's stick for this seat's car (a test driver). */
  autopilotStick(): number {
    return this.localPort >= 0 ? this.m._gcb_web_autopilot_stick(this.localPort) : 0;
  }

  /** @internal WatchedTimeline: the inputs of a canonical tick (its record in the protocol's log). */
  canonicalInputs(tick: number): TickInputs {
    const rec = this.net.session.log.get(tick);
    if (!rec) throw new Error(`tick ${tick} is not canonical yet`);
    return { tick, inputs: rec.inputs, events: rec.events, canonical: true } as TickInputs;
  }

  /** Digests of the snapshot ranges in 4 KB blocks after the hash ticks up to `debugTick`: where two peers differ. */
  debugTick = -1;
  debugBlocks: { start: number; digests: number[] }[] | null = null;
  /** The digest of the whole state after every tick up to debugTick (its last simulation), and at the start (-1). */
  readonly debugTickDigests: Record<number, number> = {};
  /** The block digests of the state after each hash tick up to debugTick (the last simulation of it). */
  readonly debugBlocksByTick: Record<number, { start: number; digests: number[] }[]> = {};
  debugStartBlocks: { start: number; digests: number[] }[] | null = null;
  private debugFirst: number | null = null;
  /** The inputs of the last simulation of every tick up to debugTick. */
  readonly debugInputs: Record<number, string> = {};
  private digestBlocks(): { start: number; digests: number[] }[] {
    const mem = new Uint8Array(this.m.memory.buffer);
    const words = new Int32Array(this.m.memory.buffer);
    return this.snapshots.ranges().map(([lo, hi]) => {
      const digests: number[] = [];
      for (let b = lo; b < hi; b += 4096) {
        const end = Math.min(hi, b + 4096);
        let h = 0x811c9dc5;
        let i = b;
        for (; i < end && i & 3; i++) h = Math.imul(h ^ mem[i], 16777619);
        for (; i + 4 <= end; i += 4) h = Math.imul(h ^ words[i >> 2], 16777619);
        for (; i < end; i++) h = Math.imul(h ^ mem[i], 16777619);
        digests.push(h >>> 0);
      }
      return { start: lo, digests };
    });
  }

  /** @internal WatchedTimeline */
  afterTick(tick: number): void {
    this.ticksSimulated++;
    if (tick <= this.debugTick && tick % 30 === 0) {
      const blocks = this.digestBlocks();
      this.debugTickDigests[tick] = blocks.reduce((h, r) => r.digests.reduce((a, d) => Math.imul(a ^ d, 16777619), h), 0x811c9dc5) >>> 0;
      this.debugBlocksByTick[tick] = blocks;
    }
    if (this.overTick !== null || this.m._gcb_match_over() === 0) return;
    this.overTick = tick;
    this.m._gcb_web_match_results(this.matchPtr, this.resultsPtr);
    this.results = decodeResults(new Uint8Array(this.m.memory.buffer).slice(this.resultsPtr, this.resultsPtr + RESULTS_SIZE));
  }

  /** @internal WatchedTimeline */
  beforeRollback(tick: number, simulated: number): void {
    this.rollbacks.push({ to: tick, depth: simulated - tick + 1 });
    for (const t of [...this.hashes.keys()]) if (t >= tick) this.hashes.delete(t);
    if (this.overTick !== null && this.overTick >= tick) {
      this.overTick = null;
      this.results = null;
    }
  }

  dispose(): void {
    this.timeline.dispose();
    this.m._free(this.matchPtr);
    this.m._free(this.resultsPtr);
  }
}
