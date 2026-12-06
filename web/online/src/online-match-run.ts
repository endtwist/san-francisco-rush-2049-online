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
  SNAPSHOT_PAGE,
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
  /** After the warm-up's reset to the start: the race's ticks are drawn from tick 0 on (gcb_match_forget_shown; absent in an older module). */
  _gcb_match_forget_shown?(): void;
  /** 0: the next ticks record no frame for the renderer (gcb_set_frame_recording). */
  _gcb_web_frame_recording(on: number): void;
  /** The drone pilot's stick X for the local player's car on controller `port`. */
  _gcb_web_autopilot_stick(port: number): number;
  /** Where the snapshot ops' imports are looked up (web/src/match_library.js). */
  rushSnapshotImports?: SnapshotImports;
  /** Desync diagnosis (web_match.c): the live sim hash (u64 at outPtr), what the hash leaves out (the view state and the fiber
   *  stacks: [start, end) u32 pairs; the count), what the byte at an address is (text at outPtr, its length). Absent in an older
   *  module: the records name addresses only. */
  _gcb_web_live_hash?(outPtr: number): void;
  _gcb_web_hash_holes?(outPtr: number, max: number, stacks: number): number;
  _gcb_web_describe_address?(address: number, outPtr: number, max: number): number;
}

export interface RollbackRecord {
  /** The tick the game went back to (the state after tick - 1 was restored). */
  to: number;
  /** Ticks thrown away and simulated again. */
  depth: number;
}

/** Where one step's time went (ms), and the ticks it simulated by kind (OnlineMatchRun.stepCost, reset at every step). */
export interface StepCost {
  /** Ticks simulated: all, the hash ticks among them (the C side hashes the whole state after each), the ones recording a frame. */
  ticks: number;
  hashTicks: number;
  recordedTicks: number;
  /** Time in gcb_match_advance: all ticks, the hash ticks, the recording ticks (their frame is built there), less the saves. */
  tickMs: number;
  hashTickMs: number;
  recordedTickMs: number;
  saves: number;
  saveMs: number;
  restoreMs: number;
  /** The ticks simulated again (at or below the highest tick simulated before: a rollback's re-simulation) and their time. */
  resimTicks: number;
  resimMs: number;
}

