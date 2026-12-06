/**
 * NetMatch: one peer's networked match. It wires the protocol library's NetSession (online/lib/protocol) to
 * the game's input timeline and to a datagram transport (the WebRTC star, or anything with send()).
 *
 * The frame loop is the one session.ts documents: schedule the local pad, exchange datagrams, roll back when a
 * canonical tick differs from what was predicted, simulate up to the session's target tick, report hashes,
 * handle notices.
 *
 * The game side is reached only through GameTimeline. That interface is PROVISIONAL: lane "rollback" owns
 * the real boundary between the web host and the Wasm game (snapshots of linear memory, the field grants of
 * gcb_boot_tick). This one is the smallest set of calls the protocol needs, so a fake game can stand in for it
 * in tests, and the real one can be adapted to it.
 */
import { NetSession, type Notice } from '../../../online/lib/protocol/session.js';
import { matchInfoFromRequest, type MatchRequestLike } from '../../../online/lib/protocol/match.js';
import type { TickInputs } from '../../../online/lib/protocol/timeline.js';
import { TICK_MS, type PackedInput, type ProtocolConfig } from '../../../online/lib/protocol/types.js';

/**
 * PROVISIONAL game boundary (lane "rollback" defines the real one).
 * Ticks are the protocol's 60 Hz ticks (one VI field each).
 */
export interface GameTimeline {
  /** The local player's pad now, packed with packInput (online/lib/protocol/types.ts). */
  readLocalPad(): PackedInput;
  /** The last tick the game has simulated (-1 before tick 0). */
  readonly simulatedTick: number;
  /** Simulate exactly one tick, simulatedTick + 1, with these seat-indexed inputs and timeline events. */
  advance(inputs: TickInputs): void;
  /**
   * Restore the state from before `tick` (the state after tick - 1), or from an older tick when that one was not kept:
   * simulatedTick becomes tick - 1 or less, and NetMatch simulates the ticks between again. `speculative`: only speculative ticks are
   * undone (NetMatchOptions.speculativeTicks), no rollback.
   */
  rollbackTo(tick: number, speculative?: boolean): void;
  /** The 64-bit state hash after `tick` (a tick the game simulated and still holds). */
  stateHash(tick: number): bigint;
  /** Throw the state away and start again from the match start (desync re-sync). */
  resetToStart(): void;
  /** Whether the game holds the hash after `tick` now (absent: always). A due hash it does not hold is asked again later. */
  hasStateHash?(tick: number): boolean;
  /** Every peer's hash after `tick` agreed with this one's (a unanimous verdict): a desync re-sync may go back there. */
  hashAgreed?(tick: number): void;
  /**
   * A desync was found at hash tick `desyncTick`: restore the state after the newest agreed tick, and return that tick (simulatedTick
   * is then that tick); null when the game holds none (NetMatch then resets to the start).
   */
  rewindToAgreed?(desyncTick: number): number | null;
  /** After the re-sync's re-simulation passed `desyncTick` again: what differed in the state there (text, first first), or null. */
  describeDesync?(desyncTick: number): string[] | null;
}

/** One desync of this peer and its re-sync (NetMatch.desyncs). */
export interface DesyncRecord {
  /** The hash tick the verdict found this peer outside the majority at. */
  tick: number;
  /** This peer's hash there, the majority's (hex). */
  ownHash: string;
  majorityHash: string;
  /** 'agreed': back to the newest tick every peer agreed on (`from`); 'start': back to the match start (no tick agreed yet). */
  how: 'agreed' | 'start';
  from: number;
  /** The newest tick simulated when it was found (the re-simulation runs up to it with the view off). */
  simulatedBefore: number;
  /** Wall time it was found (ms, the step's clock); how long until the game was back at simulatedBefore. */
  foundAt: number;
  recoveryMs: number | null;
  ticksResimulated: number;
  /** This peer's hash at `tick` after the re-simulation (hex), and whether it is the majority's. */
  resimulatedHash: string | null;
  recovered: boolean | null;
  /** What differed (the game's describeDesync: the first differing bytes' places), once the re-simulation passed tick. */
  differences: string[] | null;
}

