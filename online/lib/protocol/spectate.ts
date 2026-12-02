/**
 * Spectators: a room member who joined while its race runs watches that race (web/online spectator). Every peer of a match runs the same
 * simulation from the canonical inputs; a spectator runs it too, from a snapshot of the state after a canonical tick and then from the
 * canonical ticks after it, and never sends an input or a hash: the match, its timeline and its hash votes are the racers' alone.
 *
 * The spectator's link to the timeline host is a link of its own (not a seat's): reliable and ordered, since a snapshot is large and a
 * spectator is not in a hurry (it plays the race a little behind the newest canonical tick). Link ids are SPECTATOR_LINK_BASE and up, so
 * they never meet a seat number.
 *
 *   spectator -> host  WATCH {next}          next 0: no state yet (a snapshot, then the ticks after it); else the ticks from next on
 *   host -> spectator  SNAPSHOT {tick, ...}  the snapshot image of the state after canonical tick `tick`, in pieces, in order
 *   host -> spectator  CANON                 the canonical ticks from the snapshot's tick + 1 (or `next`) on, as they become canonical
 *
 * A new host (a host change) takes over the spectators the same way: the spectator's WATCH to it says where it is. The snapshot image is
 * the app's (the game's memory, compressed: web/online spectate-snapshot.ts); this module only carries it.
 *
 * SpectatorFeed is the host's side, SpectatorStream the spectator's, PlaybackClock the spectator's pace. Time is a number passed in; no
 * DOM, no WebRTC.
 */
import type { CanonLog, TickInputs } from './timeline.js';
import { TICK_MS, type CanonTick, type TimelineClock } from './types.js';
import { MSG_CANON, MSG_SNAPSHOT, MSG_WATCH, WireError, VersionError, decode, encode } from './wire.js';

/** Spectators' link ids start here (a seat is below MAX_SEATS). */
export const SPECTATOR_LINK_BASE = 64;

export function isSpectatorLink(id: number): boolean {
  return id >= SPECTATOR_LINK_BASE;
}

/** A snapshot image the app made: the state after canonical tick `tick`, as bytes. */
export interface SnapshotImage {
  tick: number;
  bytes: Uint8Array;
}

export interface SpectatorFeedOptions {
  /** Bytes of the snapshot per SNAPSHOT message. */
  pieceBytes?: number;
  /** Bytes of the snapshot sent to one spectator per update (the rest at the next ones). */
  snapshotBytesPerUpdate?: number;
  /** Canonical ticks per CANON message (at most 255), and per update to one spectator. */
  ticksPerMessage?: number;
  ticksPerUpdate?: number;
}

interface Watcher {
  /** The next canonical tick to send; -1 while it waits for a snapshot. */
  next: number;
  /** The snapshot being sent, and how much of it is out. */
  image: SnapshotImage | null;
  sent: number;
  since: number;
}

export interface SpectatorFeedStats {
  /** WATCH messages taken, snapshots asked for, snapshots sent in full, snapshot bytes and canonical ticks sent. */
  watches: number;
  snapshotsAsked: number;
  snapshotsSent: number;
  snapshotBytesSent: number;
  ticksSent: number;
  badPackets: number;
}

/**
 * The timeline host's side: each spectator's link, the snapshot it waits for and the canonical ticks it has been sent. The app makes the
 * snapshot when `snapshotWanted` says so (it is the game's state, which takes a moment to pack) and hands it in with `provideSnapshot`;
 * every spectator then waiting gets that one. `update` sends what each spectator lacks, a bounded amount per call.
 */
export class SpectatorFeed {
  private readonly watchers = new Map<number, Watcher>();
  private readonly pieceBytes: number;
  private readonly snapshotBytesPerUpdate: number;
  private readonly ticksPerMessage: number;
  private readonly ticksPerUpdate: number;
  readonly stats: SpectatorFeedStats = {
    watches: 0,
    snapshotsAsked: 0,
    snapshotsSent: 0,
    snapshotBytesSent: 0,
    ticksSent: 0,
    badPackets: 0,
  };