export function emptyStepCost(): StepCost {
  return { ticks: 0, hashTicks: 0, recordedTicks: 0, tickMs: 0, hashTickMs: 0, recordedTickMs: 0, saves: 0, saveMs: 0, restoreMs: 0, resimTicks: 0, resimMs: 0 };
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
  /** At most this many ticks per host frame (NetMatch maxTicksPerStep), and per host frame that shows a new frame (maxTicksWithFrame). */
  maxTicksPerStep?: number;
  maxTicksWithFrame?: number;
  /** NetMatch answerAtOnce: the host sends the canonical ticks as soon as an input arrives. */
  answerAtOnce?: boolean;
  /** NetMatch speculativeTicks: the newest frame built from a tick simulated past the target (0: none). */
  speculativeTicks?: number;
  /** NetMatch stepBudgetMs: the ticks a step may simulate, from their measured cost (absent: the tick counts alone). */
  stepBudgetMs?: number;
  /** NetMatch timeSync: a peer that cannot keep up runs a little behind the clock instead. */
  timeSync?: boolean;
  /**
   * Which ticks' states to keep for rollbacks. 'frontier' (default): the newest canonical tick a step simulates (a rollback is
   * always to a tick after the newest canonical one, so the state there is the one it needs), and one tick in every
   * rollbackWindow + 2 between those (a long run of right predictions, a catch-up); OnlineMatchRun.keepTick.
   * A number N: every Nth tick (LinearMemorySnapshots saveEvery, the ring: LinearMemorySnapshots.ringFor).
   */
  snapshotEvery?: number | 'frontier';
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
    const recorded = this.run.recordFramesFor(inputs.tick);
    const snaps = this.run.snapshots;
    const saveMs0 = snaps.saveMs, saves0 = snaps.saves;
    const t0 = performance.now();
    this.run.advancingCanonical = inputs.canonical;
    this.run.beforeTick(inputs.tick, inputs.canonical);
    this.inner.advance(inputs);
    const cost = this.run.stepCost;
    const saveMs = snaps.saveMs - saveMs0;
    const ms = performance.now() - t0 - saveMs;
    cost.ticks++;
    cost.tickMs += ms;
    if (inputs.tick <= this.run.highestTick) {
      cost.resimTicks++;
      cost.resimMs += ms;
    } else this.run.highestTick = inputs.tick;
    cost.saveMs += saveMs;
    cost.saves += snaps.saves - saves0;
    if (recorded) {
      cost.recordedTicks++;
      cost.recordedTickMs += ms;
    }
    if (inputs.tick % this.run.hashInterval === 0) {
      cost.hashTicks++;
      cost.hashTickMs += ms;
    }
    this.run.afterTick(inputs.tick);
    this.run.onTick?.(inputs.tick);
  }
  rollbackTo(tick: number, speculative = false): void {
    this.run.beforeRollback(tick, this.inner.simulatedTick, speculative);
    const restoreMs0 = this.run.snapshots.restoreMs;
    this.inner.rollbackTo(tick);
    this.run.stepCost.restoreMs += this.run.snapshots.restoreMs - restoreMs0;
    // the game is back at the newest kept tick before `tick`, which may be older than tick - 1: NetMatch simulates the ticks
    // between again (canonical ones: a rollback is to the first tick whose canonical inputs differ from the prediction), within
    // its ticks per step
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
  hashAgreed(tick: number): void {
    this.inner.hashAgreed(tick);
  }
  rewindToAgreed(desyncTick: number): number | null {
    const agreed = this.run.snapshots.agreedTick;
    if (agreed === null || agreed < 0) return null;
    this.run.beforeRollback(agreed + 1, this.inner.simulatedTick);
    const restoreMs0 = this.run.snapshots.restoreMs;
    const at = this.inner.rewindToAgreed(desyncTick);
    this.run.stepCost.restoreMs += this.run.snapshots.restoreMs - restoreMs0;
    return at;
  }
  describeDesync(desyncTick: number): string[] | null {
    return this.run.describeDesync(desyncTick);
  }
}

/**
 * Kept ticks of the 'frontier' snapshots (each holds only the pages that changed after it: a few hundred KB).
 * The speculative tick (NetMatch speculativeTicks) keeps the target's state every step, so the ring fills a tick a step: it holds the kept
 * ticks of the last ~2.5 s, longer than a hash verdict takes to come back at a 400 ms round trip (its hash tick must still be kept to become
 * the agreed tick) and deeper than the deepest rollback (maxRollbackWindow). At 24 kept ticks a 400 ms peer's verdicts found their ticks gone
 * (no agreed tick, so the ring stayed at 24), and a rollback deeper than the ring went back to the start (195 ticks re-simulated at tick
 * 212). The kept ticks hold only the pages that changed after them (~340 KB each: ~54 MB at most, within MAX_UNDO_BYTES_FROM_AGREED).
 */