const hex = (h: bigint) => h.toString(16).padStart(16, '0');
/** After a re-sync from the start that left this peer outside the majority, the next one from the start waits this long (doubling). */
const RESYNC_FROM_START_BACKOFF_MS = 15_000;
/** The hashes this peer reported, and the verdicts' majorities, kept for the desync records (the newest so many). */
const HASH_LOG = 64;

export interface DatagramSender {
  send(seat: number, bytes: Uint8Array): boolean | void;
}

export interface NetMatchOptions {
  /** The lobby's match request (its inputDelay, when present, becomes the session's, unless config sets one: the pages do). */
  request: MatchRequestLike & { inputDelay?: number };
  seat: number;
  game: GameTimeline;
  transport: DatagramSender;
  now: number;
  /** This peer's clock minus the lobby server's clock (ms), for the request's startAt. */
  serverOffsetMs?: number;
  config?: Partial<ProtocolConfig>;
  /**
   * At most this many ticks per step (default: all the session allows). A peer that is far behind then catches up over
   * several host frames, and keeps sending and taking datagrams between them, instead of going silent for seconds
   * (long enough for the other peers to take its host, or its seat, for gone).
   */
  maxTicksPerStep?: number;
  /**
   * Both are per 60 Hz host frame (MAX_STEP_SCALE). A step that reaches the session's target (the step whose last ticks the page shows, and so builds a frame for) simulates at
   * most this many ticks (default: no limit). One that needs more stops two ticks short of the target, and the next step
   * simulates those last two (and the ticks the clock added) with the frame: the re-simulation of a rollback and the frame's
   * build fall in different host frames.
   */
  maxTicksWithFrame?: number;
  /**
   * The host finalises and sends the canonical ticks as soon as a datagram arrives (NetMatch.receive runs the protocol), instead of at
   * its next display frame: the canonical ticks reach the peers up to a host frame sooner, so their rollbacks are shallower.
   */
  answerAtOnce?: boolean;
  /** A peer that cannot keep its simulation at the clock runs a little behind it instead (NetSession.simLagTicks, adapted each step);
   *  the host slows the match's clock while one does (ProtocolConfig.minRate, in `config`). */
  timeSync?: boolean;
  /**
   * After a step that reaches the session's target, simulate this many ticks more (0 or 1), the local seat on the pad held now and the
   * others predicted, and go back from them at the next step. The game builds a frame of the state before each tick it simulates (its
   * display list closes in the next field), so the newest frame shows the target's own state, a tick sooner, instead of the tick before
   * it. What the frame shows is simulated, never extrapolated. The cost: the tick, and a restore of the target's kept state next step.
   */
  speculativeTicks?: number;
  /**
   * Time budget of a step (ms; absent: the tick counts alone). The ticks a step may simulate are as many as fit in it at the measured cost
   * of a re-simulated tick (its snapshot saves included), between STEP_MIN_TICKS and maxTicksPerStep, and the frame's step the same
   * (maxTicksWithFrame). A machine that re-simulates fast takes a whole rollback (30+ ticks at 400 ms) in the step that builds the frame;
   * a slow or loaded one spreads it over steps of about the budget instead of making one step several frames long.
   */
  stepBudgetMs?: number;
}

/**
 * The speculative tick needs headroom (its save and restore cost ~2.5 ms a step): it pauses while the steps' mean time is over
 * SPECULATE_OFF_MS and resumes under SPECULATE_ON_MS. Eight pages on one machine (each step 14-17 ms with it) drew at 15 fps with it on;
 * a slow machine then gets the frame a tick later instead of steps longer than its frames.
 */
const SPECULATE_OFF_MS = 10;
const SPECULATE_ON_MS = 7;
/** The weight of the newest step in the steps' mean time. */
const STEP_COST_WEIGHT = 1 / 32;
/** A step under a time budget may always simulate this many ticks. */
const STEP_MIN_TICKS = 4;
/** Of the step's budget, this much is kept for the ticks that build the frame (their recording costs ~3 ms). */
const FRAME_RESERVE_MS = 3;
/** The weight of the newest measure in the re-simulated tick's mean cost. */
const RESIM_COST_WEIGHT = 1 / 16;

/** Time sync: the lag grows this much (ticks) per step that ends behind the clock or held at the rollback window, and shrinks this much per
 *  step that keeps up; at most TIME_SYNC_MAX_LAG ticks. */
