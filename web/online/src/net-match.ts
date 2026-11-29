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
import type { PackedInput, ProtocolConfig } from '../../../online/lib/protocol/types.js';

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
   * simulatedTick becomes tick - 1 or less, and NetMatch simulates the ticks between again.
   */
  rollbackTo(tick: number): void;
  /** The 64-bit state hash after `tick` (a tick the game simulated and still holds). */
  stateHash(tick: number): bigint;
  /** Throw the state away and start again from the match start (desync re-sync). */
  resetToStart(): void;
  /** Whether the game holds the hash after `tick` now (absent: always). A due hash it does not hold is asked again later. */
  hasStateHash?(tick: number): boolean;
}

export interface DatagramSender {
  send(seat: number, bytes: Uint8Array): boolean | void;
}

export interface NetMatchOptions {
  /** The lobby's match request (its inputDelay, when present, becomes the session's). */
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
   * A step that reaches the session's target (the step whose last ticks the page shows, and so builds a frame for) simulates at
   * most this many ticks (default: no limit). One that needs more stops two ticks short of the target, and the next step
   * simulates those last two (and the ticks the clock added) with the frame: the re-simulation of a rollback and the frame's
   * build fall in different host frames.
   */
  maxTicksWithFrame?: number;
}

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
  /** The last tick the current (or last) step simulates to. */
  stepEnd = -1;
  /** Whether that is the session's target (not stopped short by maxTicksPerStep or maxTicksWithFrame). */
  stepReachesTarget = true;
  /** Due hashes the game did not hold at the time (asked again at the next step). */
  hashesNotHeld = 0;

  constructor(opts: NetMatchOptions) {
    this.game = opts.game;
    this.transport = opts.transport;
    this.maxTicksPerStep = opts.maxTicksPerStep ?? Infinity;
    this.maxTicksWithFrame = opts.maxTicksWithFrame ?? Infinity;
    this.session = new NetSession({
      match: matchInfoFromRequest(opts.request, opts.serverOffsetMs ?? 0),
      seat: opts.seat,
      now: opts.now,
      config: { inputDelay: opts.request.inputDelay ?? 2, ...opts.config },
    });
  }

  /** A datagram from `seat` arrived. */
  receive(seat: number, bytes: Uint8Array, now: number): void {
    this.session.receive(seat, bytes, now);
  }

  /**
   * One host frame. At most maxTicksPerStep ticks are simulated, the re-simulated ones of a rollback included: a rollback deeper
   * than that is spread over several frames (the ticks between the restored state and the rollback's tick are canonical, so
   * inputsFor gives their canonical records), and so is a catch-up.
   */
  step(now: number): StepResult {
    const s = this.session;
    s.setLocalInput(this.game.readLocalPad(), now);
    for (const pkt of s.update(now)) this.transport.send(pkt.to, pkt.bytes);
    const rollback = s.takeRollback();
    if (rollback !== null && rollback <= this.game.simulatedTick) this.game.rollbackTo(rollback);
    let simulated = 0;
    const from = this.game.simulatedTick;
    const sessionTarget = s.targetTick(now);
    let target = Math.min(sessionTarget, from + this.maxTicksPerStep);
    if (target === sessionTarget && target - from > this.maxTicksWithFrame) target = sessionTarget - 2;
    this.stepEnd = Math.max(from, target);
    this.stepReachesTarget = target === sessionTarget;
    for (let t = from + 1; t <= target; t++) {
      this.game.advance(s.inputsFor(t));
      simulated++;
    }
    for (const t of s.hashDue()) {
      if (this.game.hasStateHash && !this.game.hasStateHash(t)) {
        this.hashesNotHeld++;
        break; // in tick order: the later ones wait too
      }
      s.submitHash(t, this.game.stateHash(t), now);
    }
    const notices = s.drainNotices();
    for (const n of notices) {
      if (n.type === 'desync' && n.self) {
        this.game.resetToStart();
        s.resetSim();
        this.resyncs++;
      }
    }
    return { simulated, rollback, notices };
  }
}