  constructor(opts: SpectatorFeedOptions = {}) {
    this.pieceBytes = opts.pieceBytes ?? 60 * 1024;
    this.snapshotBytesPerUpdate = opts.snapshotBytesPerUpdate ?? 512 * 1024;
    this.ticksPerMessage = Math.min(255, opts.ticksPerMessage ?? 60);
    this.ticksPerUpdate = opts.ticksPerUpdate ?? 240;
  }

  /** A message on spectator link `link`. */
  receive(link: number, bytes: Uint8Array, now: number): void {
    let m;
    try {
      m = decode(bytes);
    } catch (e) {
      if (e instanceof WireError || e instanceof VersionError) {
        this.stats.badPackets++;
        return;
      }
      throw e;
    }
    if (m.t !== MSG_WATCH) {
      this.stats.badPackets++;
      return;
    }
    this.stats.watches++;
    if (m.next === 0) this.stats.snapshotsAsked++;
    this.watchers.set(link, { next: m.next === 0 ? -1 : m.next, image: null, sent: 0, since: now });
  }

  /** The link closed: forget it (a new link brings a new WATCH). */
  drop(link: number): void {
    this.watchers.delete(link);
  }

  /** The spectators' links. */
  get links(): number[] {
    return [...this.watchers.keys()];
  }

  /** Some spectator waits for a snapshot nobody has handed in yet. */
  get snapshotWanted(): boolean {
    for (const w of this.watchers.values()) if (w.next < 0 && !w.image) return true;
    return false;
  }

  /** The snapshot of the state after a canonical tick: every spectator waiting for one gets it, then the ticks after it. */
  provideSnapshot(image: SnapshotImage): void {
    for (const w of this.watchers.values())
      if (w.next < 0 && !w.image) {
        w.image = image;
        w.sent = 0;
      }
  }

  /**
   * What each spectator lacks: the rest of its snapshot, then the canonical ticks the log holds from its next on. `clock`, `epoch` and
   * `base` go with the ticks as in a CANON to a racer (the spectator takes the epoch only for its log).
   */
  update(
    log: CanonLog,
    epoch: number,
    base: number,
    clock: TimelineClock,
  ): { to: number; bytes: Uint8Array }[] {
    const out: { to: number; bytes: Uint8Array }[] = [];
    for (const [link, w] of this.watchers) {
      if (w.image) {
        const img = w.image;
        let budget = this.snapshotBytesPerUpdate;
        while (w.sent < img.bytes.length && budget > 0) {
          const n = Math.min(this.pieceBytes, img.bytes.length - w.sent, budget);
          out.push({
            to: link,
            bytes: encode({
              t: MSG_SNAPSHOT,
              tick: img.tick,
              total: img.bytes.length,
              offset: w.sent,
              bytes: img.bytes.subarray(w.sent, w.sent + n),
            }),
          });
          w.sent += n;
          budget -= n;
          this.stats.snapshotBytesSent += n;
        }
        if (w.sent < img.bytes.length) continue;
        w.image = null;
        w.next = img.tick + 1;
        this.stats.snapshotsSent++;
      }
      if (w.next < 0) continue;
      const end = Math.min(log.last, w.next + this.ticksPerUpdate - 1);
      for (let from = w.next; from <= end; from += this.ticksPerMessage) {
        const ticks = log.slice(from, Math.min(end, from + this.ticksPerMessage - 1));
        if (!ticks.length) break;
        out.push({
          to: link,
          bytes: encode({ t: MSG_CANON, epoch, base, clock, seatCount: log.seatCount, ticks }),
        });
        this.stats.ticksSent += ticks.length;
        w.next = ticks[ticks.length - 1].tick + 1;
      }
    }
    return out;
  }
}

