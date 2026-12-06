/**
 * NetStats: what one peer's online match felt like, measured. The page feeds it every display frame (frame time, the step's ticks,
 * rollbacks and re-simulation, stalls), the session's arrival hooks (SessionObserver: how early inputs reach the host, how late
 * canonical ticks reach a peer), the clock's offset, the link's path (direct or TURN relay, its round trip), the sound's queue, and
 * the cars as the frames on screen show them (how far each car's on-screen motion strays from a smooth path: rubber-banding and judder).
 *
 * It keeps counts in fixed bins only, so a whole race costs a few KB whatever its length. `summary()` is the compact record the page
 * sends to the lobby (/api/netstats) at the race's end and logs for the tests; `overlayLines()` is the in-game overlay's text.
 */

/** Counts in fixed bins: bin i holds the values in [edges[i - 1], edges[i]) (bin 0: below edges[0]; the last: edges' last and above). */
export class Bins {
  readonly counts: number[];
  n = 0;
  sum = 0;
  sumSq = 0;
  max = -Infinity;

  constructor(readonly edges: readonly number[]) {
    this.counts = new Array<number>(edges.length + 1).fill(0);
  }

  add(v: number): void {
    if (!Number.isFinite(v)) return;
    let i = 0;
    while (i < this.edges.length && v >= this.edges[i]) i++;
    this.counts[i]++;
    this.n++;
    this.sum += v;
    this.sumSq += v * v;
    if (v > this.max) this.max = v;
  }

  get mean(): number {
    return this.n ? this.sum / this.n : 0;
  }

  get rms(): number {
    return this.n ? Math.sqrt(this.sumSq / this.n) : 0;
  }

  /** The upper edge of the bin that holds quantile q (the max for the last bin). */
  quantile(q: number): number {
    if (!this.n) return 0;
    let seen = 0;
    for (let i = 0; i < this.counts.length; i++) {
      seen += this.counts[i];
      if (seen >= q * this.n) return i < this.edges.length ? this.edges[i] : this.max;
    }
    return this.max;
  }

  /** The values at or above `v` (v must be one of the edges). */
  atLeast(v: number): number {
    const i = this.edges.indexOf(v);
    if (i < 0) throw new Error(`${v} is not a bin edge`);
    return this.counts.slice(i + 1).reduce((a, b) => a + b, 0);
  }

  toJSON() {
    const r = (x: number) => Math.round(x * 100) / 100;
    return { n: this.n, mean: r(this.mean), p50: r(this.quantile(0.5)), p95: r(this.quantile(0.95)), p99: r(this.quantile(0.99)),
             max: this.n ? r(this.max) : 0, edges: this.edges, counts: this.counts };
  }
}

const MS_EDGES = [4, 8, 12, 17, 20, 25, 33, 50, 67, 100, 150, 250, 500, 1000];
const TICK_EDGES = [-10, -6, -4, -2, -1, 0, 1, 2, 3, 4, 5, 6, 8, 10, 15, 20, 30];
const DEPTH_EDGES = [1, 2, 3, 4, 5, 6, 8, 10, 12, 16, 24, 32];
/** On-screen deviation from a smooth path per displayed frame (ft): under 0.25 ft is invisible, over 2 ft a visible snap. */
export const JITTER_EDGES = [0.05, 0.1, 0.25, 0.5, 1, 2, 4, 8, 16, 50];
/** A car that moves more than this between two displayed frames was placed (a respawn), not corrected. */
const TELEPORT_FT = 50;
/** A wait for a newer game frame longer than this is a freeze the player sees. */
const FREEZE_MS = 100;

/** The local player's car, the other humans' cars, the drones near the local car, the drones far from it (not measured). */
export type CarClass = 'local' | 'remote' | 'ai' | 'far';

/** One car as the frame on screen shows it: world position (ft) and class. */
export interface ShownCar {
  x: number;
  y: number;
  z: number;
  cls: CarClass;
}

/** One step of the simulation. */
export interface SimStepSample {
  /** The step's own work (ms), when it is not part of a display frame's. */
  stepMs?: number;
  ticks: number;
  resimTicks: number;
  resimMs: number;
  rollbackDepth: number | null;
  stalled: boolean;
  behindTicks: number;
}

