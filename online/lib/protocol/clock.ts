/**
 * Clock sync to the timeline host. The timeline runs on the host's clock: tick = floor((hostClock - startMs)
 * / TICK_MS). A peer estimates hostClock - localClock from PING/PONG pairs: the sample with the smallest round trip
 * among the recent ones (it has the least queueing error); a sample whose round trip is far over that smallest one
 * is left out (a datagram that waited in a queue says nothing about the clocks).
 *
 * The offset the session uses is not stepped once the estimate is locked (LOCK_SAMPLES samples): it slews towards
 * the estimate by a tenth of the difference a second, at least SLEW_MIN_MS_PER_S and at most SLEW_MAX_MS_PER_S, so a
 * new best sample moves the timeline by a fraction of a tick, not every car on screen at once. Only a difference over
 * STEP_OVER_MS (a machine's clock set, a sleep) is taken at once, and counted (`steps`).
 */
/** Samples kept: at most KEEP, none older than SAMPLE_AGE_MS (so a path whose round trip grew for good is followed). */
const KEEP = 16;
const SAMPLE_AGE_MS = 10_000;
/** A sample whose round trip is over the kept ones' smallest times REJECT_TIMES, plus REJECT_PLUS_MS, is left out. */
const REJECT_TIMES = 1.8;
const REJECT_PLUS_MS = 25;
/** The estimate is locked (the offset slews from then on) after this many samples. */
const LOCK_SAMPLES = 3;
const SLEW_SHARE_PER_S = 0.1;
const SLEW_MIN_MS_PER_S = 2;
const SLEW_MAX_MS_PER_S = 25;
const STEP_OVER_MS = 250;
/** A provisional sample's round trip (a guess, or the old host's estimate after a host change): any real sample replaces it. */
const PROVISIONAL_RTT = 1e9;

interface Sample {
  rtt: number;
  offset: number;
  at: number;
}

export class ClockSync {
  private samples: Sample[] = [];
  private fixed: number | null = null;
  /** The offset the session uses now; the local time it was last slewed at (null: not locked, it follows the estimate). */
  private applied = 0;
  private slewedAt: number | null = null;
  /** Offset changes taken at once after the lock (over STEP_OVER_MS), and the samples left out for their round trip. */
  steps = 0;
  rejected = 0;

  constructor(private keep = KEEP) {}

  /** Host role: our own clock (plus a frozen offset after a migration) is the timeline clock. */
  freeze(offset: number): void {
    this.fixed = offset;
    this.applied = offset;
    this.samples = [];
  }
  unfreeze(): void {
    this.fixed = null;
    this.samples = [];
    this.slewedAt = null;
  }
  /**
   * The timeline host changed: keep the current offset as a provisional sample (it is the old host's clock, which the
   * new host continues) until real samples from the new host replace it. A locked offset stays locked: it slews from there.
   */
  rebase(): void {
    const o = this.offset;
    const locked = this.fixed !== null || this.slewedAt !== null;
    this.fixed = null;
    this.applied = o;
    this.samples = [{ rtt: PROVISIONAL_RTT, offset: o, at: -Infinity }];
    if (locked && this.slewedAt === null) this.slewedAt = -Infinity;
  }
  /** A first guess of the offset, before any sample (the lobby server's clock, which every machine's start is set by). Not locked. */
  seed(offset: number): void {
    if (this.fixed !== null) return;
    this.applied = offset;
    this.samples = [{ rtt: PROVISIONAL_RTT, offset, at: -Infinity }];
    this.slewedAt = null;
  }
  get frozen(): boolean {
    return this.fixed !== null;
  }

  addSample(t0: number, hostClock: number, now: number): void {
    const rtt = Math.max(0, now - t0);
    const real = this.samples.filter((s) => s.rtt < PROVISIONAL_RTT && now - s.at <= SAMPLE_AGE_MS);
    if (real.length >= LOCK_SAMPLES && rtt > Math.min(...real.map((s) => s.rtt)) * REJECT_TIMES + REJECT_PLUS_MS) {
      this.rejected++;
      return;
    }
    real.push({ rtt, offset: hostClock + rtt / 2 - now, at: now });
    if (real.length > this.keep) real.shift();
    this.samples = real;
    if (this.fixed !== null) return;
    if (this.slewedAt === null) {
      // not locked yet: the estimate as it stands (the first samples replace the guess at once)
      this.applied = this.estimate;
      if (real.length >= LOCK_SAMPLES) this.slewedAt = now;
    } else this.offsetAt(now);
  }

  /** The best sample's offset: the one the offset slews towards. */
  get estimate(): number {
    if (this.fixed !== null) return this.fixed;
    if (this.samples.length === 0) return this.applied;
    let best = this.samples[0];
    for (const s of this.samples) if (s.rtt < best.rtt) best = s;
    return best.offset;
  }

  /** The offset at local time `now` (ms): slewed towards the estimate for the time since the last call, once locked. */
  offsetAt(now: number): number {
    if (this.fixed !== null) return this.fixed;
    if (this.slewedAt === null) return this.applied;
    const err = this.estimate - this.applied;
    if (Math.abs(err) > STEP_OVER_MS) {
      this.applied += err;
      this.steps++;
    } else if (err !== 0 && now > this.slewedAt) {
      const dt = Math.min(now - this.slewedAt, 1000) / 1000;
      const rate = Math.min(SLEW_MAX_MS_PER_S, Math.max(SLEW_MIN_MS_PER_S, Math.abs(err) * SLEW_SHARE_PER_S));
      this.applied += Math.sign(err) * Math.min(Math.abs(err), rate * dt);
    }
    if (now > this.slewedAt) this.slewedAt = now;
    return this.applied;
  }

  /** The offset as last applied (ms). */
  get offset(): number {
    return this.fixed !== null ? this.fixed : this.applied;
  }

  /** Smallest recent round trip (ms), or NaN with no real samples. For the lobby's signal bars. */
  get rtt(): number {
    let min = Infinity;
    for (const s of this.samples) if (s.rtt < PROVISIONAL_RTT && s.rtt < min) min = s.rtt;
    return Number.isFinite(min) ? min : NaN;
  }

  get synced(): boolean {
    return this.fixed !== null || this.samples.filter((s) => s.rtt < PROVISIONAL_RTT).length >= LOCK_SAMPLES;
  }
}