export interface SpectatorStreamStats {
  snapshotBytes: number;
  /** When the snapshot's first and last pieces came (the caller's clock), null until then. */
  snapshotFirstAt: number | null;
  snapshotDoneAt: number | null;
  ticksReceived: number;
  /** Canonical ticks that came again with other inputs than the ones held (a host change across a split): the spectator starts again. */
  conflicts: number;
  badPackets: number;
}

/**
 * The spectator's side: the snapshot's pieces put together, then the canonical ticks from its tick + 1 on, in order. The caller simulates
 * a tick only once `has(t)` (no prediction, no rollback).
 */
export class SpectatorStream {
  private pieces: Uint8Array | null = null;
  private got = 0;
  private snapTick = -1;
  /** The snapshot once it is whole: the state after its tick. */
  snapshot: SnapshotImage | null = null;
  private readonly ticks = new Map<number, CanonTick>();
  private newestTick = -1;
  /** The epoch and timeline clock of the newest CANON (the timeline host's). */
  epoch = 0;
  clock: TimelineClock | null = null;
  /** A canonical tick that conflicts with one already simulated: the caller asks for a new snapshot (restart). */
  restartNeeded = false;
  readonly stats: SpectatorStreamStats = {
    snapshotBytes: 0,
    snapshotFirstAt: null,
    snapshotDoneAt: null,
    ticksReceived: 0,
    conflicts: 0,
    badPackets: 0,
  };

  /** The WATCH message for the current host: from the tick after the newest held on (0 before any state). */
  watchMessage(): Uint8Array {
    const next = this.snapshot && !this.restartNeeded ? this.newestTick + 1 : 0;
    return encode({ t: MSG_WATCH, next });
  }

  /** The tick the stream starts after (the snapshot's), -1 before one. */
  get startTick(): number {
    return this.snapshot ? this.snapshot.tick : -1;
  }

  /** The newest canonical tick held (contiguous from the snapshot's tick + 1), or the snapshot's tick. */
  get newest(): number {
    return this.newestTick;
  }

  /** A message from the host; `simulated` is the newest tick the caller has simulated (a conflict at or below it needs a restart). */
  receive(bytes: Uint8Array, now: number, simulated: number): void {
    let m;
    try {
      m = decode(bytes);
    } catch (e) {
      if (e instanceof WireError || e instanceof VersionError) {
        this.stats.badPackets++;
        return;
      }
      throw e;
    }
    if (m.t === MSG_SNAPSHOT) {
      if (this.snapshot && !this.restartNeeded) return; // one snapshot a watch (a resent one from a new host is not needed)
      if (m.offset === 0) {
        this.pieces = new Uint8Array(m.total);
        this.got = 0;
        this.snapTick = m.tick;
        this.stats.snapshotFirstAt = now;
      }
      if (
        !this.pieces ||
        m.tick !== this.snapTick ||
        m.offset !== this.got ||
        m.total !== this.pieces.length
      ) {
        this.stats.badPackets++;
        return;
      }
      this.pieces.set(m.bytes, m.offset);
      this.got += m.bytes.length;
      this.stats.snapshotBytes = this.got;
      if (this.got === this.pieces.length) {
        this.snapshot = { tick: this.snapTick, bytes: this.pieces };
        this.pieces = null;
        this.stats.snapshotDoneAt = now;
        this.ticks.clear();
        this.newestTick = this.snapTick;
        this.restartNeeded = false;
      }
      return;
    }
    if (m.t !== MSG_CANON) {
      this.stats.badPackets++;
      return;
    }
    this.epoch = m.epoch;
    this.clock = m.clock;
    if (!this.snapshot) return;
    for (const t of m.ticks) {
      if (t.tick <= this.snapshot.tick) continue;
      const held = this.ticks.get(t.tick);
      if (held) {
        if (!sameRecord(held, t)) {
          this.stats.conflicts++;
          if (t.tick <= simulated) this.restartNeeded = true;
          else this.ticks.set(t.tick, t);
        }
        continue;
      }
      if (t.tick !== this.newestTick + 1) continue; // a reliable, ordered link: a gap is a new host's resend from elsewhere
      this.ticks.set(t.tick, t);
      this.newestTick = t.tick;
      this.stats.ticksReceived++;
    }
  }

