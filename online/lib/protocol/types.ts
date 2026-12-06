/**
 * Core types and constants of the peer protocol.
 *
 * Everything in lib/protocol is pure TypeScript with no Node, DOM or WebRTC dependency: time is passed in
 * as numbers, messages go in and out as Uint8Array, addresses are seat numbers. The web host maps seats to
 * RTCDataChannels; the game (C compiled to Wasm) can call the same logic through a thin binding, or the
 * logic can be ported to C one module at a time (the wire format is fixed below).
 */

/**
 * Wire protocol version. Byte 0 of every message. A peer drops messages of any other version (and says so: notice 'version'), and the
 * lobby turns away a page of another version (online/lib/server/router.ts: "please reload").
 * 2: the timeline clock's rate (CANON carries it, INPUT the sender's simulation lag: TimelineClock).
 * 3: spectators (lib/protocol/spectate.ts): WATCH and SNAPSHOT on a spectator's link, CANON streamed to it.
 */
export const PROTOCOL_VERSION = 3;
/** The HTTP header a page's lobby requests carry its protocol version in (none: a page from before version 2). */
export const PROTOCOL_HEADER = 'x-rush-protocol';

/** The net input frame is the game's 60 Hz sim tick. */
export const TICK_HZ = 60;
export const TICK_MS = 1000 / TICK_HZ;

/** Owner decision: 16 seats per room. Masks over seats are u16. */
export const MAX_SEATS = 16;

/** One PadState: 19 button bits plus stick x / y. */
export const BUTTON_BITS = 19;
export const BUTTON_MASK = (1 << BUTTON_BITS) - 1;
/** Stick range the host accepts. The N64 stick physically reaches about +-85; anything past this is forged. */
export const STICK_LIMIT = 90;
/** Bytes per input on the wire: buttons u24 big-endian, x s8, y s8. */
export const INPUT_BYTES = 5;

/**
 * A packed input: buttons * 65536 + (x & 0xFF) * 256 + (y & 0xFF). Fits easily in a double (43 bits), so it
 * compares with === and lives in plain arrays. 0 is the neutral input (no buttons, stick centred).
 */
export type PackedInput = number;
export const NEUTRAL_INPUT: PackedInput = 0;

export type SeatKind = 'human' | 'ai' | 'parked' | 'empty';

/** Timeline events. They are part of the canonical log and apply at the START of their tick on every peer. */
export const EV_AI_TAKEOVER = 1; // seat: human -> drone (race / circuit, plans/online.md)
export const EV_HUMAN_RETURN = 2; // seat: drone or parked -> human (reconnect)
export const EV_PARK = 3; // seat: human -> parked, neutral input (battle / stunt drop; owner Q6 still open)
export const EV_HOST_CHANGE = 4; // seat: the new timeline host (informational; makes migrations visible in the log)
export type EventType =
  typeof EV_AI_TAKEOVER | typeof EV_HUMAN_RETURN | typeof EV_PARK | typeof EV_HOST_CHANGE;

export interface TimelineEvent {
  type: EventType;
  seat: number;
}

/** One finalised tick of the canonical input timeline. */
export interface CanonTick {
  tick: number;
  /** Seat-indexed inputs. Seats that are not human at this tick carry NEUTRAL_INPUT. */
  inputs: PackedInput[];
  /** Bit s set: seat s's input was not received in time and the host repeated its last input. */
  substituted: number;
  events: TimelineEvent[];
}

/**
 * The timeline clock: the timeline's tick at the host's clock h (ms) is anchorTick + (h - anchorClock) * rate / TICK_MS. The host owns
 * it and sends it with every CANON; it starts at (startMs, 0, 1). The host slows the rate a little while a peer's simulation runs
 * behind the clock (ProtocolConfig.matchRate), so that peer keeps up instead of lagging; each change re-anchors at the tick of the
 * moment, so the tick never jumps. A new host keeps the clock it last had.
 */
export interface TimelineClock {
  anchorClock: number;
  anchorTick: number;
  rate: number;
}