const TIME_SYNC_RAISE = 0.25;
const TIME_SYNC_EASE = 0.02;
const TIME_SYNC_MAX_LAG = 12;
/** A step that ends more than this many ticks behind the clock did not keep up. */
const TIME_SYNC_BEHIND = 1.5;

/**
 * maxTicksPerStep and maxTicksWithFrame are per 60 Hz host frame: at a lower frame rate (a slow GPU, software GL) they grow with the
 * host frame's mean interval, up to this many times, so the game still keeps up with the clock. The mean, not the last interval: one
 * long frame must not make the next step longer.
 */
const MAX_STEP_SCALE = 3;
/** The weight of the newest interval in that mean (about the last 30 frames). */
const FRAME_INTERVAL_WEIGHT = 1 / 32;

export interface StepResult {
  /** Ticks simulated in this step (re-simulated ones included). */
  simulated: number;
  /** The tick rolled back to, or null. */
  rollback: number | null;
  notices: Notice[];
}

export class NetMatch {
  readonly session: NetSession;
  private readonly game: GameTimeline;
  private readonly transport: DatagramSender;
  resyncs = 0;
  private readonly maxTicksPerStep: number;
  private readonly maxTicksWithFrame: number;
  private readonly answerAtOnce: boolean;
  private readonly timeSync: boolean;
  private readonly speculativeTicks: number;
  /** The first speculative tick the game holds (simulated past the last step's target), or null. */
  private speculatedFrom: number | null = null;
  /** The target whose state is kept for going back from the speculative ticks after it (OnlineMatchRun.keepTick), or null. */
  keepForSpeculation: number | null = null;
  /** Speculative ticks simulated, and steps that went back from them. */
  speculated = 0;
  speculationsUndone = 0;
  private readonly stepBudgetMs: number;
  /** A re-simulated tick's mean cost (ms, its snapshot saves included). */
  resimTickMs = 0.5;
  /** Steps whose ticks the time budget cut below what the session allowed. */
  stepsCutByBudget = 0;
  /** The steps' mean time (ms), whether the speculative tick is paused for it, and the steps it was. */
  stepMsMean = 0;
  speculationPaused = false;
  speculationPausedSteps = 0;
  /** The host frames' mean interval (ms) and the time of the last step. */
  private frameIntervalMs = TICK_MS;
  private lastStepAt: number | null = null;
  /** The last tick the current (or last) step simulates to. */
  stepEnd = -1;
  /** The ticks this step may simulate (maxTicksPerStep at this frame rate). */
  stepTicksAllowed = Infinity;
  /** Whether that is the session's target (not stopped short by maxTicksPerStep or maxTicksWithFrame). */
  stepReachesTarget = true;
  /** Due hashes the game did not hold at the time (asked again at the next step). */
  hashesNotHeld = 0;
  /** Every desync of this peer and how it re-synced. */
  readonly desyncs: DesyncRecord[] = [];
  /** Self desync notices for hash ticks a re-sync had already re-simulated (their hashes were of the state it replaced). */
  desyncsSuperseded = 0;
  /** The newest hash tick reported when the last re-sync began: desyncs at or before it are of the replaced state. */
  private resyncedThrough = -1;
  private readonly reported = new Map<number, bigint>();
  private readonly majorities = new Map<number, bigint | null>();
  /** Desync notices of this peer left without a re-sync: one from the start waits after one that failed (resyncFromStartAfter). */
  desyncsDeferred = 0;
  /** No re-sync from the start before this time (the step's clock, ms), and the wait after the next one that fails. */
  private resyncFromStartAfter = -Infinity;
  private resyncFromStartBackoffMs = RESYNC_FROM_START_BACKOFF_MS;
  /** The re-sync under way (its record), until the game is back at the tick it was at. */
  private resync: DesyncRecord | null = null;
  /** Called with each desync record when it is found and again when its re-sync is done (the page logs it). */
  onDesync: ((d: DesyncRecord, phase: 'found' | 'recovered') => void) | null = null;
  /** Tests (the desync probe): called for every desync verdict, this peer's or another's, before this peer re-syncs. */
  onDesyncNotice: ((tick: number) => void) | null = null;