export interface FrameSample {
  /** Wall time since the previous display frame, and the frame's own work (the step and the draw). */
  intervalMs: number;
  stepMs: number;
  drawMs: number;
  /** Ticks simulated in the step, the re-simulated ones among them and their time. */
  ticks: number;
  resimTicks: number;
  resimMs: number;
  /** The rollback the step made (its depth in ticks), or null. */
  rollbackDepth: number | null;
  /** The step stopped at the rollback window (the canonical log is too far behind to predict further). */
  stalled: boolean;
  /** The timeline's tick now minus the newest tick simulated (how far the game runs behind the clock). */
  behindTicks: number;
}

export interface LinkSample {
  seat: number;
  local: string;
  remote: string;
  relayed: boolean;
  rttMs: number | null;
}

export interface AudioSample {
  queuedMs: number;
  queuedMaxMs: number;
  outputLatencyMs?: number;
  baseLatencyMs?: number;
  trims?: number;
  underruns?: number;
}

export class NetStats {
  readonly frameInterval = new Bins(MS_EDGES);
  readonly frameWork = new Bins(MS_EDGES);
  /** The simulation's steps' own work, when they run apart from the display frames (a worker). */
  readonly stepWork = new Bins(MS_EDGES);
  steps = 0;
  readonly resimMs = new Bins(MS_EDGES);
  readonly rollbackDepth = new Bins(DEPTH_EDGES);
  readonly ticksPerFrame = new Bins([1, 2, 3, 4, 6, 8, 12, 16, 24]);
  readonly behindTicks = new Bins(TICK_EDGES);
  /** Host: per seat, how early each new input arrived (ticks). Peer: how late each canonical tick arrived (ticks). */
  readonly inputLead = new Map<number, Bins>();
  readonly canonLag = new Bins(TICK_EDGES);
  /** Wall time between frames that showed a newer game frame (ms): a long one is a visible freeze. */
  readonly shownGap = new Bins(MS_EDGES);
  readonly jitter: Record<Exclude<CarClass, 'far'>, Bins> = { local: new Bins(JITTER_EDGES), remote: new Bins(JITTER_EDGES), ai: new Bins(JITTER_EDGES) };
  /**
   * The same deviation measured along the game time the frames show (the shown tick) instead of the wall time: what a car's path itself
   * does on screen. A frame held or shown late moves every car off its wall-time path (jitter above, the local car's too) but not off
   * this one; a car moved to a corrected place by a rollback moves off both. A frame showing no newer game time is left out.
   */
  readonly pathJitter: Record<Exclude<CarClass, 'far'>, Bins> = { local: new Bins(JITTER_EDGES), remote: new Bins(JITTER_EDGES), ai: new Bins(JITTER_EDGES) };
  /**
   * How unevenly the picture's game time moves (ticks): per display frame, the shown tick's step less the wall time's step at the tick
   * rate. A held picture (the next game frame late) is about -1 and the catch-up after it +1; every car on screen jumps by that much of
   * its motion (the wall-time jitter's cause when the paths themselves are smooth).
   */
  /** The ticks between two game frames the page put in turn (2: the game's 30 frames a second; 0 or less: a frame no newer). */
  readonly frameStepTicks = new Bins([-1, 0, 1, 2, 3, 4, 6, 8]);
  readonly shownTickError = new Bins([-2, -1, -0.5, -0.25, -0.1, 0.1, 0.25, 0.5, 1, 2]);
  private shownClock: { tick: number; at: number } | null = null;
  /** Diagnosis: the first 40 display frames whose shown tick moved over 1.5 ticks off the wall time, with the frame clock before and then. */
  readonly shownJumps: unknown[] = [];
  private lastClockSample: number[] = [];
  shownTickAt(tick: number, nowMs: number, clockSample: number[] = []): void {
    const l = this.shownClock;
    this.shownClock = { tick, at: nowMs };
    if (l && nowMs > l.at) {
      const e = tick - l.tick - ((nowMs - l.at) * 60) / 1000;
      this.shownTickError.add(e);
      if (Math.abs(e) > 1.5 && this.shownJumps.length < 40)
        this.shownJumps.push({ e: Math.round(e * 100) / 100, dtMs: Math.round(nowMs - l.at), before: this.lastClockSample, now: clockSample });
    }
    this.lastClockSample = clockSample;
  }
  /** A local input's change to the first displayed frame at or past the tick it was scheduled for (ms; the simulation in a worker). */
  readonly inputToDisplayMs = new Bins([17, 25, 33, 50, 67, 83, 100, 117, 133, 150, 200, 300, 500]);
  /** How long after its tick's time a built frame reached the page (ms; the simulation in a worker). */
  readonly frameArrivalMs = new Bins([0, 4, 8, 12, 17, 25, 33, 50, 67, 100, 150, 250]);
  /** How far behind the session's tick now the displayed picture is (ticks: the draw-time blend's buffer and the frames' arrival). */
  readonly displayBehindTicks = new Bins([0.5, 1, 1.5, 2, 2.5, 3, 4, 5, 6, 8, 12]);
  readonly audioQueued = new Bins([25, 50, 75, 100, 150, 200, 300, 500, 1000, 2000]);
  frames = 0;
  rollbacks = 0;
  stallFrames = 0;
  teleports = 0;
  /** Frames left out of the freeze and jitter measures for a test's capture (skipGap). */
  captureGaps = 0;
  /** Clock offset changes over 1 ms: how many, their summed size and the largest (ms). */
  clockSteps = 0;
  clockStepSumMs = 0;
  clockStepMaxMs = 0;
  inputDelay = 0;
  inputDelayChanges = 0;
  /** Display frames drawn, and those drawn between two game frames (the draw-time interpolation). */
  drawnFrames = 0;
  blendedFrames = 0;
  /** Frames drawn past the newest game frame (its transforms carried on: the next frame was late). */
  extrapolatedFrames = 0;
  link: LinkSample | null = null;
  linkRelayed = false;
  readonly linkRtt = new Bins([10, 20, 30, 40, 50, 60, 80, 100, 150, 200, 300]);
  audio: AudioSample | null = null;

