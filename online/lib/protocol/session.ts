/**
 * NetSession: one peer's side of a match, host or not. Transport-agnostic and clock-agnostic:
 *
 *   const s = new NetSession({ match, seat, now });
 *   // every frame (or more often):
 *   s.setLocalInput(packedPad, now);              // the local player's pad, sampled now
 *   for (const pkt of s.update(now)) channelTo(pkt.to).send(pkt.bytes);
 *   const rb = s.takeRollback();                  // restore the snapshot before rb, re-simulate from rb
 *   for (let t = game.tick + 1; t <= s.targetTick(now); t++) game.step(s.inputsFor(t));
 *   for (const t of s.hashDue()) s.submitHash(t, game.hashAfter(t), now);
 *   for (const n of s.drainNotices()) ...         // host change, desync verdicts
 *   // on every datagram:  s.receive(fromSeat, bytes, now)
 *
 * Roles: 'host' (owns the input timeline), 'peer', 'gathering' (claiming the host role after the host
 * dropped, collecting the other peers' state before resuming the timeline).
 */
import { ClockSync } from './clock.js';
import { VoteBox, tallyVotes, type Tally, type Vote } from './desync.js';
import { HostTimeline } from './host.js';
import { nextHostCandidate, outranks } from './migration.js';
import { CanonLog, Predictor, type TickInputs } from './timeline.js';
import {
  DEFAULT_CONFIG,
  EV_AI_TAKEOVER,
  EV_HOST_CHANGE,
  EV_HUMAN_RETURN,
  EV_PARK,
  TICK_MS,
  type CanonTick,
  type MatchInfo,
  type PackedInput,
  type ProtocolConfig,
  type TimelineClock,
  type TimelineEvent,
} from './types.js';
import {
  MSG_CANON,
  MSG_CANON_SYNC,
  MSG_HASH,
  MSG_HELLO,
  MSG_HOST_CLAIM,
  MSG_INPUT,
  MSG_PING,
  MSG_PONG,
  MSG_SYNC_REQ,
  MSG_VERDICT,
  WireError,
  VersionError,
  decode,
  encode,
  type Msg,
} from './wire.js';

export type Role = 'host' | 'peer' | 'gathering';

export interface Outgoing {
  to: number;
  bytes: Uint8Array;
}

export type Notice =
  | { type: 'host-change'; seat: number; epoch: number; tick: number }
  | { type: 'verdict'; tick: number; tally: Tally }
  | { type: 'desync'; tick: number; minority: number[]; self: boolean }
  /** hostArbiter 'lobby': the host has been silent for hostTimeoutMs; report it (repeated while it stays silent). */
  | { type: 'host-silent'; seat: number; epoch: number; humans: number[]; next: number }
  /** hostArbiter 'lobby': this host was frozen for longer than hostTimeoutMs; ask the lobby whether it still is (confirmHost). */
  | { type: 'host-check'; seat: number; epoch: number }
  /** A peer's message of another protocol version arrived (once per seat): that page runs another build, and the two cannot play. */
  | { type: 'version'; seat: number; version: number };

interface Link {
  /** The peer's last contiguous canonical tick + 1 (its ack). */
  next: number;
  /** Highest tick already sent fresh to this peer. */
  sentUpTo: number;
  lastAckMs: number;
  lastHeardMs: number;
  lastRetxMs: number;
}

interface Gather {
  startMs: number;
  /** 'lobby': the timeline resumes only once the log holds every tick below this (the lobby's resumeAt). */
  mustReach: number;
  prevEpoch: number;
  hellos: Map<number, number>;
  lastClaimMs: number;
  lastSyncReqMs: number;
}

export interface SessionStats {
  rollbacks: number;
  maxRollbackDepth: number;
  badPackets: number;
  migrations: number;
  hostChanges: number;
  verdicts: number;
  desyncsSelf: number;
  stalls: number;
  /** Canonical ticks this peer dropped because a new host did not share them (0 when no canonical tick was ever replaced). */
  truncatedTicks: number;
  /** Changes of the adaptive input delay (ProtocolConfig.adaptiveInputDelay). */
  inputDelayChanges: number;
  /** Host: changes of the timeline clock's rate (ProtocolConfig.minRate), and the slowest rate it set. */
  rateChanges: number;
  minRateSet: number;
  /** Messages of another protocol version (a page of another build), and the newest version seen in them. */
  otherVersion: number;
}

/**
 * Measurement hooks (the web page's net stats). Times are in ticks of the timeline clock, fractional.
 *  - inputArrived: an INPUT reached the host; `tick` is its newest tick, `lead` that tick minus the host's tick now (positive: early; the host
 *    substitutes "repeat last" once its tick passes tick + maxLateTicks, so a lead below -maxLateTicks came too late);
 *  - canonArrived: a canonical tick became contiguous at a peer; `lag` is the peer's tick now minus that tick.
 */
export interface SessionObserver {
  inputArrived?(seat: number, tick: number, lead: number): void;
  canonArrived?(tick: number, lag: number): void;
}

/** Adaptive input delay (ProtocolConfig.adaptiveInputDelay): this many of this peer's inputs substituted within LATE_WINDOW canonical
 *  ticks raise the delay by a tick; ON_TIME_TICKS canonical ticks with none lower it by one. */
const LATE_RAISE = 3;
const LATE_WINDOW = 60;
const ON_TIME_TICKS = 600;

/** Host: a seat's lag (its INPUTs) counts for the timeline clock's rate this long after it came. */
const LAG_FRESH_MS = 1000;

/** Below this silence the host waits for a seat's input; above it the seat's ticks finalise at the deadline. */
const CONNECTED_MS = 300;

/** Adaptive window: the samples it looks back over (about 2 s of canonical batches or inputs), and the margin past the largest. */
const ADAPT_SAMPLES = 120;
const WINDOW_MARGIN = 2;
/** Host, adaptive window: until a seat's inputs have given this many lateness samples, the host waits for them as long as it may
 *  (maxLateTicksAdaptive). A wait sized from no samples (maxLateTicks, 5 ticks) repeated the last input of every seat more than ~80 ms
 *  away for the race's first inputs: each repeat corrected that player's own car, and three raised their input delay for good. */
const LATE_WAIT_SETTLE_SAMPLES = 30;

export class NetSession {
  readonly cfg: ProtocolConfig;
  readonly log: CanonLog;
  readonly predictor: Predictor;
  readonly seat: number;
  readonly match: MatchInfo;
  role: Role;
  hostSeat: number;
  epoch = 0;