  constructor(opts: NetMatchOptions) {
    this.game = opts.game;
    this.transport = opts.transport;
    this.maxTicksPerStep = opts.maxTicksPerStep ?? Infinity;
    this.maxTicksWithFrame = opts.maxTicksWithFrame ?? Infinity;
    this.answerAtOnce = opts.answerAtOnce ?? false;
    this.timeSync = opts.timeSync ?? false;
    this.speculativeTicks = Math.max(0, Math.min(1, opts.speculativeTicks ?? 0));
    this.stepBudgetMs = opts.stepBudgetMs ?? Infinity;
    // the timeline on the lobby server's clock (every machine's estimate of it): a peer's tick is right from its first step, before any
    // PONG, whatever its own clock reads (two players' clocks a second or two apart made the first PONG and the first CANON each move
    // the peer's tick by that much)
    this.session = new NetSession({
      match: matchInfoFromRequest(opts.request, 0),
      clockOffsetMs: -(opts.serverOffsetMs ?? 0),
      seat: opts.seat,
      now: opts.now,
      config: { inputDelay: opts.request.inputDelay ?? 2, ...opts.config },
    });
  }

  /** A datagram from `seat` arrived. */
  receive(seat: number, bytes: Uint8Array, now: number): void {
    this.session.receive(seat, bytes, now);
    if (this.answerAtOnce && this.session.role === 'host') this.pump(now);
  }

  /**
   * The protocol without the game, between frames: timers, acks, pings, the host's finalised ticks, this peer's inputs already
   * scheduled. The page calls it from a heartbeat that runs when the display frames do not (a hidden tab has none; a run of slow
   * frames leaves long gaps), so the other peers keep hearing this one. It simulates nothing; the next step does.
   */
  pump(now: number): void {
    for (const pkt of this.session.update(now)) this.transport.send(pkt.to, pkt.bytes);
  }

  /** The newest tick simulated on the timeline's own inputs, the speculative ticks left out. */
  get realSimulatedTick(): number {
    return this.speculatedFrom !== null ? this.speculatedFrom - 1 : this.game.simulatedTick;
  }

  /** The game was moved outside a step (a re-sync, a probe): it holds no speculative tick to go back from. */
  dropSpeculation(): void {
    this.speculatedFrom = null;
  }

  /**
   * One host frame. At most maxTicksPerStep ticks are simulated, the re-simulated ones of a rollback included: a rollback deeper
   * than that is spread over several frames (the ticks between the restored state and the rollback's tick are canonical, so
   * inputsFor gives their canonical records), and so is a catch-up.
   */
  step(now: number): StepResult {
    const t0 = performance.now();
    const r = this.stepAt(now);
    this.stepMsMean += (performance.now() - t0 - this.stepMsMean) * STEP_COST_WEIGHT;
    if (this.stepMsMean > SPECULATE_OFF_MS) this.speculationPaused = true;
    else if (this.stepMsMean < SPECULATE_ON_MS) this.speculationPaused = false;
    if (this.speculationPaused) this.speculationPausedSteps++;
    return r;
  }