  private lastClockOffset: number | null = null;
  private lastInputTick = new Map<number, number>();
  private lastShownAt: number | null = null;
  /** The longest wait for a newer game frame on screen and its tick; every wait over FREEZE_MS (the first MAX_FREEZES). */
  longestFreeze = { ms: 0, tick: -1 };
  readonly freezes: { ms: number; tick: number }[] = [];
  private lastShownTick = -1;
  /** Per car: the last two on-screen positions and their times. */
  private carTrail: { x: number; y: number; z: number; t: number }[][] = [];
  private pathTrail: { x: number; y: number; z: number; t: number }[][] = [];

  /** A display frame that also stepped the simulation (the match simulated on the page): both halves. */
  frame(f: FrameSample): void {
    this.displayFrame(f.intervalMs, f.stepMs + f.drawMs);
    this.simStep(f);
  }

  /** A display frame: its interval and the page's work in it. */
  displayFrame(intervalMs: number, workMs: number): void {
    this.frames++;
    if (this.frames > 1) this.frameInterval.add(intervalMs);
    this.frameWork.add(workMs);
  }

  /** A step of the simulation (on the page: one per display frame; in a worker: one per its own loop, about one per tick). */
  simStep(f: SimStepSample): void {
    this.steps++;
    if (f.stepMs !== undefined) this.stepWork.add(f.stepMs);
    this.ticksPerFrame.add(f.ticks);
    if (f.resimTicks > 0) this.resimMs.add(f.resimMs);
    if (f.rollbackDepth !== null) {
      this.rollbacks++;
      this.rollbackDepth.add(f.rollbackDepth);
    }
    if (f.stalled) this.stallFrames++;
    this.behindTicks.add(f.behindTicks);
  }

  /** The tick of the game frame on screen, after a display frame: the wall time between new ones. */
  shown(tick: number, nowMs: number): void {
    if (tick === this.lastShownTick) return;
    if (this.lastShownAt !== null && tick > this.lastShownTick) {
      const gap = nowMs - this.lastShownAt;
      this.shownGap.add(gap);
      if (gap > this.longestFreeze.ms) this.longestFreeze = { ms: Math.round(gap), tick };
      if (gap > FREEZE_MS) this.freezes.push({ ms: Math.round(gap), tick });
    }
    this.lastShownTick = tick;
    this.lastShownAt = nowMs;
  }

  /** The frame just drawn held the page for a test's capture (a PNG written on the drawing thread): its gap is no freeze a player sees. */
  skipGap(): void {
    this.lastShownAt = null;
    this.carTrail = [];
    this.pathTrail = [];
    this.shownClock = null;
    this.captureGaps++;
  }