  private clock = new ClockSync();
  private host: HostTimeline | null = null;
  private links = new Map<number, Link>();
  private votes = new VoteBox();
  private out: Outgoing[] = [];
  private notices: Notice[] = [];

  private localInputs = new Map<number, PackedInput>();
  private lastScheduled = -1;

  private lastHeardHost: number;
  private lastPingMs = -Infinity;
  private pingSeq = 0;
  private lastInputSendMs = -Infinity;
  private lastInputSentTop = -1;
  private failedHosts = new Set<number>();
  private rollback: number | null = null;

  private myHashes = new Map<number, { hash: bigint; lastSentMs: number }>();
  private lastHashTick = -1;
  private verdictSeen = new Set<number>();

  private gather: Gather | null = null;
  /** The timeline clock (the host's, as the last CANON from it carried; the host's own on the host). */
  timeline: TimelineClock;
  /** Host: each seat's simulation lag as its last INPUT said, and when it came. */
  private seatLags = new Map<number, { lag: number; at: number }>();
  private lastRateUpdateMs = -Infinity;
  /** The seats whose messages of another protocol version were reported (notice 'version'). */
  private versionReported = new Set<number>();
  /** First tick finalised in the current host epoch. */
  private epochBase = 0;
  private buffered: { seat: number; tick: number; input: PackedInput }[] = [];

  /** The last update() call: a gap longer than hostTimeoutMs means this tab was frozen. */
  private lastUpdateMs: number;
  /** hostArbiter 'lobby': a peer does not report the host silent before this (the links to a new host coming up). */
  private graceUntil = -Infinity;
  private lastSilentNoticeMs = -Infinity;
  /** hostArbiter 'lobby': a host back from a freeze finalises nothing until the lobby confirms it (or the check times out). */
  private hostCheckSince: number | null = null;

  readonly stats: SessionStats = {
    rollbacks: 0,
    maxRollbackDepth: 0,
    badPackets: 0,
    migrations: 0,
    hostChanges: 0,
    verdicts: 0,
    desyncsSelf: 0,
    stalls: 0,
    truncatedTicks: 0,
    inputDelayChanges: 0,
    rateChanges: 0,
    minRateSet: 1,
    otherVersion: 0,
  };

  /**
   * `clockOffsetMs`: this machine's guess of the timeline clock minus its own clock before any PONG (the lobby server's clock less
   * this one's: the match's startMs is then on the server's clock, which every machine's start was set by). The host's clock is its
   * guess of the server's from then on (frozen); a peer's starts at its guess and locks onto the host's from the PONGs (ClockSync).
   * 0 (the default): the machines' own clocks, startMs on the host's.
   */
  constructor(opts: { match: MatchInfo; seat: number; now: number; config?: Partial<ProtocolConfig>; clockOffsetMs?: number }) {
    this.cfg = { ...DEFAULT_CONFIG, ...opts.config };
    this.baseInputDelay = this.cfg.inputDelay;
    this.baseMaxLate = this.cfg.maxLateTicks;
    if (this.cfg.adaptiveWindow) this.cfg.maxLateTicks = this.cfg.maxLateTicksAdaptive;   // no lateness measured yet (LATE_WAIT_SETTLE_SAMPLES)
    this.adaptedWindow = this.cfg.rollbackWindow;
    this.match = opts.match;
    this.timeline = { anchorClock: opts.match.startMs, anchorTick: 0, rate: 1 };
    this.seat = opts.seat;
    this.log = new CanonLog(opts.match.seatCount, opts.match.seatKinds);
    this.predictor = new Predictor(this.log, opts.seat);
    this.hostSeat = opts.match.hostSeat;
    this.lastHeardHost = opts.now;
    this.lastUpdateMs = opts.now;
    if (opts.seat === opts.match.hostSeat) {
      this.role = 'host';
      this.clock.freeze(opts.clockOffsetMs ?? 0);
      this.host = new HostTimeline(this.log, this.epoch, this.cfg);
      for (const s of this.humanSeats()) if (s !== this.seat) this.links.set(s, this.newLink(0, opts.now));
    } else {
      this.role = 'peer';
      if (opts.clockOffsetMs !== undefined) this.clock.seed(opts.clockOffsetMs);
    }
  }

  // ------------------------------------------------------------------ clock

  hostClock(now: number): number {
    return now + this.clock.offsetAt(now);
  }
  /** The timeline's tick at `now` (fractional): the timeline clock at the host's clock now (TimelineClock). */
  timelineTick(now: number): number {
    const c = this.timeline;
    return c.anchorTick + ((this.hostClock(now) - c.anchorClock) * c.rate) / TICK_MS;
  }
  currentTick(now: number): number {
    return Math.floor(this.timelineTick(now));
  }
  /** The timeline's ticks per ms of real time (1 / TICK_MS at the full rate). */
  get ticksPerMs(): number {
    return this.timeline.rate / TICK_MS;
  }
  get clockSynced(): boolean {
    return this.clock.synced;
  }
  get rttMs(): number {
    return this.clock.rtt;
  }

  // ------------------------------------------------------------------ game-facing API

  /** Schedule the local pad for tick currentTick + inputDelay (and any ticks skipped since the last call). */
  setLocalInput(input: PackedInput, now: number): void {
    const t = this.currentTick(now) + this.cfg.inputDelay;
    if (t < 0 || t <= this.lastScheduled) return;
    const from = Math.max(this.lastScheduled + 1, t - 3 * this.rollbackWindow, 0);
    for (let k = from; k <= t; k++) {
      this.localInputs.set(k, input);
      if (this.role === 'host') this.host!.submit(this.seat, k, input);
      else if (this.role === 'gathering') this.buffered.push({ seat: this.seat, tick: k, input });
    }
    this.lastScheduled = t;
    if (this.localInputs.size > 8 * this.cfg.maxRollbackWindow + 64) {
      const keepFrom = Math.min(this.log.next, this.predictor.simTick + 1) - 2;
      for (const k of this.localInputs.keys()) if (k < keepFrom) this.localInputs.delete(k);
    }
  }

  /**
   * Time sync of a peer whose machine cannot keep its simulation at the timeline's tick (NetMatch adapts it): its simulation and view
   * run this many ticks behind the clock, so it predicts that much less far past the canonical ticks (shallower rollbacks, no holds),
   * instead of falling behind and catching up in bursts. Its inputs are still scheduled on the clock (they reach the host on time);
   * the player sees the race this much later. Each INPUT tells the host this lag, and the host slows the timeline clock for it
   * (ProtocolConfig.minRate), so that the lag can shrink again.
   */
  simLagTicks = 0;