  private stepAt(now: number): StepResult {
    const s = this.session;
    s.setLocalInput(this.game.readLocalPad(), now);
    for (const pkt of s.update(now)) this.transport.send(pkt.to, pkt.bytes);
    const spec = this.speculatedFrom;
    const realBefore = this.realSimulatedTick;
    // speculative ticks held and nothing new to simulate (no tick due, no rollback): the frame built from them stays as it is
    if (spec !== null && !s.rollbackPending && s.targetTickPeek(now) < spec) return this.finishStep(now, 0, null, false, false);
    const rollback = s.takeRollback();
    let restoreTo = rollback;
    if (spec !== null) {
      this.speculatedFrom = null;
      s.undoSpeculation(spec);
      if (restoreTo === null || spec < restoreTo) restoreTo = spec;
    }
    if (restoreTo !== null && restoreTo <= this.game.simulatedTick) {
      const onlySpeculative = rollback === null;
      if (onlySpeculative) this.speculationsUndone++;
      this.game.rollbackTo(restoreTo, onlySpeculative);
    }
    let simulated = 0;
    if (this.lastStepAt !== null)
      this.frameIntervalMs += (Math.min(now - this.lastStepAt, 1000) - this.frameIntervalMs) * FRAME_INTERVAL_WEIGHT;
    this.lastStepAt = now;
    const scale = Math.min(Math.max(this.frameIntervalMs / TICK_MS, 1), MAX_STEP_SCALE);
    const from = this.game.simulatedTick;
    const stalls0 = s.stats.stalls;
    let sessionTarget = s.targetTick(now);
    // a peer that starts late (a long start-up, a link slow to open: its first step past the rollback window) simulates nothing before
    // the host's first canonical tick. It predicted the race's first ticks, rolled back to the start when the canonical ones came, and
    // ran on from a state its peers never had: every hash after it outside the majority, and every re-sync from the start the same
    // again. A peer on time predicts its first ticks as before (it holds at the rollback window until the first canonical tick).
    if (s.role === 'peer' && s.log.last < 0 && this.game.simulatedTick < 0 && s.tickNow(now) > s.cfg.rollbackWindow)
      sessionTarget = this.game.simulatedTick;
    const held = s.stats.stalls !== stalls0;
    this.stepTicksAllowed = Math.round(this.maxTicksPerStep * scale);
    let withFrame = Math.round(this.maxTicksWithFrame * scale);
    if (Number.isFinite(this.stepBudgetMs)) {
      const fit = Math.max(STEP_MIN_TICKS, Math.floor(((this.stepBudgetMs - FRAME_RESERVE_MS) * scale) / Math.max(this.resimTickMs, 0.05)));
      if (fit < this.stepTicksAllowed && sessionTarget - from > fit) this.stepsCutByBudget++;
      this.stepTicksAllowed = Math.min(this.stepTicksAllowed, fit);
      withFrame = Math.min(withFrame, fit);
    }
    let target = Math.min(sessionTarget, from + this.stepTicksAllowed);
    const cutForFrame = target === sessionTarget && target - from > withFrame;
    if (cutForFrame) target = sessionTarget - 2;
    this.stepReachesTarget = target === sessionTarget;
    const speculate = this.speculativeTicks > 0 && !this.speculationPaused && this.stepReachesTarget && !cutForFrame && target >= 0 && s.role !== 'gathering' ? this.speculativeTicks : 0;
    this.stepEnd = Math.max(from, target) + speculate;
    this.keepForSpeculation = speculate ? target : null;
    const resimTo = Math.min(target, realBefore);
    let resimStart = resimTo > from ? performance.now() : 0;
    for (let t = from + 1; t <= target; t++) {
      this.game.advance(s.inputsFor(t));
      simulated++;
      if (this.resync && t === this.resync.tick) this.resyncPassed(t);
      if (t === resimTo && resimStart) {   // the ticks simulated again (a rollback's, the speculative tick's): their mean cost
        this.resimTickMs += ((performance.now() - resimStart) / (resimTo - from) - this.resimTickMs) * RESIM_COST_WEIGHT;
        resimStart = 0;
      }
    }
    for (let k = 1; k <= speculate; k++) {
      this.game.advance(s.speculativeInputsFor(target + k));
      this.speculated++;
    }
    if (speculate) this.speculatedFrom = target + 1;
    this.keepForSpeculation = null;
    return this.finishStep(now, simulated, rollback, held, cutForFrame);
  }

  /** The rest of a step: the time sync, the re-sync's progress, the due hashes, the notices. */
  private finishStep(now: number, simulated: number, rollback: number | null, held: boolean, cutForFrame: boolean): StepResult {
    const s = this.session;
    // every role, the host too: the lag goes to the host with the inputs (the host's own counts there as well), and the host slows the
    // timeline clock for the largest (ProtocolConfig.minRate)
    if (this.timeSync) {
      const behind = s.tickNow(now) - this.realSimulatedTick;
      // a step that re-simulated a rollback, or stopped two ticks short to build the frame in the next step (maxTicksWithFrame), is
      // behind by design, not for want of time: counting it put the view (and the player's own car) ever further behind the clock as
      // the rollbacks grew deeper with the round trip
      if (held || (behind > TIME_SYNC_BEHIND && rollback === null && !cutForFrame))
        s.simLagTicks = Math.min(TIME_SYNC_MAX_LAG, s.simLagTicks + TIME_SYNC_RAISE);
      else s.simLagTicks = Math.max(0, s.simLagTicks - TIME_SYNC_EASE);
    } else s.simLagTicks = 0;
    if (this.resync) {
      this.resync.ticksResimulated += simulated;
      if (this.realSimulatedTick >= this.resync.simulatedBefore) {
        this.resync.recoveryMs = now - this.resync.foundAt;
        this.onDesync?.(this.resync, 'recovered');
        this.resync = null;
      }
    }
    for (const t of s.hashDue()) {
      if (this.game.hasStateHash && !this.game.hasStateHash(t)) {
        this.hashesNotHeld++;
        break; // in tick order: the later ones wait too
      }
      const h = this.game.stateHash(t);
      this.remember(this.reported, t, h);
      s.submitHash(t, h, now);
    }
    const notices = s.drainNotices();
    for (const n of notices) {
      if (n.type === 'verdict') {
        this.remember(this.majorities, n.tick, n.tally.majority);
        if (n.tally.minority.length === 0 && n.tally.agree.includes(s.seat)) this.game.hashAgreed?.(n.tick);
      }
      if (n.type === 'desync') this.onDesyncNotice?.(n.tick);
      if (n.type === 'desync' && n.self) this.resyncFrom(n.tick, now);
    }
    return { simulated, rollback, notices };
  }