  inputArrived(seat: number, tick: number, lead: number): void {
    if (tick <= (this.lastInputTick.get(seat) ?? -Infinity)) return; // a resend: no new input in it
    this.lastInputTick.set(seat, tick);
    let b = this.inputLead.get(seat);
    if (!b) this.inputLead.set(seat, (b = new Bins(TICK_EDGES)));
    b.add(lead);
  }

  canonArrived(_tick: number, lag: number): void {
    this.canonLag.add(lag);
  }

  clock(offsetMs: number): void {
    if (this.lastClockOffset !== null) {
      const d = Math.abs(offsetMs - this.lastClockOffset);
      if (d > 1) {
        this.clockSteps++;
        this.clockStepSumMs += d;
        this.clockStepMaxMs = Math.max(this.clockStepMaxMs, d);
      }
    }
    this.lastClockOffset = offsetMs;
  }

  /** The last draw's blend factor (1: the newest frame as built; below 1: between the last two). */
  blend(factor: number): void {
    this.drawnFrames++;
    if (factor < 1) this.blendedFrames++;
    if (factor > 1) this.extrapolatedFrames++;
  }

  setInputDelay(ticks: number): void {
    if (this.inputDelay && ticks !== this.inputDelay) this.inputDelayChanges++;
    this.inputDelay = ticks;
  }

  linkSample(l: LinkSample): void {
    this.link = l;
    if (l.relayed) this.linkRelayed = true;
    if (l.rttMs !== null) this.linkRtt.add(l.rttMs);
  }

  audioSample(a: AudioSample): void {
    this.audio = a;
    this.audioQueued.add(a.queuedMaxMs);
  }

  /**
   * The cars as the display frame at `nowMs` shows them. Each car's deviation from a smooth path is how far its step since the last
   * displayed frame differs from the step before it, scaled to this frame's interval (constant velocity: 0; a car that holds still for a
   * frame and then jumps two, or snaps to a corrected place, shows the size of that jump).
   */
  cars(shown: ShownCar[], nowMs: number, shownTick?: number): void {
    for (let i = 0; i < shown.length; i++) {
      const c = shown[i];
      this.trailStep((this.carTrail[i] ||= []), c, nowMs, this.jitter, true);
      if (shownTick !== undefined) this.trailStep((this.pathTrail[i] ||= []), c, shownTick, this.pathJitter, false);
    }
  }

  /** One car's step on a trail with time t: its deviation from the constant-velocity path of the two steps before into `bins`. */
  private trailStep(trail: { x: number; y: number; z: number; t: number }[], c: ShownCar, t: number,
                    bins: Record<Exclude<CarClass, 'far'>, Bins>, countTeleports: boolean) {
    if (trail.length && t <= trail[trail.length - 1].t) return;   // no newer time (the path trail: the same game time shown again)
    trail.push({ x: c.x, y: c.y, z: c.z, t });
    if (trail.length > 3) trail.shift();
    if (trail.length < 3) return;
    const [a, b, p] = trail;
    const dt0 = b.t - a.t, dt1 = p.t - b.t;
    if (dt0 <= 0 || dt1 <= 0) return;
    const k = dt1 / dt0;
    const step = Math.hypot(p.x - b.x, p.y - b.y, p.z - b.z);
    if (step > TELEPORT_FT) {
      if (countTeleports) this.teleports++;
      trail.splice(0, 2);
      return;
    }
    if (c.cls === 'far') return;
    const ex = p.x - b.x - (b.x - a.x) * k, ey = p.y - b.y - (b.y - a.y) * k, ez = p.z - b.z - (b.z - a.z) * k;
    bins[c.cls].add(Math.hypot(ex, ey, ez));
  }