  /** Highest tick the game may simulate now (it stalls rather than predict past the rollback window). */
  targetTick(now: number): number {
    const t = Math.floor(this.tickNow(now));
    const cap = this.log.last + this.rollbackWindow;
    if (t > cap) {
      this.stats.stalls++;
      return cap;
    }
    return t;
  }

  /** targetTick without counting a hold. */
  targetTickPeek(now: number): number {
    return Math.min(Math.floor(this.tickNow(now)), this.log.last + this.rollbackWindow);
  }

  /** Whether a rollback is waiting (takeRollback would return a tick), and its tick. */
  get rollbackPending(): boolean {
    return this.rollback !== null;
  }
  get pendingRollback(): number | null {
    return this.rollback;
  }

  /** Earliest tick whose simulation used wrong inputs (restore the state before it), or null. */
  takeRollback(): number | null {
    const r = this.rollback;
    this.rollback = null;
    if (r !== null) {
      const depth = this.predictor.simTick - r + 1;
      this.stats.rollbacks++;
      if (depth > this.stats.maxRollbackDepth) this.stats.maxRollbackDepth = depth;
      this.predictor.rewind(r);
    }
    return r;
  }

  /** Inputs (canonical or predicted) for tick t. Call in tick order after takeRollback(). */
  inputsFor(t: number): TickInputs {
    return this.predictor.inputsFor(t, (k) => this.localInputs.get(k) ?? this.ownLastCanon());
  }

  /**
   * Inputs for a speculative tick past the ticks scheduled so far (NetMatch speculativeTicks): as inputsFor, the local seat's input the
   * newest one scheduled (the pad held now). The game simulates it only to build the frame of the tick before it, and goes back from it
   * at the next step (undoSpeculation).
   */
  speculativeInputsFor(t: number): TickInputs {
    const held = this.localInputs.get(this.lastScheduled) ?? this.ownLastCanon();
    return this.predictor.inputsFor(t, (k) => this.localInputs.get(k) ?? held);
  }

  /** The game went back from its speculative ticks to the state after tick - 1: their predictions are forgotten (a pending rollback stays). */
  undoSpeculation(tick: number): void {
    this.predictor.rewind(tick);
  }

  /** Hash ticks that are canonical and simulated but not yet reported. */
  hashDue(): number[] {
    let lim = Math.min(this.log.last, this.predictor.simTick);
    if (this.rollback !== null) lim = Math.min(lim, this.rollback - 1);
    const iv = this.cfg.hashInterval;
    const out: number[] = [];
    for (let t = (Math.floor(Math.max(this.lastHashTick, 0) / iv) + 1) * iv; t <= lim; t += iv) out.push(t);
    return out;
  }

  /** Report this peer's 64-bit sim hash after tick `tick` (a multiple of hashInterval). */
  submitHash(tick: number, hash: bigint, now: number): void {
    if (tick > this.lastHashTick) this.lastHashTick = tick;
    if (this.role === 'peer') this.myHashes.set(tick, { hash, lastSentMs: -Infinity });
    else this.addVote(this.seat, tick, hash, now);
  }

  drainNotices(): Notice[] {
    const n = this.notices;
    this.notices = [];
    return n;
  }

  /**
   * The game rebuilt its state from the match start (desync re-sync by fast-forward, or a reconnect that
   * lost memory): every prediction is void and the next inputsFor() call starts again at tick 0.
   */
  resetSim(): void {
    this.rewindSim(0);
  }

  /**
   * The game went back to the state after tick - 1 outside a rollback this session asked for (a desync re-sync from the
   * newest tick every peer agreed on): every prediction from `tick` on is void, and the next inputsFor() call is for `tick`.
   * The hashes already reported stay reported (the ticks re-simulated up to them are not reported again).
   */
  rewindSim(tick: number): void {
    this.predictor.rewind(Math.max(tick, 0));
    this.rollback = null;
  }

  /** The newest tick whose hash this peer has reported. */
  get reportedHashTick(): number {
    return this.lastHashTick;
  }

  /** The app learned the current host from elsewhere (e.g. the lobby server): connect to it. */
  setHostHint(seat: number, epoch: number, now: number): void {
    if (epoch < this.epoch || seat === this.seat) return;
    this.acceptHost(seat, epoch, now);
    this.send(seat, { t: MSG_HELLO, seat: this.seat, epoch: this.epoch, next: this.log.next });
  }

  /**
   * hostArbiter 'lobby': the lobby's host term (lib/protocol/host-term.ts), from its answer to a report or from its
   * signal to every member. `seat` owns the timeline from term `epoch` on. A term this session already has or has passed
   * changes nothing. When `seat` is this one, it gathers the other peers' state and resumes the timeline from the
   * newest canonical tick any of them holds, and never before `resumeAt` (the newest any reporter told the lobby it
   * holds; the same term again with a higher resumeAt raises it while gathering); otherwise it follows the new host.
   */
  lobbyHost(seat: number, epoch: number, now: number, resumeAt = 0): void {
    if (epoch === this.epoch && seat === this.seat && this.gather) {
      this.gather.mustReach = Math.max(this.gather.mustReach, resumeAt);
      return;
    }
    if (epoch < this.epoch || (epoch === this.epoch && seat === this.hostSeat)) return;
    if (seat === this.seat) {
      if (this.role !== 'peer') this.demote();
      this.startGathering(now, epoch);
      if (this.gather) this.gather.mustReach = resumeAt;
      return;
    }
    this.acceptHost(seat, epoch, now);
    this.graceUntil = now + this.cfg.relinkGraceMs;
    this.send(seat, { t: MSG_HELLO, seat: this.seat, epoch: this.epoch, next: this.log.next });
  }

  /** hostArbiter 'lobby': the lobby's answer to a 'host-check'. */
  confirmHost(seat: number, epoch: number, now: number, resumeAt = 0): void {
    if (epoch > this.epoch || seat !== this.hostSeat) {
      this.lobbyHost(seat, epoch, now, resumeAt);
      return;
    }
    if (this.hostCheckSince !== null) this.resumeAfterCheck(now);
  }

  /** Waiting for the lobby's answer to a 'host-check'. */
  get hostCheckPending(): boolean {
    return this.hostCheckSince !== null;
  }

  /** Measurement hooks (SessionObserver), or null. */
  observer: SessionObserver | null = null;