  has(tick: number): boolean {
    return this.ticks.has(tick);
  }

  /** The canonical inputs of `tick` (held: has(tick)). */
  inputsFor(tick: number): TickInputs {
    const t = this.ticks.get(tick);
    if (!t) throw new Error(`spectator: tick ${tick} is not held`);
    return { tick, inputs: t.inputs, events: t.events, canonical: true };
  }

  /** The ticks up to `tick` are simulated: their records are not needed again (a restart takes a new snapshot). */
  forgetThrough(tick: number): void {
    for (const t of this.ticks.keys()) if (t <= tick) this.ticks.delete(t);
  }

  /** Start again from a new snapshot (a conflict, or the state could not be adopted). */
  restart(): void {
    this.snapshot = null;
    this.pieces = null;
    this.got = 0;
    this.ticks.clear();
    this.newestTick = -1;
    this.restartNeeded = true;
  }
}

function sameRecord(a: CanonTick, b: CanonTick): boolean {
  if (a.inputs.length !== b.inputs.length || a.events.length !== b.events.length) return false;
  for (let i = 0; i < a.inputs.length; i++) if (a.inputs[i] !== b.inputs[i]) return false;
  for (let i = 0; i < a.events.length; i++)
    if (a.events[i].type !== b.events[i].type || a.events[i].seat !== b.events[i].seat) return false;
  return true;
}

export interface PlaybackClockOptions {
  /** How far behind the newest canonical tick the spectator plays (ticks): a cover for the ticks' arrival in bursts. */
  delayTicks?: number;
  /** At most this much faster (or slower) than the race's own rate while it closes the gap to its delay. */
  maxSpeedup?: number;
}

/**
 * The spectator's pace: the tick it shows, run at the race's rate (the timeline clock's rate), `delayTicks` behind the newest canonical
 * tick. Behind that (a snapshot's tick, a catch-up after a stall) it runs up to maxSpeedup times faster; ahead (the ticks came late) slower,
 * and never past the newest canonical tick (it waits there).
 */
export class PlaybackClock {
  readonly delayTicks: number;
  private readonly maxSpeedup: number;
  private at: number | null = null;
  /** The tick shown now (fractional). */
  tick = -1;
  /** Ticks of the race per ms of real time at the last update. */
  ticksPerMs = 1 / TICK_MS;
  /** Updates that had to wait at the newest canonical tick. */
  waits = 0;

  constructor(opts: PlaybackClockOptions = {}) {
    this.delayTicks = opts.delayTicks ?? 45;
    this.maxSpeedup = opts.maxSpeedup ?? 2;
  }

  /** Start at `tick` (the snapshot's) at time `now`. */
  start(tick: number, now: number): void {
    this.tick = tick;
    this.at = now;
  }

  /** The tick to show at `now`, given the newest canonical tick held and the race's rate (1: real time). */
  update(now: number, newest: number, rate = 1): number {
    if (this.at === null) this.start(newest, now);
    const dt = Math.max(0, now - (this.at as number));
    this.at = now;
    const gap = newest - this.delayTicks - this.tick; // > 0: behind the delay
    const k = this.maxSpeedup;
    const speed = Math.min(k, Math.max(1 / k, 1 + gap / this.delayTicks));
    this.ticksPerMs = (rate / TICK_MS) * speed;
    this.tick += dt * this.ticksPerMs;
    if (this.tick > newest) {
      this.tick = newest;
      this.waits++;
    }
    return this.tick;
  }
}