  /** The compact record of the race (a few KB). */
  summary(): Record<string, unknown> {
    const lead: Record<string, unknown> = {};
    for (const [seat, b] of this.inputLead) lead[String(seat)] = b.toJSON();
    const visible = (b: Bins) => ({ rms: Math.round(b.rms * 1000) / 1000, over1ft: b.atLeast(1), over2ft: b.atLeast(2), over4ft: b.atLeast(4), ...b.toJSON() });
    return {
      frames: this.frames,
      frameIntervalMs: this.frameInterval.toJSON(),
      frameWorkMs: this.frameWork.toJSON(),
      steps: this.steps,
      stepWorkMs: this.stepWork.toJSON(),
      ticksPerFrame: this.ticksPerFrame.toJSON(),
      rollbacks: this.rollbacks,
      rollbackDepth: this.rollbackDepth.toJSON(),
      resimMs: this.resimMs.toJSON(),
      stallFrames: this.stallFrames,
      behindTicks: this.behindTicks.toJSON(),
      shownGapMs: this.shownGap.toJSON(),
      longestFreeze: this.longestFreeze,
      freezes: this.freezes.slice(0, 200),
      freezeCount: this.freezes.length,
      blendedFrames: this.blendedFrames,
      extrapolatedFrames: this.extrapolatedFrames,
      drawnFrames: this.drawnFrames,
      inputDelay: this.inputDelay,
      inputDelayChanges: this.inputDelayChanges,
      inputLeadTicks: lead,
      canonLagTicks: this.canonLag.toJSON(),
      clock: { steps: this.clockSteps, sumMs: Math.round(this.clockStepSumMs), maxMs: Math.round(this.clockStepMaxMs) },
      link: this.link ? { ...this.link, everRelayed: this.linkRelayed, rttMs: this.linkRtt.toJSON() } : null,
      audio: this.audio ? { ...this.audio, queuedMaxMs: this.audioQueued.toJSON() } : null,
      jitterFt: { local: visible(this.jitter.local), remote: visible(this.jitter.remote), ai: visible(this.jitter.ai) },
      shownTickError: this.shownTickError.toJSON(),
      frameStepTicks: this.frameStepTicks.toJSON(),
      shownJumps: this.shownJumps,
      pathJitterFt: { local: visible(this.pathJitter.local), remote: visible(this.pathJitter.remote), ai: visible(this.pathJitter.ai) },
      teleports: this.teleports,
      captureGaps: this.captureGaps,
      inputToDisplayMs: this.inputToDisplayMs.toJSON(),
      frameArrivalMs: this.frameArrivalMs.toJSON(),
      displayBehindTicks: this.displayBehindTicks.toJSON(),
    };
  }

  /** The overlay's lines: the last values and the race so far. */
  overlayLines(): string[] {
    const f = (x: number, d = 0) => x.toFixed(d);
    // a quantile in the last bin is only known to be over its edge (Bins.quantile gives the max there)
    const upTo = (b: Bins, q: number) => {
      const v = b.quantile(q), last = b.edges[b.edges.length - 1];
      return b.n && v >= last && v === b.max ? `>${last}` : f(v);
    };
    const l = this.link;
    const a = this.audio;
    const lead = [...this.inputLead.entries()].map(([s, b]) => `s${s} p50 ${f(b.quantile(0.5), 1)} p5 ${f(b.quantile(0.05), 1)}`).join('  ');
    return [
      `frame p50 ${f(this.frameInterval.quantile(0.5))} p95 ${f(this.frameInterval.quantile(0.95))} ms  work p95 ${f(this.frameWork.quantile(0.95))} ms`,
      `rollbacks ${this.rollbacks}  depth p50 ${f(this.rollbackDepth.quantile(0.5))} p95 ${f(this.rollbackDepth.quantile(0.95))}  resim p95 ${f(this.resimMs.quantile(0.95))} ms`,
      `stall frames ${this.stallFrames}  freeze max ${f(this.shownGap.n ? this.shownGap.max : 0)} ms  behind p95 ${upTo(this.behindTicks, 0.95)} max ${f(this.behindTicks.n ? this.behindTicks.max : 0)} t`,
      `input delay ${this.inputDelay} t  canon lag p50 ${f(this.canonLag.quantile(0.5), 1)} p95 ${f(this.canonLag.quantile(0.95), 1)} t` + (lead ? `  lead ${lead}` : ''),
      `link ${l ? `${l.local}/${l.remote}${l.relayed ? ' RELAY' : ''} rtt ${l.rttMs ?? '?'} ms` : 'host-local'}  clock steps ${this.clockSteps} (max ${f(this.clockStepMaxMs)} ms)`,
      `audio ${a ? `queue ${a.queuedMs} max ${a.queuedMaxMs} out ${a.outputLatencyMs ?? '?'} ms trims ${a.trims ?? 0} under ${a.underruns ?? 0}` : 'off'}`,
      `jitter ft rms local ${f(this.jitter.local.rms, 2)} remote ${f(this.jitter.remote.rms, 2)} ai ${f(this.jitter.ai.rms, 2)}  >2ft ${this.jitter.remote.atLeast(2) + this.jitter.ai.atLeast(2)}`,
    ];
  }
}