  /** How far past the newest canonical tick this peer predicts now (ticks): ProtocolConfig.adaptiveWindow. */
  get rollbackWindow(): number {
    if (!this.cfg.adaptiveWindow) return this.cfg.rollbackWindow;
    if (this.canonLags.length === 0) {
      // no lag measured yet (the race's first ticks): the host's log trails its clock by up to its wait for a seat's inputs; a peer's first
      // canonical tick comes about a round trip late, a trip it may not have measured yet (no PONG yet at 400 ms by tick 20), so it
      // predicts as far as it may until the first one comes (one re-simulation from the start then). At the base window a 400 ms peer held
      // once at the start (367 ms, tick 21).
      const rtt = this.clock.rtt;
      const guess = this.role === 'host' ? this.cfg.maxLateTicks + WINDOW_MARGIN
        : this.clock.synced && Number.isFinite(rtt) ? Math.ceil(rtt / TICK_MS) + 2 * WINDOW_MARGIN : this.cfg.maxRollbackWindow;
      return Math.min(this.cfg.maxRollbackWindow, Math.max(this.cfg.rollbackWindow, guess));
    }
    return this.adaptedWindow;
  }
  private adaptedWindow = 0;
  /** Peer: how far behind its clock each recent canonical tick arrived (ticks). Host: each seat's recent input lateness (ticks). */
  private canonLags: number[] = [];
  private seatLateness = new Map<number, number[]>();

  /** Adaptive window: the log grew (a peer: a CANON; the host: ticks it finalised); the lag of its newest tick behind this machine's clock
   *  sets the window. */
  private adaptWindow(now: number) {
    if (!this.cfg.adaptiveWindow) return;
    this.canonLags.push(this.tickNow(now) - this.log.last);
    if (this.canonLags.length > ADAPT_SAMPLES) this.canonLags.shift();
    const need = Math.ceil(Math.max(...this.canonLags)) + WINDOW_MARGIN;
    this.adaptedWindow = Math.min(this.cfg.maxRollbackWindow, Math.max(this.cfg.rollbackWindow, need));
  }

  /** Host, adaptive window: an INPUT's newest tick arrived `lead` ticks before the host's tick (negative: late); the wait follows. */
  private adaptLateWait(seat: number, lead: number) {
    if (!this.cfg.adaptiveWindow) return;
    let l = this.seatLateness.get(seat);
    if (!l) this.seatLateness.set(seat, (l = []));
    l.push(Math.max(0, -lead));
    if (l.length > ADAPT_SAMPLES) l.shift();
    let worst = 0;
    for (const v of this.seatLateness.values()) {
      if (v.length < LATE_WAIT_SETTLE_SAMPLES) worst = Infinity;
      for (const x of v) if (x > worst) worst = x;
    }
    this.cfg.maxLateTicks = Math.min(this.cfg.maxLateTicksAdaptive, Math.max(this.baseMaxLate, Math.ceil(worst) + WINDOW_MARGIN));
  }

  /** The tick this peer's simulation and view are at now, fractional: the timeline's tick less the time sync's lag (simLagTicks). */
  tickNow(now: number): number {
    return this.timelineTick(now) - this.simLagTicks;
  }

  /** The clock's offset to the timeline clock (ms; on the host, its frozen guess of the server's clock: 0 without one). */
  get clockOffsetMs(): number {
    return this.clock.offset;
  }
  /** Clock offset changes taken at once (over 250 ms: ClockSync), and PONGs left out for their round trip. */
  get clockSteps(): number {
    return this.clock.steps;
  }
  get clockRejected(): number {
    return this.clock.rejected;
  }

  /** Host-side counters (substitutions, invalid and stale inputs per seat), when hosting. */
  get hostStats() {
    return this.host?.stats ?? null;
  }

  // ------------------------------------------------------------------ network in

  receive(from: number, bytes: Uint8Array, now: number): void {
    let m: Msg;
    try {
      m = decode(bytes);
    } catch (e) {
      if (e instanceof VersionError) {
        this.stats.otherVersion++;
        if (!this.versionReported.has(from)) {
          this.versionReported.add(from);
          this.notices.push({ type: 'version', seat: from, version: e.version });
        }
        return;
      }
      if (e instanceof WireError) {
        this.stats.badPackets++;
        return;
      }
      throw e;
    }
    if (from < 0 || from >= this.match.seatCount || from === this.seat) {
      this.stats.badPackets++;
      return;
    }
    if (this.role === 'peer') this.receivePeer(from, m, now);
    else this.receiveHost(from, m, now);
  }

  private receivePeer(from: number, m: Msg, now: number) {
    switch (m.t) {
      case MSG_CANON:
        if (m.epoch < this.epoch) return;
        if (m.epoch > this.epoch) this.acceptHost(from, m.epoch, now);
        else if (from !== this.hostSeat) return;
        this.lastHeardHost = now;
        if (m.t === MSG_CANON) this.timeline = m.clock;
        {
          const before = this.log.last;
          this.onCanon(from, m.epoch, m.base, m.ticks);
          if (this.log.last > before) this.adaptWindow(now);
          const observer = this.observer;
          if (observer?.canonArrived && this.log.last > before) {
            const at = this.tickNow(now);
            for (let t = Math.max(before + 1, 0); t <= this.log.last; t++) observer.canonArrived(t, at - t);
          }
        }
        return;
      case MSG_HOST_CLAIM:
        if (this.claimWins(m.seat, m.epoch)) {
          this.acceptHost(m.seat, m.epoch, now);
          this.send(m.seat, { t: MSG_HELLO, seat: this.seat, epoch: this.epoch, next: this.log.next });
        }
        return;
      case MSG_SYNC_REQ:
        if (from === this.hostSeat)
          this.sendRange(from, m.from, Math.min(m.to, this.log.last), MSG_CANON_SYNC, 8);
        return;
      case MSG_VERDICT:
        if (m.epoch >= this.epoch) this.onVerdict(m.tick, m.votes);
        return;
      case MSG_PONG:
        if (from === this.hostSeat) {
          this.clock.addSample(m.t0, m.hostClock, now);
          this.lastHeardHost = now;
        }
        return;
      case MSG_HELLO:
        // Someone thinks we are the next host. If our host is silent too, claim; otherwise point them at it.
        // (With the lobby as the arbiter only the lobby makes a host.)
        if (this.cfg.hostArbiter === 'peers' && now - this.lastHeardHost > this.cfg.hostTimeoutMs / 2) {
          this.startGathering(now);
          this.gather!.hellos.set(m.seat, m.next);
        } else {
          this.send(from, { t: MSG_HOST_CLAIM, seat: this.hostSeat, epoch: this.epoch, next: this.log.next });
        }
        return;
      default:
        return; // INPUT / HASH / PING / CANON_SYNC are host-bound
    }
  }