  private remember<V>(map: Map<number, V>, tick: number, v: V) {
    map.set(tick, v);
    if (map.size > HASH_LOG) map.delete(map.keys().next().value as number);
  }

  /**
   * This peer's hash after `tick` was outside the majority: back to the newest tick every peer agreed on and re-simulate from there
   * with the view off (or, with none agreed yet, from the start). A desync at a hash tick reported before the last re-sync began is of
   * the state that re-sync replaced, and changes nothing.
   */
  private resyncFrom(tick: number, now: number) {
    if (tick <= this.resyncedThrough) {
      this.desyncsSuperseded++;
      return;
    }
    const s = this.session;
    const own = this.reported.get(tick);
    const majority = this.majorities.get(tick);
    const before = this.realSimulatedTick;
    // a re-sync from the start that did not bring this peer back to the majority will not the next time either (it runs the same
    // ticks on the same inputs): re-simulating the whole race again at every hash tick only kept the view frozen and the game ever
    // further behind the clock. After one that failed, the next from the start waits RESYNC_FROM_START_BACKOFF_MS, doubling each time.
    // (rewindToAgreed changes nothing when it returns null)
    const agreed = this.game.rewindToAgreed?.(tick) ?? null;
    if (agreed === null && now < this.resyncFromStartAfter) {
      this.desyncsDeferred++;
      return;
    }
    this.speculatedFrom = null;   // the game went back past them
    if (agreed !== null) s.rewindSim(agreed + 1);
    else {
      this.game.resetToStart();
      s.resetSim();
    }
    this.resyncs++;
    this.resyncedThrough = s.reportedHashTick;
    const d: DesyncRecord = {
      tick,
      ownHash: own !== undefined ? hex(own) : '?',
      majorityHash: majority !== undefined && majority !== null ? hex(majority) : '?',
      how: agreed !== null ? 'agreed' : 'start',
      from: agreed ?? -1,
      simulatedBefore: before,
      foundAt: now,
      recoveryMs: null,
      ticksResimulated: 0,
      resimulatedHash: null,
      recovered: null,
      differences: null,
    };
    this.desyncs.push(d);
    if (this.resync) this.onDesync?.(this.resync, 'recovered'); // a re-sync cut short by the next one
    this.resync = d;
    this.onDesync?.(d, 'found');
  }

  /** The re-sync's re-simulation reached its desync's tick again: the hash there now, and what had differed. */
  private resyncPassed(t: number) {
    const d = this.resync!;
    if (!this.game.hasStateHash || this.game.hasStateHash(t)) {
      const h = hex(this.game.stateHash(t));
      d.resimulatedHash = h;
      d.recovered = d.majorityHash === '?' ? null : h === d.majorityHash;
      if (d.how === 'start' && d.recovered === false) {
        this.resyncFromStartAfter = (this.lastStepAt ?? d.foundAt) + this.resyncFromStartBackoffMs;
        this.resyncFromStartBackoffMs *= 2;
      } else if (d.recovered) this.resyncFromStartBackoffMs = RESYNC_FROM_START_BACKOFF_MS;
    }
    d.differences = this.game.describeDesync?.(t) ?? null;
  }
}