/** Tunables. Defaults follow plans/online.md (input delay 2 ticks, rollback window ~10 ticks). */
export interface ProtocolConfig {
  /** Local input sampled at tick L is scheduled for tick L + inputDelay. */
  inputDelay: number;
  /**
   * A peer schedules its inputs at least half its round trip to the host ahead, and when they keep reaching the host too late anyway
   * (the canonical ticks mark its seat substituted: a slow machine sends them late) it raises its input delay further, up to
   * maxInputDelay, lowering it again after a long run on time (never below the starting inputDelay or the round trip). Off: a fixed delay.
   * A late input is replaced by the host's "repeat last", so the peer's own car is then corrected back by a rollback.
   */
  adaptiveInputDelay: boolean;
  maxInputDelay: number;
  /**
   * With adaptiveInputDelay: the delay is at least half the round trip to the host (true), or only what the host's substitutions ask
   * for (false: the input goes at once and reaches the host within its wait for a late seat, maxLateTicksAdaptive; the other peers
   * predict it and correct by rollback, and the local car answers its pad sooner at any round trip).
   */
  inputDelayRttFloor: boolean;
  /** The host waits until its own tick reaches T + maxLateTicks for missing inputs, then repeats last. */
  maxLateTicks: number;
  /** A peer never predicts more than this many ticks past its last canonical tick (it stalls instead). */
  rollbackWindow: number;
  /**
   * Adaptive rollback window: a peer predicts as far past the newest canonical tick as the canonical ticks have recently been
   * arriving behind its clock (the largest lag of the last ADAPT_SAMPLES arrivals, plus a margin), between rollbackWindow and
   * maxRollbackWindow, so a high round trip deepens the rollbacks instead of holding the local car. The host waits for a late seat's
   * input up to as long as that seat's recent inputs have been arriving late (between maxLateTicks and maxLateTicksAdaptive) before it
   * repeats the seat's last input. Off: both fixed. Prediction depth and the host's wait change no simulation: determinism holds.
   */
  adaptiveWindow: boolean;
  maxRollbackWindow: number;
  maxLateTicksAdaptive: number;
  /** Hash every N ticks (plans/online.md: 30). */
  hashInterval: number;
  /** Peer -> host: resend this many most recent unconfirmed inputs in each packet. */
  inputRedundancy: number;
  /** Host -> peer: resend this many already-sent ticks in each fresh packet (loss cover). */
  canonRedundancy: number;
  /** Max ticks in one CANON packet (keeps a 16-seat packet under ~1100 bytes). */
  canonPerPacket: number;
  /** Host -> peer: if a peer's ack stalls this long, resend from its ack. */
  retransmitMs: number;
  /** Peer: nothing from the host for this long means the host is gone; start migration. */
  hostTimeoutMs: number;
  /** Host: no input from a seat for this long means the seat dropped (AI takeover / park). */
  dropTimeoutMs: number;
  /** New host: how long to wait for the other peers' HELLOs before resuming the timeline. */
  gatherTimeoutMs: number;
  /**
   * Who decides a host change. 'peers': the peers themselves (the next seat in the migration order claims the host
   * role over a full mesh, plans/online.md). 'lobby': the lobby's host term (lib/protocol/host-term.ts): a peer
   * reports a silent host (notice 'host-silent') and the app passes the lobby's answer in (NetSession.lobbyHost); for
   * a star, where peers have no links to each other.
   */
  hostArbiter: 'peers' | 'lobby';
  /** 'lobby': after a host change, how long the links to the new host may take to come up before it counts as silent. */
  relinkGraceMs: number;
  /**
   * 'lobby': for this long after tick 0 a peer does not report its host silent. The race's first frames are the heaviest of the match
   * (texture uploads, the model trees, shader builds): a host whose first frame takes longer than hostTimeoutMs is not gone.
   */
  startGraceMs: number;
  /** 'lobby': a host that was frozen asks the lobby (notice 'host-check'); it resumes on its own after this long without an answer. */
  hostCheckTimeoutMs: number;
  pingIntervalMs: number;
  /** Peer: resend an unanswered HASH vote at this interval. */
  hashResendMs: number;
  /**
   * Host: the match runs at most this much slower than real time while a seat's simulation lags behind the clock (each seat's lag:
   * NetSession.simLagTicks, on its INPUTs; the host's own counts too): 1 - rateSlowdownPerTick per tick of the largest lag past
   * rateLagDeadband, eased by rateStep per rateUpdateMs, down to minRate. 1: the clock never slows.
   */
  minRate: number;
  rateSlowdownPerTick: number;
  rateLagDeadband: number;
  rateStep: number;
  rateUpdateMs: number;
}

export const DEFAULT_CONFIG: ProtocolConfig = {
  inputDelay: 2,
  adaptiveInputDelay: false,
  maxInputDelay: 8,
  inputDelayRttFloor: true,
  maxLateTicks: 5,
  rollbackWindow: 10,
  adaptiveWindow: false,
  maxRollbackWindow: 40,
  maxLateTicksAdaptive: 24,
  hashInterval: 30,
  inputRedundancy: 8,
  canonRedundancy: 3,
  canonPerPacket: 12,
  retransmitMs: 120,
  hostTimeoutMs: 750,
  dropTimeoutMs: 2000,
  gatherTimeoutMs: 1000,
  hostArbiter: 'peers',
  relinkGraceMs: 8000,
  startGraceMs: 0,
  hostCheckTimeoutMs: 5000,
  pingIntervalMs: 250,
  hashResendMs: 150,
  minRate: 1,
  rateSlowdownPerTick: 0.01,
  rateLagDeadband: 1,
  rateStep: 0.005,
  rateUpdateMs: 250,
};

/** The part of the server's match request the protocol needs (see lib/server/rooms.ts MatchRequest). */
export interface MatchInfo {
  matchId: string;
  seatCount: number;
  /** Seat kinds at tick 0. */
  seatKinds: SeatKind[];
  /** The seat whose browser owns the timeline at tick 0. */
  hostSeat: number;
  /** Fixed host-migration order: every human seat, starting with the host. */
  migrationOrder: number[];
  /** Race / circuit: a dropped human becomes a drone. Battle / stunt: the car parks. */
  aiTakeover: boolean;
  /** Tick 0 starts at this time on the timeline host's clock (ms). */
  startMs: number;
}

export function packInput(buttons: number, x: number, y: number): PackedInput {
  return (buttons & 0xffffff) * 65536 + (x & 0xff) * 256 + (y & 0xff);
}

export function unpackInput(p: PackedInput): { buttons: number; x: number; y: number } {
  const buttons = Math.floor(p / 65536);
  const xb = Math.floor(p / 256) & 0xff;
  const yb = p & 0xff;
  return { buttons, x: xb >= 128 ? xb - 256 : xb, y: yb >= 128 ? yb - 256 : yb };
}

/** Host-side anti-cheat range check: unknown button bits or an impossible stick. */
export function isValidInput(p: PackedInput): boolean {
  if (!Number.isInteger(p) || p < 0 || p >= 2 ** 40) return false;
  const { buttons, x, y } = unpackInput(p);
  return (buttons & ~BUTTON_MASK) === 0 && Math.abs(x) <= STICK_LIMIT && Math.abs(y) <= STICK_LIMIT;
}