  private receiveHost(from: number, m: Msg, now: number) {
    if ((m.t === MSG_INPUT || m.t === MSG_HELLO) && m.epoch > this.epoch) this.newerTermSeen(now);
    switch (m.t) {
      case MSG_INPUT: {
        if (m.seat !== from) {
          this.stats.badPackets++;
          return;
        }
        const l = this.touch(from, now);
        if (m.next > l.next) {
          l.next = m.next;
          l.lastAckMs = now;
        } else if (m.next < l.next) {
          // the peer holds less than its ack said: it dropped ticks of an older host (a host change; its HELLO said so, and an
          // INPUT sent before the drop overtook that HELLO), or a reordered INPUT. Its ack goes down: what it lacks is sent again
          // once the ack stays put for retransmitMs (a reordered INPUT's ack is raised again by the next one long before that)
          l.next = m.next;
        }
        if (this.gather) this.gather.hellos.set(from, m.next); // it follows us: as good as a HELLO
        this.seatLags.set(from, { lag: m.lag, at: now });
        this.maybeReturn(from);
        if (m.inputs.length) {
          const newest = m.first + m.inputs.length - 1;
          // the newest input's tick against the host's tick now: how late this seat's inputs come (its inputDelay ticks early on time)
          if (this.role === 'host') this.adaptLateWait(from, newest - this.currentTick(now));
          this.observer?.inputArrived?.(from, newest, newest - this.tickNow(now));
        }
        for (let i = 0; i < m.inputs.length; i++) {
          if (this.role === 'host') this.host!.submit(from, m.first + i, m.inputs[i]);
          else this.buffered.push({ seat: from, tick: m.first + i, input: m.inputs[i] });
        }
        return;
      }
      case MSG_HELLO: {
        if (m.seat !== from) {
          this.stats.badPackets++;
          return;
        }
        const l = this.touch(from, now);
        l.next = m.next;
        l.sentUpTo = m.next - 1;
        l.lastAckMs = now;
        this.maybeReturn(from);
        if (this.gather) this.gather.hellos.set(from, m.next);
        return;
      }
      case MSG_HASH:
        if (m.seat !== from) {
          this.stats.badPackets++;
          return;
        }
        this.touch(from, now);
        this.addVote(from, m.tick, m.hash, now);
        return;
      case MSG_PING:
        this.touch(from, now);
        this.send(from, { t: MSG_PONG, seq: m.seq, t0: m.t0, hostClock: this.hostClock(now) });
        return;
      case MSG_CANON_SYNC:
        for (const r of m.ticks) this.ingest(r, m.epoch);
        return;
      case MSG_HOST_CLAIM:
        if (this.claimWins(m.seat, m.epoch)) {
          this.acceptHost(m.seat, m.epoch, now);
          this.send(m.seat, { t: MSG_HELLO, seat: this.seat, epoch: this.epoch, next: this.log.next });
        }
        return;
      case MSG_CANON:
        if (m.epoch > this.epoch) {
          this.acceptHost(from, m.epoch, now);
          this.timeline = m.clock;
          this.onCanon(from, m.epoch, m.base, m.ticks);
        }
        return;
      default:
        return;
    }
  }

  // ------------------------------------------------------------------ periodic

  /** Run timers and produce outgoing datagrams. Call often (every frame or every few ms). */
  update(now: number): Outgoing[] {
    const frozen = now - this.lastUpdateMs > this.cfg.hostTimeoutMs;
    this.lastUpdateMs = now;
    if (frozen && this.cfg.hostArbiter === 'lobby') this.afterFreeze(now);
    if (this.role === 'peer') this.updatePeer(now);
    else if (this.role === 'gathering') this.updateGather(now);
    if (this.role === 'host') this.updateHost(now);
    const o = this.out;
    this.out = [];
    return o;
  }

  private updatePeer(now: number) {
    // Before tick 0 only PONGs come back from the host, so allow more silence there.
    const timeout = this.cfg.hostTimeoutMs * (this.currentTick(now) < 0 ? 3 : 1);
    if (now - this.lastHeardHost > timeout) {
      if (this.cfg.hostArbiter === 'lobby') {
        const inStartGrace = this.hostClock(now) - this.match.startMs < this.cfg.startGraceMs;
        if (
          !inStartGrace &&
          now >= this.graceUntil &&
          now - this.lastSilentNoticeMs >= this.cfg.hostTimeoutMs
        ) {
          this.lastSilentNoticeMs = now;
          const humans = this.humanSeats(this.log.kindsAfter(this.log.last));
          this.notices.push({
            type: 'host-silent',
            seat: this.hostSeat,
            epoch: this.epoch,
            humans,
            next: this.log.next,
          });
        }
      } else {
        this.migrate(now);
        if (this.role !== 'peer') return;
      }
    }
    const h = this.hostSeat;
    if (now - this.lastPingMs >= this.cfg.pingIntervalMs) {
      this.lastPingMs = now;
      this.send(h, { t: MSG_PING, seq: ++this.pingSeq, t0: now });
    }
    const top = this.lastScheduled;
    if (top > this.lastInputSentTop || now - this.lastInputSendMs >= 50) {
      const from = Math.max(this.log.next, top - this.cfg.inputRedundancy + 1);
      const inputs: PackedInput[] = [];
      for (let t = from; t <= top; t++) inputs.push(this.localInputs.get(t) ?? this.ownLastCanon());
      this.send(h, {
        t: MSG_INPUT,
        seat: this.seat,
        epoch: this.epoch,
        lag: this.simLagTicks,
        next: this.log.next,
        first: inputs.length ? from : this.log.next,
        inputs,
      });
      this.lastInputSendMs = now;
      this.lastInputSentTop = top;
    }
    for (const [tick, v] of this.myHashes) {
      if (this.verdictSeen.has(tick) || tick < this.lastHashTick - 20 * this.cfg.hashInterval) {
        this.myHashes.delete(tick);
        continue;
      }
      if (now - v.lastSentMs >= this.cfg.hashResendMs) {
        v.lastSentMs = now;
        this.send(h, { t: MSG_HASH, seat: this.seat, tick, hash: v.hash });
      }
    }
  }