const FRONTIER_RING = 160;
/** OnlineMatchRun.keepTick: the speculative tick's target is kept when the newest kept tick is this many ticks older or more. */
const SPECULATION_KEEP_GAP = 4;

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
  /** The highest tick simulated so far (a tick at or below it is simulated again). */
  highestTick = -1;
  /** Where the last step's time went. */
  stepCost: StepCost = emptyStepCost();
  /** The protocol's hash interval (the C side hashes the state after every tick that is a multiple of it). */
  readonly hashInterval: number;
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
    this.hashInterval = opts.config?.hashInterval ?? DEFAULT_CONFIG.hashInterval;
    const every = opts.snapshotEvery ?? 'frontier';
    const window = opts.config?.rollbackWindow ?? DEFAULT_CONFIG.rollbackWindow;
    this.keepSpacing = window + 2;
    if (every === 'frontier') {
      // frontier ticks come at every canonical batch (a few ticks apart), so the ring is longer than for every Nth tick: it
      // still reaches FRONTIER_RING_TICKS back for a rollback below the canonical tick (a host change)
      this.snapshots = new LinearMemorySnapshots(this.m, FRONTIER_RING);
      this.snapshots.keepTick = (tick) => this.keepTick(tick);
    } else {
      this.snapshots = new LinearMemorySnapshots(this.m, LinearMemorySnapshots.ringFor(window, every), every);
    }
    this.m.rushSnapshotImports = this.snapshots.imports();
    this.timeline = new WasmGameTimeline(this.m, () => opts.localPad(this));
    this.timeline.snapshots = this.snapshots;
    this.snapshots.hashInterval = this.hashInterval;
    this.matchPtr = this.m._malloc(MATCH_SIZE);
    this.resultsPtr = this.m._malloc(RESULTS_SIZE);
    new Uint8Array(this.m.memory.buffer).set(opts.onlineMatch, this.matchPtr);
  }

  /** Whether startSession has run. */
  get started(): boolean {
    return this.netMatch !== null;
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
    // a race with no other human (the AI fills every other seat): no input is ever waited for or predicted, so the pad needs no delay;
    // the request's delay (2 ticks) only made the player steer late
    const humans = this.opts.request.seats.filter((s) => s.kind === 'human' || s.kind === 'parked').length;
    const alone = humans <= 1 ? { inputDelay: 0, adaptiveInputDelay: false } : {};
    this.netMatch = new NetMatch({
      request: this.opts.request,
      seat: this.opts.seat,
      game: new WatchedTimeline(this.timeline, this),
      transport: this.opts.transport,
      now,
      serverOffsetMs: this.opts.serverOffsetMs,
      config: { ...this.opts.config, ...alone },
      maxTicksPerStep: this.opts.maxTicksPerStep,
      maxTicksWithFrame: this.opts.maxTicksWithFrame,
      answerAtOnce: this.opts.answerAtOnce,
      timeSync: this.opts.timeSync,
      speculativeTicks: this.opts.speculativeTicks,
      stepBudgetMs: this.opts.stepBudgetMs,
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

  /**
   * The view's warm-up, before the session starts: the race's first frames are built and drawn while the clock still waits for tick 0,
   * and the machine goes back to its start. The renderer then has the start's textures, the model trees, the track's paths and its
   * shaders before the race, instead of in its first frames (a host there once held its page for 684 ms in one frame, 1.3 s on a
   * loaded machine). The ticks run on neutral pads and each new frame is drawn, up to the first frame that loads textures (the
   * race's first fields fade in from black; `view`: the renderer's built frames and texture misses) or `maxTicks`;
   * gcb_match_reset_to_start then restores the start (the desync re-sync's own way back). The race's real ticks up to there run as re-simulations (no frame recorded: the
   * first fields show the warm-up's last frame). Returns the ticks run and the textures loaded.
   */
  warmUpView(draw: () => void, view: () => { frames: number; texMisses: number }, maxTicks = 12,
             until: { firstTextures: boolean; deadlineMs: number } = { firstTextures: true, deadlineMs: Infinity }): { ticks: number; textures: number } {
    const seats = this.opts.request.seatCount;
    const start = view();
    let ticks = 0,
      textures = 0,
      frames = start.frames;
    while (ticks < maxTicks && !(until.firstTextures && textures > 0) && Date.now() < until.deadlineMs) {
      this.timeline.advance({ tick: ticks, inputs: new Array<number>(seats).fill(0), events: [], canonical: false });
      ticks++;
      const now = view();
      if (now.frames !== frames) {
        frames = now.frames;
        draw();
        textures = view().texMisses - start.texMisses;
      }
    }
    this.timeline.resetToStart();
    this.m._gcb_match_forget_shown?.();   // the race's own first ticks are drawn and heard, not run again with the view off
    return { ticks, textures };
  }

  /** A datagram from `seat` (dropped before the session starts: the protocol sends again). */
  receive(seat: number, bytes: Uint8Array, now: number): void {
    this.netMatch?.receive(seat, bytes, now);
  }

  /** The protocol between frames (NetMatch.pump); nothing before the session starts. */
  pump(now: number): void {
    this.netMatch?.pump(now);
  }

  /**
   * One host frame. Only the last two ticks it simulates record a frame for the renderer (one of them starts the game's
   * next frame; the game draws every other field): the frames of the ticks before them would never be shown.
   */
  step(now: number): StepResult {
    this.showFrom = null;   // known at the step's first tick: after the session took the datagrams that arrived
    this.stepCost = emptyStepCost();
    try {
      return this.net.step(now);
    } finally {
      this.m._gcb_web_frame_recording(1);
      this.recording = true;
    }
  }

  private showFrom: number | null = null;
  private recording = true;
  /** @internal The tick of the frame on screen: the last tick of the newest step that recorded one. */
  shownTick = -1;
  /**
   * @internal WatchedTimeline: frames recorded only for the ticks that may be shown: the last two of the step's end. A step that
   * stops short of the session's target (a rollback or a catch-up spread over several frames, NetMatch maxTicksPerStep and
   * maxTicksWithFrame) records none, so the frame on screen stays and the frame's build falls in the step that reaches the
   * target; except in a long catch-up, where the screen is a whole step or more behind the step's end and moves on with it.
   */
  recordFramesFor(tick: number): boolean {
    if (this.showFrom === null) {
      const end = this.net.stepEnd;
      const show = end >= this.shownTick && (this.net.stepReachesTarget || end - this.shownTick >= this.net.stepTicksAllowed);
      this.showFrom = show ? end - 1 : Infinity;
      if (show) this.shownTick = end;
    }
    const on = tick >= this.showFrom;
    if (on !== this.recording) {
      this.m._gcb_web_frame_recording(on ? 1 : 0);
      this.recording = on;
    }
    return on;
  }

  /** @internal WatchedTimeline: whether the tick being simulated is canonical (for keepTick, which the save calls in it). */
  advancingCanonical = false;
  /** 'frontier' snapshots: keep at least one tick in this many. */
  private readonly keepSpacing: number;

  /**
   * 'frontier' snapshots: whether to keep the state after `tick`, which the game has just simulated. A rollback is to the first
   * tick whose canonical inputs differ from what was simulated, always after the newest canonical tick at the time; so the
   * state after the newest canonical tick serves every rollback until the next canonical tick arrives, and the predicted ticks
   * after it are never needed (their states are what a rollback throws away). Between those, one tick in keepSpacing is kept,
   * so a rollback never simulates more than keepSpacing ticks again before its own tick (a long run of right predictions, a
   * catch-up that stops short of the newest canonical tick).
   */
  keepTick(tick: number): boolean {
    const newest = this.snapshots.newestKept;
    // the next step goes back here from the speculative tick, unless a kept tick at most SPECULATION_KEEP_GAP - 1 ticks older is there to
    // go back to (a restore and those few ticks simulated again cost less than a save every step, and the ring fills a quarter as fast)
    if (this.netMatch && this.netMatch.keepForSpeculation === tick && (newest === null || tick - newest >= SPECULATION_KEEP_GAP)) return true;
    if (newest === null || tick - newest >= this.keepSpacing) return true;
    if (this.corrupted && this.corrupted.tick === tick) return true; // the forced desync's tick: no rollback goes back past it
    // a hash tick on canonical inputs: its state is final, and once its verdict is unanimous a desync re-syncs from it (a hash tick
    // simulated only on predictions that held is not kept: the agreed tick then moves on at the next one)
    if (tick % this.hashInterval === 0 && this.advancingCanonical) return true;
    return this.advancingCanonical && !!this.netMatch && tick >= this.netMatch.session.log.last;
  }

  /** The race is over at a canonical tick: its results are final. */
  get finished(): boolean {
    return this.overTick !== null && !!this.netMatch && this.netMatch.session.log.last >= this.overTick;
  }

  /** The drone pilot's stick for this seat's car (a test driver). */
  autopilotStick(): number {
    return this.localPort >= 0 ? this.m._gcb_web_autopilot_stick(this.localPort) : 0;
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
  /** Debugging: the digests and the image keep the fiber stacks' live frames (the hash leaves the stacks out). */
  debugStacks = false;
  /** The hashed bytes of the state after debugTick (its last simulation): the snapshot's bytes with the hash's holes zeroed. */
  debugImage: { lo: number; bytes: Uint8Array } | null = null;

  /** What the sim hash leaves out now ([start, end), web_hash_holes: the view state's regions and the fiber stacks). */
  hashHoles(stacks = true): [number, number][] {
    const holes: [number, number][] = [];
    if (!this.m._gcb_web_hash_holes) return holes;
    const withStacks = stacks ? 1 : 0;
    let n = this.m._gcb_web_hash_holes(0, 0, withStacks);
    const p = this.m._malloc(Math.max(n, 1) * 8);
    n = Math.min(n, this.m._gcb_web_hash_holes(p, n, withStacks));
    const words = new Uint32Array(this.m.memory.buffer, p, n * 2);
    for (let i = 0; i < n; i++) holes.push([words[2 * i], words[2 * i + 1]]);
    this.m._free(p);
    return holes;
  }

  /** The snapshot's ranges' bytes with the hash's holes zeroed (what the sim hash covers), as a copy from the first range on. */
  private hashedImage(): { lo: number; bytes: Uint8Array } {
    const ranges = this.snapshots.ranges();
    const lo = ranges[0][0], hi = ranges[ranges.length - 1][1];
    const mem = new Uint8Array(this.m.memory.buffer);
    const bytes = new Uint8Array(hi - lo);
    for (const [s, e] of ranges) bytes.set(mem.subarray(s, e), s - lo);
    for (const [s, e] of this.hashHoles(!this.debugStacks)) if (e > lo && s < hi) bytes.fill(0, Math.max(s, lo) - lo, Math.min(e, hi) - lo);
    return { lo, bytes };
  }

  private digestBlocks(image = this.hashedImage()): { start: number; digests: number[] }[] {
    const { lo: base, bytes: mem } = image;
    return this.snapshots.ranges().map(([lo, hi]) => {
      const digests: number[] = [];
      for (let b = lo; b < hi; b += 4096) {
        const end = Math.min(hi, b + 4096);
        let h = 0x811c9dc5;
        for (let i = b; i < end; i++) h = Math.imul(h ^ mem[i - base], 16777619);
        digests.push(h >>> 0);
      }
      return { start: lo, digests };
    });
  }

  /**
   * Tests (RUSH_DESYNC_PROBE: where peers' states differ, in the simulation worker): the state after hash tick `tick` as the sim hash
   * covers it (the snapshot's ranges, the hash's holes zeroed) and its 4 KB digests. The game goes back to that state (a hash tick on
   * canonical inputs is kept) and NetMatch simulates the ticks after it again. Null when the state there is not kept.
   */
  probeState(tick: number): { lo: number; bytes: Uint8Array; blocks: { start: number; digests: number[] }[] } | null {
    if (!this.netMatch || this.timeline.simulatedTick < tick || this.snapshots.keptAtOrBefore(tick) !== tick) return null;
    this.beforeRollback(tick + 1, this.timeline.simulatedTick);
    this.timeline.rollbackTo(tick + 1);
    this.netMatch.dropSpeculation();
    this.netMatch.session.rewindSim(this.timeline.simulatedTick + 1);
    if (this.timeline.simulatedTick !== tick) return null;
    const image = this.hashedImage();
    return { ...image, blocks: this.digestBlocks(image) };
  }

  /**
   * After a desync's re-sync re-simulated its tick: the first bytes where this peer's state there differed from the state now (the
   * majority's, when the re-sync recovered), less what the hash leaves out, each as "<what it is> @0x<address> (<bytes> bytes)".
   */
  describeDesync(tick: number): string[] | null {
    const holes = this.hashHoles();
    const runs = this.snapshots.desyncDiff(tick, holes);
    if (!runs) return null;
    return runs.map(([lo, hi]) => `${this.describeAddress(lo)} @0x${lo.toString(16)} (${hi - lo} bytes)`);
  }

  /** What the byte at `address` is (web_describe_address), or its address. */
  describeAddress(address: number): string {
    if (!this.m._gcb_web_describe_address) return `0x${address.toString(16)}`;
    const p = this.m._malloc(160);
    const n = this.m._gcb_web_describe_address(address, p, 160);
    const text = new TextDecoder().decode(new Uint8Array(this.m.memory.buffer, p, n).slice());
    this.m._free(p);
    return text;
  }

  /** Test hook (the forced-desync test): at the first canonical tick from this one on, flip one hashed byte of the sim zone before the
   *  tick runs, once (-1: never). The tick's state is kept, so no rollback goes back past the flip. */
  corruptAfterTick = -1;
  /** What the test hook flipped: its address and what it is; null until it has. */
  corrupted: { tick: number; address: number; what: string } | null = null;

  /** Flip one byte of the sim zone that the sim hash covers (checked with the live hash), so this peer's state is wrong from here on. */
  /** @internal WatchedTimeline: before a tick runs */
  beforeTick(tick: number, canonical: boolean): void {
    if (this.corruptAfterTick >= 0 && !this.corrupted && canonical && tick >= this.corruptAfterTick) this.corruptOneByte(tick);
  }

  private corruptOneByte(tick: number) {
    const liveHash = this.m._gcb_web_live_hash;
    if (!liveHash) throw new Error('the forced desync needs the module export _gcb_web_live_hash');
    const out = this.m._malloc(8);
    const hashNow = () => {
      liveHash(out);
      return new DataView(this.m.memory.buffer).getBigUint64(out, true);
    };
    try {
      const ranges = this.snapshots.ranges();
      const [lo, hi] = ranges[ranges.length - 1]; // the sim zone
      const before = hashNow();
      // a byte of a heap record the game reads (first pass), else any byte (second pass); the hash must cover it
      const half = Math.floor((hi - lo) / 2);
      for (const recordsOnly of [true, false])
        for (let k = 0; k < 4096; k++) {
          const address = lo + half + ((k * SNAPSHOT_PAGE + 13) % half);
          if (recordsOnly && !this.describeAddress(address).startsWith('heap ')) continue;
          const mem = new Uint8Array(this.m.memory.buffer);
          mem[address] ^= 0x5a;
          if (hashNow() !== before) {
            this.corrupted = { tick, address, what: this.describeAddress(address) };
            return;
          }
          mem[address] ^= 0x5a; // not hashed (view state): put it back, try the next one
        }
      throw new Error('the forced desync found no hashed byte to flip');
    } finally {
      this.m._free(out);
    }
  }

  /** @internal WatchedTimeline */
  /** Called after every tick simulated (the simulation worker feeds the sound from it: a step of several ticks then sends it as it goes). */
  onTick: ((tick: number) => void) | null = null;

  afterTick(tick: number): void {
    this.ticksSimulated++;
    if (tick <= this.debugTick && tick % 30 === 0) {
      const blocks = this.digestBlocks();
      this.debugTickDigests[tick] = blocks.reduce((h, r) => r.digests.reduce((a, d) => Math.imul(a ^ d, 16777619), h), 0x811c9dc5) >>> 0;
      this.debugBlocksByTick[tick] = blocks;
    }
    if (tick === this.debugTick) this.debugImage = this.hashedImage();
    if (this.overTick !== null || this.m._gcb_match_over() === 0) return;
    this.overTick = tick;
    this.m._gcb_web_match_results(this.matchPtr, this.resultsPtr);
    this.results = decodeResults(new Uint8Array(this.m.memory.buffer).slice(this.resultsPtr, this.resultsPtr + RESULTS_SIZE));
  }

  /** @internal WatchedTimeline */
  beforeRollback(tick: number, simulated: number, speculative = false): void {
    if (!speculative) this.rollbacks.push({ to: tick, depth: simulated - tick + 1 });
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