  private updateHost(now: number) {
    const host = this.host!;
    if (this.hostCheckSince !== null) {
      // back from a freeze, unconfirmed: the lobby may have given the timeline to someone else meanwhile, so no new tick
      // until it answers (the peers still get what is canonical already)
      if (now - this.hostCheckSince < this.cfg.hostCheckTimeoutMs) {
        for (const [s, l] of this.links) this.sendCanonTo(s, l, now);
        return;
      }
      this.resumeAfterCheck(now);
    }
    const kinds = host.pendingKinds();
    for (const [s, l] of this.links) {
      const silent = now - l.lastHeardMs;
      host.setConnected(s, silent < CONNECTED_MS);
      if (kinds[s] === 'human' && silent > this.cfg.dropTimeoutMs) {
        host.queueEvent({ type: this.match.aiTakeover ? EV_AI_TAKEOVER : EV_PARK, seat: s });
      }
    }
    this.updateRate(now);
    const hostTick = this.currentTick(now);
    const lastBefore = this.log.last;
    if (hostTick >= 0) for (const rec of host.advance(hostTick)) this.confirmLocal(rec);
    // the host predicts past its newest canonical tick too (its own car, the peers' inputs not in yet): its window follows how far its
    // log trails its clock (the wait for the latest seat's input), as a peer's follows its canonical ticks' arrival. Held at the base
    // window, a host 200 ms from a peer stalled every few frames (its own car's input to screen 18 ticks at 400 ms).
    if (this.log.last > lastBefore) this.adaptWindow(now);
    for (const [s, l] of this.links) this.sendCanonTo(s, l, now);

    const iv = this.cfg.hashInterval;
    const ready = this.votes.ready(
      (tick) => this.voters(tick, now),
      (tick) => this.log.last >= tick + 2 * iv,
    );
    for (const tick of ready) {
      const v = this.votes.decide(tick);
      for (const [s, l] of this.links)
        if (now - l.lastHeardMs < this.cfg.dropTimeoutMs)
          this.send(s, { t: MSG_VERDICT, epoch: this.epoch, tick, votes: v });
      this.onVerdict(tick, v);
    }
  }

  /**
   * Host: the timeline clock's rate from the seats' lags (ProtocolConfig.minRate): the largest lag reported in the last LAG_FRESH_MS
   * (the host's own among them) past rateLagDeadband slows the clock by rateSlowdownPerTick a tick, eased by rateStep per rateUpdateMs.
   * A change re-anchors the clock at the tick of the moment (no jump); the CANONs carry it to the peers.
   */
  private updateRate(now: number) {
    const c = this.cfg;
    if (c.minRate >= 1 || now - this.lastRateUpdateMs < c.rateUpdateMs) return;
    this.lastRateUpdateMs = now;
    let lag = this.simLagTicks;
    for (const [seat, v] of this.seatLags) {
      if (now - v.at < LAG_FRESH_MS) lag = Math.max(lag, v.lag);
      else this.seatLags.delete(seat);
    }
    const target = Math.max(c.minRate, Math.min(1, 1 - c.rateSlowdownPerTick * Math.max(0, lag - c.rateLagDeadband)));
    const rate = this.timeline.rate;
    const next = Math.abs(target - rate) <= c.rateStep ? target : rate + Math.sign(target - rate) * c.rateStep;
    if (next === rate) return;
    this.timeline = { anchorClock: this.hostClock(now), anchorTick: this.timelineTick(now), rate: next };
    this.stats.rateChanges++;
    this.stats.minRateSet = Math.min(this.stats.minRateSet, next);
  }

  private updateGather(now: number) {
    const g = this.gather!;
    const kinds = this.log.kindsAfter(this.log.last);
    const expected = this.humanSeats(kinds).filter((s) => s !== this.seat && !this.failedHosts.has(s));
    if (now - g.lastClaimMs >= 200) {
      g.lastClaimMs = now;
      for (const s of expected)
        this.send(s, { t: MSG_HOST_CLAIM, seat: this.seat, epoch: this.epoch, next: this.log.next });
    }
    const allIn = expected.every((s) => g.hellos.has(s));
    if (!allIn && now - g.startMs < this.cfg.gatherTimeoutMs) return;
    // (the lobby's host stays the host even when nobody answered: the term is the lobby's, not ours to step back from)
    if (this.cfg.hostArbiter === 'peers' && g.hellos.size < 2 && expected.length > 0) {
      // Nobody answered: we are the one cut off. Step back and keep looking for the real host.
      this.epoch = g.prevEpoch;
      this.role = 'peer';
      this.gather = null;
      this.buffered = [];
      this.clock.rebase();
      this.failedHosts.clear();
      this.hostSeat =
        nextHostCandidate(this.match.migrationOrder, this.seat, kinds, new Set([this.seat])) ?? this.hostSeat;
      this.lastHeardHost = now;
      return;
    }
    let maxNext = this.log.next,
      maxSeat = -1;
    for (const [s, n] of g.hellos)
      if (n > maxNext) {
        maxNext = n;
        maxSeat = s;
      }
    // a peer holds more of the old host's timeline: fetch it. Below the lobby's resume point the gather waits for it however
    // long it takes (up to a hard cap: a reporter that died meanwhile); above it, as long as the gather budget allows
    const below = this.log.next < g.mustReach && now - g.startMs < 4 * this.cfg.gatherTimeoutMs;
    if (maxNext > this.log.next && (below || now - g.startMs < 3 * this.cfg.gatherTimeoutMs)) {
      if (now - g.lastSyncReqMs >= this.cfg.retransmitMs) {
        g.lastSyncReqMs = now;
        this.send(maxSeat, { t: MSG_SYNC_REQ, epoch: this.epoch, from: this.log.next, to: maxNext - 1 });
      }
      return;
    }
    if (below) return; // the reporter that holds those ticks has not answered yet
    this.becomeHost(now);
  }

  // ------------------------------------------------------------------ host migration

  private migrate(now: number) {
    this.stats.migrations++;
    this.failedHosts.add(this.hostSeat);
    const kinds = this.log.kindsAfter(this.log.last);
    let cand = nextHostCandidate(this.match.migrationOrder, this.hostSeat, kinds, this.failedHosts);
    if (cand === null) {
      this.failedHosts.clear();
      cand = nextHostCandidate(this.match.migrationOrder, this.hostSeat, kinds, new Set([this.hostSeat]));
    }
    if (cand === null) {
      this.lastHeardHost = now;
      return;
    }
    if (cand === this.seat) {
      this.startGathering(now);
      return;
    }
    this.hostSeat = cand;
    this.lastHeardHost = now;
    this.clock.rebase();
    this.send(cand, { t: MSG_HELLO, seat: this.seat, epoch: this.epoch, next: this.log.next });
  }

  /** A frozen tab is back ('lobby'): a host asks the lobby before its next tick; a peer gives its host a fresh timeout. */
  private afterFreeze(now: number) {
    if (this.role === 'host') {
      this.hostCheckSince = now;
      this.notices.push({ type: 'host-check', seat: this.seat, epoch: this.epoch });
    } else {
      this.lastHeardHost = Math.max(this.lastHeardHost, now);
    }
  }

  /**
   * A peer is on a newer term than this host's ('lobby'): the lobby gave the timeline to someone else, and this host has not heard
   * yet. It makes no new tick until the lobby answers the 'host-check' (as after a freeze), then follows the term it gets.
   */
  private newerTermSeen(now: number) {
    if (this.cfg.hostArbiter !== 'lobby' || this.role !== 'host' || this.hostCheckSince !== null) return;
    this.hostCheckSince = now;
    this.notices.push({ type: 'host-check', seat: this.seat, epoch: this.epoch });
  }

  /** The freeze was this tab's, not the peers': their silence during it does not count against them. */
  private resumeAfterCheck(now: number) {
    this.hostCheckSince = null;
    for (const l of this.links.values()) l.lastHeardMs = Math.max(l.lastHeardMs, now);
  }

  /** Give up the host or gathering role (someone else owns the timeline now). */
  private demote() {
    this.host = null;
    this.gather = null;
    this.links.clear();
    this.buffered = [];
    this.hostCheckSince = null;
    this.role = 'peer';
  }

  private startGathering(now: number, epoch = this.epoch + 1) {
    if (this.role !== 'peer') return;
    this.failedHosts.add(this.hostSeat);
    this.gather = {
      startMs: now,
      mustReach: 0,
      prevEpoch: this.epoch,
      hellos: new Map([[this.seat, this.log.next]]),
      lastClaimMs: -Infinity,
      lastSyncReqMs: -Infinity,
    };
    this.role = 'gathering';
    this.epoch = epoch;
    this.hostSeat = this.seat;
    this.clock.freeze(this.clock.offset);
    this.links.clear();
    for (const [t, v] of this.localInputs)
      if (t >= this.log.next) this.buffered.push({ seat: this.seat, tick: t, input: v });
    for (const [tick, v] of this.myHashes) this.votes.add(this.seat, tick, v.hash);
    this.myHashes.clear();
  }

  private becomeHost(now: number) {
    const g = this.gather!;
    this.gather = null;
    this.role = 'host';
    this.host = new HostTimeline(this.log, this.epoch, this.cfg);
    this.epochBase = this.log.next;
    const kinds = this.log.kindsAfter(this.log.last);
    this.host.queueEvent({ type: EV_HOST_CHANGE, seat: this.seat });
    for (const s of this.humanSeats(kinds)) {
      if (s === this.seat) continue;
      const heard = g.hellos.has(s);
      const next = g.hellos.get(s) ?? this.log.next;
      const l = this.links.get(s) ?? this.newLink(next, heard ? now : g.startMs);
      l.next = next;
      l.sentUpTo = next - 1;
      l.lastAckMs = now;
      if (!heard) l.lastHeardMs = Math.min(l.lastHeardMs, g.startMs);
      this.links.set(s, l);
      if (this.failedHosts.has(s) && !heard) {
        this.host.queueEvent({ type: this.match.aiTakeover ? EV_AI_TAKEOVER : EV_PARK, seat: s });
      }
    }
    for (const b of this.buffered) this.host.submit(b.seat, b.tick, b.input);
    this.buffered = [];
    this.failedHosts.clear();
    this.stats.hostChanges++;
    this.notices.push({ type: 'host-change', seat: this.seat, epoch: this.epoch, tick: this.log.next });
  }

  private claimWins(seat: number, epoch: number): boolean {
    if (seat === this.seat) return false;
    if (epoch > this.epoch) return true;
    if (epoch < this.epoch) return false;
    if (seat === this.hostSeat) return true;
    return outranks(this.match.migrationOrder, seat, this.hostSeat);
  }

  private acceptHost(seat: number, epoch: number, now: number) {
    const changed = seat !== this.hostSeat || epoch !== this.epoch || this.role !== 'peer';
    if (this.role !== 'peer') this.demote();
    this.hostSeat = seat;
    this.epoch = epoch;
    this.lastHeardHost = now;
    this.failedHosts.clear();
    if (changed) {
      this.clock.rebase();
      this.lastPingMs = -Infinity;
      this.stats.hostChanges++;
      this.notices.push({ type: 'host-change', seat, epoch, tick: this.log.next });
    }
  }

  // ------------------------------------------------------------------ helpers

  private onCanon(from: number, epoch: number, base: number, ticks: CanonTick[]) {
    const last = this.log.last;
    if (base <= last && (this.log.epochAt(last) ?? epoch) < epoch) {
      // We hold ticks from a timeline this host does not share (we were on the other side of a split).
      const before = this.log.next;
      const cut = this.log.truncateOlder(base, epoch);
      if (cut >= 0) {
        this.stats.truncatedTicks += before - cut;
        if (cut <= this.predictor.simTick) this.setRollback(cut);
        // the hashes of the dropped ticks were of a timeline that is gone: report them again once re-simulated
        for (const t of [...this.myHashes.keys()]) if (t >= cut) this.myHashes.delete(t);
        for (const t of [...this.verdictSeen]) if (t >= cut) this.verdictSeen.delete(t);
        if (this.lastHashTick >= cut) this.lastHashTick = cut - 1;
        this.send(from, { t: MSG_HELLO, seat: this.seat, epoch: this.epoch, next: this.log.next });
      }
    }
    for (const r of ticks) this.ingest(r, epoch);
  }

  private ingest(rec: CanonTick, epoch: number) {
    const { result, filled } = this.log.add(rec, epoch);
    if (result === 'conflict' && rec.tick <= this.predictor.simTick) this.setRollback(rec.tick);
    if (result === 'new') for (const f of filled) this.confirmLocal(f);
  }

  private confirmLocal(rec: CanonTick) {
    if (this.predictor.confirm(rec)) this.setRollback(rec.tick);
    if (this.role === 'peer' && this.cfg.adaptiveInputDelay) this.adaptInputDelay(rec);
  }

  /** The starting input delay (the floor of the adaptive one), and the adaptive delay's bookkeeping. */
  private readonly baseInputDelay: number;
  private readonly baseMaxLate: number;
  private late = { recent: [] as number[], since: 0, settledFrom: 0 };
  private rttFloor = 0;

  /**
   * Adaptive input delay: a canonical tick that substituted this peer's input means it reached the host after the host's deadline.
   * Ticks scheduled before the last change (below settledFrom) do not count: they were sent with the old delay.
   */
  private adaptInputDelay(rec: CanonTick) {
    // the floor: half the round trip to the host, so an input reaches it before its tick (not within the host's grace after it, which
    // holds that tick back for everyone)
    const rtt = this.clock.rtt;
    if (this.cfg.inputDelayRttFloor && this.clock.synced && Number.isFinite(rtt)) {
      const floor = Math.min(
        this.cfg.maxInputDelay,
        Math.max(this.baseInputDelay, Math.ceil(rtt / 2 / TICK_MS)),
      );
      this.rttFloor = floor;
      if (floor > this.cfg.inputDelay) {
        this.changeInputDelay(floor - this.cfg.inputDelay, rec.tick);
        return;
      }
    }
    const L = this.late;
    if (rec.tick < L.settledFrom) return;
    if (rec.substituted & (1 << this.seat)) {
      L.recent.push(rec.tick);
      while (L.recent.length && L.recent[0] <= rec.tick - LATE_WINDOW) L.recent.shift();
      L.since = rec.tick;
      if (L.recent.length >= LATE_RAISE && this.cfg.inputDelay < this.cfg.maxInputDelay)
        this.changeInputDelay(+1, rec.tick);
    } else if (
      rec.tick - L.since >= ON_TIME_TICKS &&
      this.cfg.inputDelay > Math.max(this.baseInputDelay, this.rttFloor)
    ) {
      this.changeInputDelay(-1, rec.tick);
    }
  }

  private changeInputDelay(by: number, tick: number) {
    this.cfg.inputDelay = Math.min(this.cfg.maxInputDelay, Math.max(0, this.cfg.inputDelay + by));
    this.stats.inputDelayChanges++;
    // what is scheduled already went out with the old delay: count from the first tick the new delay schedules
    this.late = { recent: [], since: tick, settledFrom: Math.max(this.lastScheduled + 1, tick + 1) };
  }

  private setRollback(t: number) {
    if (this.rollback === null || t < this.rollback) this.rollback = t;
  }

  private ownLastCanon(): PackedInput {
    const r = this.log.get(this.log.last);
    return r ? r.inputs[this.seat] : 0;
  }

  private humanSeats(kinds = this.match.seatKinds): number[] {
    const out: number[] = [];
    kinds.forEach((k, s) => {
      if (k === 'human') out.push(s);
    });
    return out;
  }

  private newLink(next: number, now: number): Link {
    return { next, sentUpTo: next - 1, lastAckMs: now, lastHeardMs: now, lastRetxMs: -Infinity };
  }

  private touch(seat: number, now: number): Link {
    let l = this.links.get(seat);
    if (!l) {
      l = this.newLink(this.log.next, now);
      this.links.set(seat, l);
    }
    l.lastHeardMs = now;
    if (this.host) this.host.setConnected(seat, true);
    return l;
  }

  /** A seat we dropped is talking again: give it its car back (reconnect, plans/online.md). */
  private maybeReturn(seat: number) {
    const host = this.host;
    if (!host) return;
    if (host.cancelEvent(EV_AI_TAKEOVER, seat) || host.cancelEvent(EV_PARK, seat)) return;
    const k = host.pendingKinds()[seat];
    if (k === 'ai' || k === 'parked') host.queueEvent({ type: EV_HUMAN_RETURN, seat });
  }

  private voters(tick: number, now: number): number[] {
    const kinds = this.log.kindsAfter(tick);
    return this.humanSeats(kinds).filter((s) => {
      if (s === this.seat) return true;
      const l = this.links.get(s);
      return !!l && now - l.lastHeardMs < this.cfg.hostTimeoutMs;
    });
  }

  private addVote(seat: number, tick: number, hash: bigint, _now: number) {
    const done = this.votes.decidedVotes(tick);
    if (done) {
      if (seat !== this.seat) this.send(seat, { t: MSG_VERDICT, epoch: this.epoch, tick, votes: done });
      return;
    }
    this.votes.add(seat, tick, hash);
  }

  private onVerdict(tick: number, votes: Vote[]) {
    if (this.verdictSeen.has(tick)) return;
    this.verdictSeen.add(tick);
    if (this.verdictSeen.size > 256)
      this.verdictSeen.delete(this.verdictSeen.values().next().value as number);
    this.myHashes.delete(tick);
    this.stats.verdicts++;
    const tally = tallyVotes(votes, this.match.migrationOrder);
    this.notices.push({ type: 'verdict', tick, tally });
    if (tally.minority.length) {
      const self = tally.minority.includes(this.seat);
      if (self) this.stats.desyncsSelf++;
      this.notices.push({ type: 'desync', tick, minority: tally.minority, self });
    }
  }

  private sendCanonTo(s: number, l: Link, now: number) {
    if (now - l.lastHeardMs > 3 * this.cfg.dropTimeoutMs) return; // long gone; a HELLO brings it back
    const last = this.log.last;
    const per = this.cfg.canonPerPacket;
    // the peer's ack has not moved for retransmitMs although it lacks ticks already sent: send again from its ack. This runs
    // whether or not this update also has fresh ticks (a busy host finalises new ticks at every frame, and a gap behind them
    // would otherwise never be sent again)
    if (
      l.next <= Math.min(last, l.sentUpTo) &&
      now - l.lastAckMs > this.cfg.retransmitMs &&
      now - l.lastRetxMs > this.cfg.retransmitMs
    ) {
      this.sendRange(s, l.next, Math.min(last, l.next + 2 * per - 1), MSG_CANON, 2);
      l.lastRetxMs = now;
    }
    if (last > l.sentUpTo) {
      const from = Math.max(l.next, l.sentUpTo + 1 - this.cfg.canonRedundancy, 0);
      const end = Math.min(last, from + 4 * per - 1);
      this.sendRange(s, from, end, MSG_CANON, 4);
      l.sentUpTo = end;
    }
  }

  private sendRange(
    to: number,
    from: number,
    end: number,
    t: typeof MSG_CANON | typeof MSG_CANON_SYNC,
    maxPackets: number,
  ) {
    const per = this.cfg.canonPerPacket;
    for (let a = from, k = 0; a <= end && k < maxPackets; a += per, k++) {
      const ticks = this.log.slice(a, Math.min(end, a + per - 1));
      if (ticks.length === 0) return;
      this.send(to, { t, epoch: this.epoch, base: this.epochBase, clock: this.timeline, seatCount: this.match.seatCount, ticks });
    }
  }

  private send(to: number, m: Msg) {
    if (to === this.seat || to < 0) return;
    this.out.push({ to, bytes: encode(m) });
  }
}

export type { TimelineEvent };
