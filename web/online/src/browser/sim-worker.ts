/**
 * The online race's simulation worker (web/build.sh page -> build/sim-worker.js, a classic worker; worker-match.ts starts it).
 *
 * It runs a third instance of the app (the same rush2049.wasm as every peer, RUSH_MATCH_INSTANCE=sim: no window, no renderer) with
 * the OnlineMatchRun: the canonical start, the protocol session, the ticks, the rollbacks and re-simulations, the snapshots and the
 * hashes, as the page's match instance runs them on the page (online-page.ts MatchInstance), on its own thread. Its loop steps at
 * the session's tick, not at the display's frames: a re-simulation or a frame's build never holds a frame the page presents.
 *
 * Every frame the game builds (at its gfx task's start) goes to the page as bytes (web_sim_take_frame, transferred); the page's
 * drawing instance draws it (web_view_put_frame) at the display's rate with the draw-time interpolation. The datagrams go through
 * the page, which owns the WebRTC star; the pad comes from the page; the sound goes from the mixer here straight to the page's
 * AudioWorklet (a MessagePort the page hands over).
 */
import { congested } from '../star-transport.js';
import { wallNow } from './wall-clock.js';
import { OnlineMatchRun, type OnlineMatchModule, type StepCost } from '../online-match-run.js';
import { markLeftSeats } from '../left-seats.js';
import { autopilotPad } from './local-pad.js';
import { NEUTRAL_INPUT } from '../../../../online/lib/protocol/types.js';
import { LinkConditioner } from '../link-conditioner.js';
import type { DatagramSender } from '../net-match.js';
import type { FromSim, SimRunSettings, StepSample, ToSim } from './sim-messages.js';
import { PlaybackClock, SpectatorStream, isSpectatorLink } from '../../../../online/lib/protocol/spectate.js';
import { readSnapshotImage } from '../spectate-snapshot.js';
import { SpectatorService } from '../spectator-service.js';
import { SpectatorRun, type SpectatorModule } from '../spectator-run.js';
import type { TimelineEvent } from '../../../../online/lib/protocol/types.js';

declare function importScripts(...urls: string[]): void;
declare const createRush: (opts: Record<string, unknown>) => Promise<SimModule>;

/** The app module's exports the worker uses (web/build.sh app). */
interface SimModule extends OnlineMatchModule, SpectatorModule {
  HEAPU8: Uint8Array<ArrayBuffer>;
  ENV: Record<string, string>;
  FS: {
    mkdir(p: string): void;
    writeFile(p: string, d: string): void;
    readdir(p: string): string[];
    isDir(mode: number): boolean;
    stat(p: string): { mode: number };
    unlink(p: string): void;
    rmdir(p: string): void;
  };
  _web_snapshot_exclude(pairsPtr: number, count: number): number;
  _web_view_counts(outPtr: number): void;
  _web_car_bodies(outPtr: number): void;
  _web_smooth_stats?(outPtr: number): void;
  _web_car_body_state(car: number, outPtr: number): void;
  _web_sim_take_frame(lenPtr: number): number;
  _web_sim_frame_bytes(outPtr: number): void;
  _web_sim_build_bench(n: number, outPtr: number): number;
  _web_sim_set_build_settings(wordsPtr: number): void;
  _web_track_paths_max_bytes(): number;
  _web_sim_track_paths(outPtr: number): number;
  _web_sim_paint_colors(outPtr: number): void;
  _web_audio_start(rate: number): void;
  _web_audio_buffer_address(): number;
  _web_audio_buffered(): number;
  _web_audio_pull(frames: number): number;
  _web_set_audio_interp(sinc: number): void;
  _web_match_set_sound_rate(millionths: number): void;
}

const post = (m: FromSim, transfer: Transferable[] = []) => (self as unknown as Worker).postMessage(m, transfer);
const VIEW_COUNTS = 9;
const CAR_BODIES_COUNTS = 19;   // online-page.ts CAR_BODIES_COUNTS
const AUDIO_PULL_FRAMES = 2048; // web_main.c WEB_AUDIO_FRAMES
/** Tests (the desync probe): the states kept for the first so many desync verdicts. */
const PROBES_KEPT = 3;
const LOG_EVERY_STEPS = 30;
const HEAVY_STEPS_KEPT = 400;
const round2 = (x: number) => Math.round(x * 100) / 100;
/** The absolute time (ms) with sub-millisecond precision, the same on the page and here. */
/** RUSH_BUILD_BENCH: builds per measurement, and the ticks between measurements. */
const BENCH_BUILDS = 20;
const BENCH_EVERY = 600;
/** web_sim_build_bench's fields (gcb.h GCB_BUILD_BENCH_FIELDS), each the mean of the builds */
const BENCH_FIELDS = ['objmapMs', 'interpretMs', 'packMs', 'untexturedMs', 'texLookups', 'texStateHits', 'texMemoHits', 'texCacheHits',
                      'texDecodes', 'textures', 'loads', 'draws'];
/** Now on the wall clock at performance.now's resolution, as the page reads it (wall-clock.ts). */
const nowPrecise = wallNow;
/** The sound of a tick simulated more than this far behind the session's clock (a catch-up after a hold, a re-sync) is dropped, not
 *  queued: it would play that late, and the worklet trims a long queue anyway. */
const STALE_SOUND_TICKS = 30;

/**
 * The app's instance in this worker and what every worker match does with it, racing or watching: the frames the game builds (to the
 * page's drawing instance), the venue's tables, the sound, the drawing instance's build settings, the tests' CPU throttle.
 */
class WorkerInstance {
  protected m!: SimModule;
  protected settings!: SimRunSettings;
  protected lenPtr = 0;
  protected countsPtr = 0;
  protected bodiesPtr = 0;
  protected venue = -1;
  protected audioPort: MessagePort | null = null;
  /**
   * The frame messages' buffers the page sent back ('frame-buffer'): each frame is copied into one and transferred, and the page returns
   * it once the frame is in its drawing instance. A new ArrayBuffer for every frame (~1 MB, 30 a second) was ~30 MB a second of
   * buffers the page's and this worker's garbage collectors had to free: a full collection on the page about every second (5-18 ms,
   * a dropped frame), driven by the external memory.
   */
  private framePool: ArrayBuffer[] = [];
  /** Buffers the pool keeps at most (the page holds two frames, a few are in flight). */
  private static readonly FRAME_POOL_MAX = 8;
  protected readonly timing = { stepMs: 0, stepMsMax: 0, ticksPerStepMax: 0, canonicalGapMaxMs: 0, simulatedGapMaxMs: 0, slowdownMs: 0,
                                framesPosted: 0, frameBytesPosted: 0, frameMsPosted: 0,
                                // while the match clock ran slower than real time: the wall time, the new ticks and the sound frames posted
                                // (the sound keeps real time: about the AudioContext's rate a second; the ticks 60 x the rate)
                                slowClockMs: 0, slowClockTicks: 0, slowClockSoundFrames: 0 };

  /** The app's instance of this worker (RUSH_MATCH_INSTANCE=sim: no window, no renderer), with the host statics left out of snapshots. */
  protected async loadInstance(msg: Extract<ToSim, { type: 'init' }>) {
    this.settings = msg.settings;
    importScripts(msg.base + 'rush2049.js');
    let ready!: () => void;
    const mainDone = new Promise<void>((r) => (ready = r));
    const m = await createRush({
      arguments: [],
      locateFile: (path: string) => msg.base + path,
      instantiateWasm: (imports: WebAssembly.Imports, receive: (i: WebAssembly.Instance) => void) => {
        WebAssembly.instantiate(msg.wasm, imports).then(receive, (e) => post({ type: 'error', message: `instantiate: ${e}` }));
        return {};
      },
      preRun: [
        (mod: SimModule) => {
          mod.ENV.RUSH_RESOURCES = '/res';
          for (const [k, v] of Object.entries(msg.env)) mod.ENV[k] = v;
          mod.FS.mkdir('/shots');
          mod.FS.mkdir('/pak');
        },
      ],
      print: (text: string) => console.log(text),
      // the development sound trace (RUSH_SOUND_TRACE, gcb_match.c) goes to the page's console, where the tests read a page's lines
      printErr: (text: string) => (text.startsWith('[sound]') ? post({ type: 'print', text }) : console.log('[sim] ' + text)),
      onAbort: (what: unknown) => post({ type: 'error', message: `abort: ${what instanceof Error ? what.stack : String(what)}` }),
      webRumble: (on: number) => post({ type: 'rumble', on }),
      webReady: () => ready(),
    });
    await mainDone;
    this.m = m;
    removeTree(m, '/res/pack');   // the remaster pack is the renderer's, which this instance has not: its memory back
    if (msg.hostStatics.length) {
      const ptr = m._malloc(msg.hostStatics.length * 8);
      const words = new Uint32Array(m.HEAPU8.buffer, ptr, msg.hostStatics.length * 2);
      msg.hostStatics.forEach(([lo, hi], i) => {
        words[2 * i] = lo;
        words[2 * i + 1] = hi;
      });
      m._web_snapshot_exclude(ptr, msg.hostStatics.length);
      m._free(ptr);
    }
    this.lenPtr = m._malloc(4);
    this.countsPtr = m._malloc(VIEW_COUNTS * 4);
    this.bodiesPtr = m._malloc(CAR_BODIES_COUNTS * 4 + 16 * 16 * 4);
  }

  /** What the frames sent so far carried (web_sim_frame_bytes): their blobs as built, the pixels in those, the pixels sent (each
   *  texture's once), the texel store's flushes. */
  protected frameBytes() {
    const m = this.m;
    const p = m._malloc(5 * 8);
    m._web_sim_frame_bytes(p);
    const [messages, blob, pixels, pixelsSent, flushes] = new Float64Array(m.HEAPU8.buffer.slice(p, p + 5 * 8));
    m._free(p);
    return { frameMessages: messages, frameBlobBytes: blob, framePixelBytes: pixels, framePixelBytesSent: pixelsSent, texelFlushes: flushes };
  }

  /** The newest built frame to the page (none: no new frame since the last), with the venue's tables before its first frame. */
  protected postFrame(warm: boolean) {
    const m = this.m;
    const t0 = performance.now();
    const p = m._web_sim_take_frame(this.lenPtr);
    if (!p) return;
    const len = new Uint32Array(m.HEAPU8.buffer, this.lenPtr, 1)[0];
    const bytes = this.frameBuffer(len);
    new Uint8Array(bytes, 0, len).set(m.HEAPU8.subarray(p, p + len));
    m._free(p);
    this.timing.framesPosted++;
    this.timing.frameBytesPosted += len;
    this.timing.frameMsPosted += performance.now() - t0;
    if (!warm) this.framePosted(new Int32Array(bytes, 5 * 4, 1)[0]);   // web_frame_transfer.c W_TICK
    const venue = new Int32Array(bytes, 8 * 4, 1)[0];   // web_frame_transfer.c W_VENUE
    if (venue !== this.venue) this.postVenue(venue);
    m._web_car_bodies(this.bodiesPtr);
    const bodyCounts = new Int32Array(m.HEAPU8.buffer.slice(this.bodiesPtr, this.bodiesPtr + CAR_BODIES_COUNTS * 4));
    post({ type: 'frame', bytes, length: len, warm, bodyCounts, carBodies: this.settings.carProbe ? this.carBodies() : null }, [bytes, bodyCounts.buffer]);
  }

  /** A buffer of at least `len` bytes for a frame message: one the page sent back, or a new one with room to spare. */
  private frameBuffer(len: number): ArrayBuffer {
    for (let i = this.framePool.length - 1; i >= 0; i--)
      if (this.framePool[i].byteLength >= len) return this.framePool.splice(i, 1)[0];
    if (this.framePool.length) this.framePool.shift();   // too small for this frame: a bigger one replaces it
    return new ArrayBuffer(Math.ceil((len * 1.25) / 65536) * 65536);
  }

  /** A frame message's buffer back from the page. */
  returnFrameBuffer(buffer: ArrayBuffer) {
    if (this.framePool.length < WorkerInstance.FRAME_POOL_MAX) this.framePool.push(buffer);
  }

  /** A frame of match tick `tick` went to the page (the latency measure's hook). */
  protected framePosted(_tick: number) {}

  protected postVenue(venue: number) {
    const m = this.m;
    this.venue = venue;
    const max = m._web_track_paths_max_bytes();
    const p = m._malloc(max);
    const n = m._web_sim_track_paths(p);
    const trackPaths = m.HEAPU8.slice(p, p + n).buffer;
    m._free(p);
    const c = m._malloc(32 * 4);
    m._web_sim_paint_colors(c);
    const paintColors = new Uint32Array(m.HEAPU8.buffer.slice(c, c + 32 * 4));
    m._free(c);
    post({ type: 'venue', tables: { venue, trackPaths, paintColors } }, [trackPaths, paintColors.buffer]);
  }

  /** Every car's body state (web_car_body_state, 16 i32 each), for the tests' car probe. */
  protected carBodies(): number[][] {
    const m = this.m;
    const p = this.bodiesPtr + CAR_BODIES_COUNTS * 4;
    const cars: number[][] = [];
    for (let car = 0; car < 16; car++) {
      m._web_car_body_state(car, p);
      const v = Array.from(new Int32Array(m.HEAPU8.buffer, p, 16));
      if (v[0] === -1) break;
      cars.push(v);
    }
    return cars;
  }

  protected viewCounts() {
    const m = this.m;
    m._web_view_counts(this.countsPtr);
    const v = new Uint32Array(m.HEAPU8.buffer, this.countsPtr, VIEW_COUNTS);
    return { frames: v[0], skipped: v[1], audioMixed: v[2], audioSkipped: v[3], us: v[4], texHits: v[5], texMisses: v[6], texResets: v[7], postRaceHidden: v[8] };
  }

  setAudio(port: MessagePort, rate: number, sinc: boolean) {
    this.audioPort = port;
    this.m._web_audio_start(rate);
    this.m._web_set_audio_interp(sinc ? 1 : 0);
  }

  setAudioInterp(sinc: boolean) {
    if (this.audioPort) this.m._web_set_audio_interp(sinc ? 1 : 0);
  }

  /** The match clock's rate, for the sound: while the clock runs slower the game's sound side runs ahead of its fields by the time left out
   *  (gcb_match.c "the sound at real time"), so the mixer makes the samples of real time and the worklet plays them at their own pitch and
   *  tempo. */
  protected soundRate = 1;
  protected followRate(rate: number) {
    if (rate === this.soundRate) return;
    this.soundRate = rate;
    this.m._web_match_set_sound_rate(Math.round(rate * 1e6));
  }

  /** The mixer's ring to the page's AudioWorklet (shell.js audioPump, from here). */
  protected soundFramesPosted = 0;
  /** Sound pulled and dropped as stale (frames): made by ticks simulated well behind the clock (a catch-up). */
  protected soundFramesDropped = 0;
  protected pumpAudio(stale = false) {
    const port = this.audioPort;
    if (!port) return;
    const m = this.m;
    const base = m._web_audio_buffer_address() >>> 2;
    let avail = m._web_audio_buffered();
    while (avail > 0) {
      const n = m._web_audio_pull(Math.min(avail, AUDIO_PULL_FRAMES));
      if (n <= 0) break;
      avail -= n;
      if (stale) {
        // seconds of sound made in a burst only queued at the worklet, which trimmed it, and every later sample came that much late
        this.soundFramesDropped += n;
        continue;
      }
      const samples = new Float32Array(m.HEAPU8.buffer, base * 4, 2 * n).slice();
      port.postMessage(samples, [samples.buffer]);
      this.soundFramesPosted += n;
    }
  }

  /** The slow clock's share of the timing (slowClock*): from the previous step to this one, when the clock ran slower than real time. */
  private slowClockAt = -1;
  private slowClockTick = -1;
  private slowClockSoundMark = 0;
  protected trackSlowClock(rate: number, tick: number) {
    const t = performance.now();
    const soundFrames = this.soundFramesPosted - this.slowClockSoundMark;
    this.slowClockSoundMark = this.soundFramesPosted;
    if (rate < 1 && this.slowClockAt >= 0 && tick >= this.slowClockTick) {
      this.timing.slowClockMs += t - this.slowClockAt;
      this.timing.slowClockTicks += tick - this.slowClockTick;
      this.timing.slowClockSoundFrames += soundFrames;
    }
    this.slowClockAt = t;
    this.slowClockTick = Math.max(this.slowClockTick, tick);
  }

  setBuildSettings(words: Uint32Array) {
    const p = this.m._malloc(words.byteLength);
    new Uint32Array(this.m.HEAPU8.buffer, p, words.length).set(words);
    this.m._web_sim_set_build_settings(p);
    this.m._free(p);
  }

  /**
   * Tests: `work` takes `slowdown` times as long (a busy wait after it for the rest), as a CPU throttle would make it. DevTools'
   * throttle (Emulation.setCPUThrottlingRate) slows a page's own thread, not its workers.
   */
  protected slowly<T>(work: () => T): T {
    const k = this.settings.slowdown;
    if (k <= 1) return work();
    const t0 = performance.now();
    const out = work();
    const until = performance.now() + (performance.now() - t0) * (k - 1);
    this.timing.slowdownMs += until - performance.now();
    while (performance.now() < until) {
      /* the throttle's share of the time */
    }
    return out;
  }

  /** Tests (RUSH_SIM_SLOWDOWN): the work since slowMark takes `slowdown` times as long, tick by tick within a step (slowly). */
  protected slowMark = 0;
  protected slowSince() {
    const k = this.settings.slowdown;
    const t = performance.now();
    if (k > 1) {
      const until = t + (t - this.slowMark) * (k - 1);
      this.timing.slowdownMs += until - t;
      while (performance.now() < until) {
        /* the throttle's share of the time */
      }
    }
    this.slowMark = performance.now();
  }
}

class SimCore extends WorkerInstance {
  private run!: OnlineMatchRun;
  private pad = 0;
  /** The spectators of this match while this peer is its timeline host (online/lib/protocol/spectate.ts), and the snapshots made for them. */
  private readonly spectators = new SpectatorService((line) => console.log(line.replace('[online]', '[sim]')));
  /** The race menu is open on the page: the car coasts. */
  private coast = false;
  private networkCut = false;
  private started = false;
  private stopped = false;
  private steps = 0;
  private lastStepTicks = 0;
  /** Datagrams dropped for a congested channel (star-transport.ts MAX_UNSENT_BYTES). */
  private datagramsDropped = 0;
  /** Measurement hooks' events since the last step message. */
  private inputs: [number, number, number][] = [];
  private canons: [number, number][] = [];
  private readonly gaps = { canonical: -1, canonicalAt: 0, simulated: -1, simulatedAt: 0 };
  private readonly canonicalGaps: { endMs: number; ms: number; tick: number }[] = [];
  private readonly cost = { all: { steps: 0, stepMs: 0, ...emptyCost() }, heavy: { steps: 0, stepMs: 0, ...emptyCost() } };
  private readonly heavySteps: Record<string, number>[] = [];
  private readonly ticksPerStep = new Uint32Array(41);
  private notices: string[] = [];
  /** The local input's last value and its changes since the last step message (the input-to-display latency measure). */
  private lastPad = -1;
  private inputChanges: [number, number][] = [];
  /** What the easing of the other cars did (race/car_view_smooth.h): car ticks drawn off their simulated pose, snaps, the largest offset. */
  private smoothStats() {
    const m = this.m;
    if (!m._web_smooth_stats) return null;
    const p = m._malloc(12);
    m._web_smooth_stats(p);
    const [easedCarTicks, snaps, maxOffsetMilliFt] = new Int32Array(m.HEAPU8.buffer, p, 3);
    m._free(p);
    return { easedCarTicks, snaps, maxOffsetFt: maxOffsetMilliFt / 1000 };
  }

  /** The latency measure: how many ticks each posted frame's state is behind the simulation and behind the clock when it leaves
   *  (counts per whole tick, 0..15, the last one 15 and over). */
  private readonly frameAge = { behindSim: new Array<number>(16).fill(0), behindClock: new Array<number>(16).fill(0) };
  protected override framePosted(tick: number) {
    if (tick < 0 || !this.run) return;
    const bin = (d: number) => Math.max(0, Math.min(15, Math.floor(d)));
    this.frameAge.behindSim[bin(this.run.timeline.simulatedTick - tick)]++;
    this.frameAge.behindClock[bin(this.run.net.session.tickNow(Date.now()) - tick)]++;
  }
  private notePad(input: number): number {
    if (input !== this.lastPad && this.started) {
      const session = this.run.net.session;
      this.inputChanges.push([nowPrecise(), session.currentTick(Date.now()) + session.cfg.inputDelay]);
    }
    this.lastPad = input;
    return input;
  }
  /** Diagnosis: the ticks of the steps held at the rollback window, and the steps over 50 ms (tick, ms); the first 200 of each. */
  private readonly stallTicks: number[] = [];
  private readonly longSteps: [number, number][] = [];

  async init(msg: Extract<ToSim, { type: 'init' }>) {
    await this.loadInstance(msg);
    const m = this.m;
    const s = msg.settings;
    this.run = new OnlineMatchRun({
      module: m,
      request: msg.request,
      onlineMatch: msg.onlineMatch,
      seat: msg.seat,
      transport: { send: (to, bytes) => !this.networkCut && this.sender.send(to, bytes) },
      serverOffsetMs: msg.serverOffsetMs,
      localPad: (run) => this.notePad(this.coast ? NEUTRAL_INPUT : s.autopilot ? autopilotPad(run.autopilotStick()) : this.pad),
      snapshotEvery: s.snapshotEvery,
      maxTicksPerStep: s.maxTicksPerStep,
      maxTicksWithFrame: s.maxTicksWithFrame,
      answerAtOnce: s.answerAtOnce,
      timeSync: s.timeSync,
      speculativeTicks: s.speculativeTicks ?? 0,
      stepBudgetMs: s.stepBudgetMs ? s.stepBudgetMs : undefined,
      config: {
        hostArbiter: 'lobby',
        adaptiveInputDelay: s.adaptiveInputDelay,
        inputDelay: s.inputDelay,
        inputDelayRttFloor: s.inputDelayRttFloor,
        rollbackWindow: s.rollbackWindow,
        adaptiveWindow: s.adaptiveWindow,
        maxInputDelay: s.maxInputDelay,
        hostTimeoutMs: s.hostTimeoutMs,
        gatherTimeoutMs: s.gatherTimeoutMs,
        relinkGraceMs: 10000,
        startGraceMs: s.startGraceMs,
        minRate: s.timeSync ? s.minRate : 1,
      },
    });
    const raw: DatagramSender = { send: (to, bytes) => this.sendRaw(to, bytes) };
    const deliver = (from: number, bytes: Uint8Array) => {
      if (this.started) this.run.receive(from, bytes, Date.now());
    };
    if (s.conditions) {
      const conditioner = new LinkConditioner(s.conditions, raw, deliver);
      this.sender = conditioner;
      this.deliver = (from, bytes) => conditioner.deliver(from, bytes);
    } else {
      this.sender = raw;
      this.deliver = deliver;
    }
    if (s.testDesyncTick !== null) this.run.corruptAfterTick = s.testDesyncTick;
    // the sound goes out after every tick, not after the step: a step of several ticks (a catch-up, a re-simulation) on a slow machine
    // otherwise held the sound back for its whole length and then sent it in one burst
    this.run.onTick = (tick) => {
      this.slowSince();
      const run = this.run;
      this.pumpAudio(run.started && run.net.session.tickNow(Date.now()) - tick > STALE_SOUND_TICKS);
    };
    post({ type: 'ready', heapBytes: m.HEAPU8.buffer.byteLength });
  }

  begin() {
    const t0 = performance.now();
    this.slowly(() => this.run.begin());
    post({ type: 'begun', beginMs: Math.round(performance.now() - t0) });
  }

  /** The warm-up's frames: the race's first `maxTicks` (its fade-in, whose textures the page's renderer loads now, not in the race), or
   *  up to the deadline (Date.now ms: the page's tick 0 less a margin). */
  warmUp(maxTicks: number, deadlineMs: number) {
    // the renderer's warm-up (OnlineMatchRun.warmUpView): the race's first frames go to the page, whose drawing instance loads their
    // textures, models and shaders before tick 0; the machine is back at its start afterwards
    const w0 = performance.now();
    const warm = this.slowly(() =>
      this.run.warmUpView(
        () => this.postFrame(true),
        () => this.viewCounts(),
        maxTicks,
        { firstTextures: false, deadlineMs },
      ),
    );
    // the warm-up's last tick may have built a frame its loop did not take: it goes now, as a warm-up frame (drawn before tick 0 or only
    // its textures kept). Taken by the race's first step instead, it was posted as a race frame: the race's first display frames showed
    // the fly-in at tick ~113 before the camera jumped back to the race's start.
    this.postFrame(true);
    post({ type: 'warmed', ticks: warm.ticks, textures: warm.textures, ms: Math.round(performance.now() - w0) });
  }

  start(now: number) {
    this.run.startSession(now);
    const session = this.run.net.session;
    const t = this.termBeforeStart;
    if (t) session.lobbyHost(t.hostSeat, t.term, now, t.resumeAt);
    session.observer = {
      inputArrived: (seat, tick, lead) => this.inputs.push([seat, tick, lead]),
      canonArrived: (tick, lag) => this.canons.push([tick, lag]),
    };
    this.run.net.onDesync = (record, phase) => post({ type: 'desync', record: { ...record }, phase });
    if (this.settings.desyncProbe) this.run.net.onDesyncNotice = (tick) => this.probe(tick);
    this.started = true;
    post({ type: 'started' });
    this.loop();
  }

  /** The first steps that ended 30+ ticks behind the clock (diagnosis, in the logged stats). */
  private readonly farBehind: Record<string, unknown>[] = [];
  /** Tests (the desync probe): the states taken at the first desync verdicts' ticks (the hashed bytes from `lo`). */
  private readonly probes = new Map<number, { lo: number; bytes: Uint8Array }>();
  private probe(tick: number) {
    if (this.probes.size >= PROBES_KEPT || this.probes.has(tick)) return;
    const got = this.run.probeState(tick);
    if (!got) {
      post({ type: 'probe', tick, blocks: null, why: `the state after tick ${tick} is not kept (simulated ${this.run.timeline.simulatedTick})` });
      return;
    }
    this.probes.set(tick, { lo: got.lo, bytes: got.bytes });
    post({ type: 'probe', tick, blocks: got.blocks });
  }

  probeBytes(id: number, tick: number, ranges: [number, number][]) {
    const p = this.probes.get(tick);
    const bytes = ranges.map(([a, n]) =>
      p && a >= p.lo && a < p.lo + p.bytes.length ? Array.from(p.bytes.subarray(a - p.lo, Math.min(a - p.lo + n, p.bytes.length))) : null);
    post({ type: 'probe-bytes', id, bytes, what: ranges.map(([a]) => this.run.describeAddress(a)) });
  }

  /** One step, then the next at the session's next tick (at once while the simulation is behind the clock). */
  private loop = () => {
    if (this.stopped) return;
    try {
      this.step();
    } catch (e) {
      post({ type: 'error', message: e instanceof Error ? `${e.message}\n${e.stack ?? ''}` : String(e) });
      this.stopped = true;
      return;
    }
    const session = this.run.net.session;
    const t = session.tickNow(Date.now());
    // behind: the last step simulated and there is more to run now (a step that ran nothing, held at the rollback window or waiting
    // for the host's first canonical tick, waits for the next tick instead of spinning; targetTick would count a hold of its own)
    const behind = this.lastStepTicks > 0 && Math.min(Math.floor(t), session.log.last + session.rollbackWindow) > this.run.timeline.simulatedTick;
    // the next tick's time (a little after it, so the clock has passed it), or at once (a message turn) when there is a tick to run now
    const waitMs = behind ? 0 : Math.max(0, (Math.floor(t) + 1 - t) / session.ticksPerMs + 0.25);
    if (waitMs <= 0) queueMicrotaskTurn(this.loop);
    else setTimeout(this.loop, waitMs);
  };

  private step() {
    const run = this.run;
    const session = run.net.session;
    const now = Date.now();
    const stalls0 = session.stats.stalls;
    const s0 = performance.now();
    const traceAt = this.settings.trace ? nowPrecise() : 0;
    this.slowMark = performance.now();
    const r = run.step(now);
    this.lastStepTicks = r.simulated;
    this.slowSince();
    const stepMs = performance.now() - s0;
    const stalled = session.stats.stalls !== stalls0;
    if (stalled && this.stallTicks.length < 200) this.stallTicks.push(run.timeline.simulatedTick);
    if (stepMs > 50 && this.longSteps.length < 200) this.longSteps.push([run.timeline.simulatedTick, Math.round(stepMs)]);
    this.steps++;
    this.trackGaps(now);
    for (const n of r.notices) this.notices.push(JSON.stringify(n, (_k, v) => (typeof v === 'bigint' ? v.toString(16) : v)));
    this.watchCrash(r.rollback !== null ? (run.rollbacks.length ? run.rollbacks[run.rollbacks.length - 1].depth : 0) : 0);
    const p0 = performance.now();
    this.postFrame(false);
    const postMs = performance.now() - p0;
    if (!this.networkCut) this.spectators.serve(this.run, (to, bytes) => this.sendRaw(to, bytes));
    this.followRate(session.timeline.rate);
    this.pumpAudio();
    this.trackSlowClock(session.timeline.rate, run.timeline.simulatedTick);
    this.benchBuild();
    const depth = r.rollback !== null && run.rollbacks.length ? run.rollbacks[run.rollbacks.length - 1].depth : null;
    const cost = run.stepCost;
    const sample: StepSample = {
      stepMs: round2(stepMs),
      ticks: r.simulated,
      resimTicks: cost.resimTicks,
      resimMs: round2(cost.resimMs),
      rollbackDepth: r.rollback !== null ? depth : null,
      stalled,
      behindTicks: round2(session.tickNow(now) - run.timeline.simulatedTick),
    };
    if (this.settings.trace)
      sample.trace = {
        at: round2(traceAt), stepMs: round2(stepMs), postMs: round2(postMs), simulated: run.timeline.simulatedTick, canonical: session.log.last,
        tickNow: round2(session.tickNow(now)), ticks: r.simulated, resimTicks: cost.resimTicks, depth: depth ?? 0, saves: cost.saves,
        saveMs: round2(cost.saveMs), restoreMs: round2(cost.restoreMs), tickMs: round2(cost.tickMs), recordedTickMs: round2(cost.recordedTickMs),
        window: session.rollbackWindow, simLag: round2(session.simLagTicks), maxLate: session.cfg.maxLateTicks, rttMs: round2(session.rttMs),
        clockOffsetMs: round2(session.clockOffsetMs), inputDelay: session.cfg.inputDelay, specPaused: run.net.speculationPaused,
        stepMean: round2(run.net.stepMsMean), heapMB: Math.round(this.m.HEAPU8.buffer.byteLength / 1048576),
      };
    // diagnosis: the first steps that ended 30 ticks or more behind the clock (what the session and the game said then)
    if (sample.behindTicks >= 30 && this.farBehind.length < 20)
      this.farBehind.push({ step: this.steps, tickNow: round2(session.tickNow(now)), simulated: run.timeline.simulatedTick, canonical: session.log.last,
                            window: session.rollbackWindow, ticks: r.simulated, role: session.role, simLag: round2(session.simLagTicks) });
    this.countCost(stepMs, r.simulated);
    const at = nowPrecise();
    post({
      type: 'step',
      clock: { tickAt: session.tickNow(at), at, ticksPerMs: session.ticksPerMs },
      state: {
        simulatedTick: run.timeline.simulatedTick,
        canonicalTick: session.log.last,
        role: session.role,
        epoch: session.epoch,
        hostSeat: session.hostSeat,
        finished: run.finished,
        overTick: run.overTick,
        results: this.racerResults(),
        clockOffsetMs: session.clockOffsetMs,
        inputDelay: session.cfg.inputDelay,
        rttMs: session.rttMs,
        lastDatagramAt: this.lastDatagramAt,
      },
      sample,
      inputs: this.inputs,
      canons: this.canons,
      notices: this.notices,
      inputChanges: this.inputChanges,
    });
    this.inputChanges = [];
    this.inputs = [];
    this.canons = [];
    this.notices = [];
    if (this.steps % LOG_EVERY_STEPS === 0 || run.finished) this.postLog();
  }

  /**
   * Diagnosis of the local car's crashes (web_view_car_state: its crash byte and respawn counter, its speed): each crash's start as the
   * step after which it shows, whether that step rolled back (a correction made the crash) and the speed in the step before it.
   */
  private crashWatch = { crash: 0, respawns: -1, speed: 0, ptr: 0 };
  readonly crashes: { tick: number; canonical: number; rollbackDepth: number; speedBefore: number; speedAfter: number }[] = [];
  private watchCrash(rollbackDepth: number) {
    const m = this.m, w = this.crashWatch;
    if (!w.ptr) w.ptr = m._malloc(9 * 4);
    (m as unknown as { _web_view_car_state(p: number): void })._web_view_car_state(w.ptr);
    const v = new Int32Array(m.HEAPU8.buffer, w.ptr, 9);
    const crash = v[1], respawns = v[4], speed = v[8];
    if (crash && !w.crash && this.crashes.length < 200)
      this.crashes.push({ tick: this.run.timeline.simulatedTick, canonical: this.run.net.session.log.last, rollbackDepth,
                          speedBefore: w.speed, speedAfter: speed });
    w.crash = crash;
    w.respawns = respawns;
    w.speed = speed;
  }

  /** Tests (RUSH_BUILD_BENCH): the build's parts measured on the newest frame, every BENCH_EVERY ticks from the setting's tick on. */
  private readonly buildBench: Record<string, number>[] = [];
  private nextBench = -1;
  private benchBuild() {
    const from = this.settings.buildBenchFrom;
    const tick = this.run.timeline.simulatedTick;
    if (from === null || tick < from || tick < this.nextBench) return;
    this.nextBench = Math.max(from, tick) + BENCH_EVERY;
    const m = this.m;
    const p = m._malloc(BENCH_FIELDS.length * 8);
    const builds = m._web_sim_build_bench(BENCH_BUILDS, p);
    const v = new Float64Array(m.HEAPU8.buffer.slice(p, p + BENCH_FIELDS.length * 8));
    m._free(p);
    if (!builds) return;
    const row: Record<string, number> = { tick, builds };
    BENCH_FIELDS.forEach((name, i) => (row[name] = Math.round((1000 * v[i]) / builds) / 1000));
    this.buildBench.push(row);
  }

  /** The datagrams: on a channel this worker owns (transferred from the page), else relayed through the page, which owns the star. */
  private readonly channels = new Map<number, RTCDataChannel>();
  private sender: DatagramSender = { send: () => false };
  private deliver: (from: number, bytes: Uint8Array) => void = () => undefined;
  private lastDatagramAt = Date.now();

  private sendRaw(to: number, bytes: Uint8Array): boolean {
    const channel = this.channels.get(to);
    if (channel && channel.readyState === 'open') {
      if (congested(channel)) {
        this.datagramsDropped++;
        return false;
      }
      channel.send(bytes as Uint8Array<ArrayBuffer>);
      return true;
    }
    const copy = bytes.slice();
    post({ type: 'send', to, bytes: copy }, [copy.buffer]);
    return true;
  }

  receive(from: number, bytes: Uint8Array) {
    if (this.networkCut) return;
    if (this.spectators.take(from, bytes, Date.now())) return;   // a spectator's link: its own reliable channel, never conditioned
    this.lastDatagramAt = Date.now();
    this.deliver(from, bytes);
  }

  /** A spectator's link closed (relayed by the page, or this worker's own channel). */
  dropWatcher(link: number) {
    this.spectators.drop(link);
  }

  adoptChannel(seat: number, linkId: number, channel: RTCDataChannel) {
    this.channels.get(seat)?.close();
    this.channels.set(seat, channel);
    channel.binaryType = 'arraybuffer';
    channel.onmessage = (e) => this.receive(seat, new Uint8Array(e.data as ArrayBuffer));
    channel.onopen = () => post({ type: 'link', seat, linkId, state: 'open' });
    channel.onclose = () => {
      if (this.channels.get(seat) === channel) this.channels.delete(seat);
      if (isSpectatorLink(seat)) this.spectators.drop(seat);
      post({ type: 'link', seat, linkId, state: 'closed' });
    };
    if (channel.readyState === 'open') post({ type: 'link', seat, linkId, state: 'open' });
  }

  /** The race's results with the seats that left (taken over or parked) marked DNF, as the match simulated on the page gives them. */
  private racerResults() {
    const run = this.run;
    if (!run.results || run.overTick === null) return run.results;
    return markLeftSeats(run.results, run.net.session.log.allEvents(), run.overTick);
  }

  /**
   * The lobby's host term. One that comes before the start (a page whose start was held up while the lobby moved the term) is kept and
   * given to the session as it starts: it must not begin hosting a term the lobby has already replaced.
   */
  lobbyHost(hostSeat: number, term: number, resumeAt: number, now: number) {
    if (this.started) this.run.net.session.lobbyHost(hostSeat, term, now, resumeAt);
    else if (!this.termBeforeStart || term >= this.termBeforeStart.term) this.termBeforeStart = { hostSeat, term, resumeAt };
  }
  private termBeforeStart: { hostSeat: number; term: number; resumeAt: number } | null = null;

  confirmHost(hostSeat: number, term: number, resumeAt: number, now: number) {
    if (this.started) this.run.net.session.confirmHost(hostSeat, term, now, resumeAt);
  }

  setPad(input: number, coast: boolean) {
    this.pad = input;
    this.coast = coast;
  }

  cutNetwork(on: boolean) {
    this.networkCut = on;
  }

  stop() {
    if (this.stopped) return;
    if (this.run) this.postLog();
    console.log(`[sim] local car crashes (tick canonical rollback-depth speed-before speed-after), respawns ${this.crashWatch.respawns}: ` +
      this.crashes.map((c) => `${c.tick}/${c.canonical}/${c.rollbackDepth}/${c.speedBefore}/${c.speedAfter}`).join(' '));
    console.log(`[sim] steps held at the rollback window (ticks): ${this.stallTicks.join(' ')}`);
    console.log(`[sim] posted frames' age (ticks 0..15+): behind the simulation ${this.frameAge.behindSim.join(' ')}; behind the clock ${this.frameAge.behindClock.join(' ')}`);
    console.log(`[sim] steps over 50 ms (tick:ms): ${this.longSteps.map(([t, ms]) => `${t}:${ms}`).join(' ')}`);
    this.stopped = true;
    this.run?.dispose();
  }

  private trackGaps(now: number) {
    const run = this.run;
    const g = this.gaps;
    const canonical = run.net.session.log.last;
    const simulated = run.timeline.simulatedTick;
    if (g.canonical < 0 && canonical < 0) g.canonicalAt = now;
    if (canonical !== g.canonical) {
      if (g.canonical >= 0) {
        this.timing.canonicalGapMaxMs = Math.max(this.timing.canonicalGapMaxMs, now - g.canonicalAt);
        if (now - g.canonicalAt > 1000) this.canonicalGaps.push({ endMs: now, ms: now - g.canonicalAt, tick: canonical });
      }
      g.canonical = canonical;
      g.canonicalAt = now;
    }
    if (simulated !== g.simulated) {
      if (g.simulated >= 0) this.timing.simulatedGapMaxMs = Math.max(this.timing.simulatedGapMaxMs, now - g.simulatedAt);
      g.simulated = simulated;
      g.simulatedAt = now;
    }
  }

  private countCost(stepMs: number, ticks: number) {
    const run = this.run;
    this.timing.stepMs += stepMs;
    this.timing.stepMsMax = Math.max(this.timing.stepMsMax, stepMs);
    this.timing.ticksPerStepMax = Math.max(this.timing.ticksPerStepMax, ticks);
    this.ticksPerStep[Math.min(40, ticks)]++;
    const heavy = stepMs > 1000 / 60;
    for (const sum of heavy ? [this.cost.all, this.cost.heavy] : [this.cost.all]) {
      sum.steps++;
      sum.stepMs += stepMs;
      for (const [k, v] of Object.entries(run.stepCost) as [keyof StepCost, number][]) sum[k] += v;
    }
    if (heavy && this.heavySteps.length < HEAVY_STEPS_KEPT)
      this.heavySteps.push({ tick: run.timeline.simulatedTick, stepMs: round2(stepMs),
        ...Object.fromEntries(Object.entries(run.stepCost).map(([k, v]) => [k, round2(v)])) });
  }

  /** The race's log fields kept here (online-page.ts MatchLog), as the page's match instance writes them (its sync()). */
  private postLog() {
    const run = this.run;
    if (!run.net) return;
    let s;
    try {
      s = run.net.session.stats;
    } catch {
      return; // no session yet
    }
    const depths: Record<string, number> = {};
    for (const rb of run.rollbacks) depths[String(rb.depth)] = (depths[String(rb.depth)] ?? 0) + 1;
    const v = this.viewCounts();
    const snaps = run.snapshots;
    post({
      type: 'log',
      log: {
        hashes: Object.fromEntries([...run.hashes].map(([t, h]) => [String(t), h])),
        rollbacks: s.rollbacks,
        maxRollbackDepth: s.maxRollbackDepth,
        rollbackDepths: depths,
        ticks: run.timeline.simulatedTick,
        ticksSimulated: run.ticksSimulated,
        overTick: run.overTick,
        results: this.racerResults(),
        hostSeat: run.net.session.hostSeat,
        term: run.net.session.epoch,
        events: run.net.session.log.allEvents(),
        desyncs: run.net.desyncs.map((d) => ({ ...d })),
        corrupted: run.corrupted,
        canonicalGaps: this.canonicalGaps,
        stallTicks: this.stallTicks,
        longSteps: this.longSteps,
        stats: { ...s, rttMs: run.net.session.rttMs, canonicalTick: run.net.session.log.last, resyncs: run.net.resyncs, ...this.timing,
                 speculated: run.net.speculated, speculationsUndone: run.net.speculationsUndone, stepsCutByBudget: run.net.stepsCutByBudget, speculationPausedSteps: run.net.speculationPausedSteps,
                 stepMsMean: Math.round(run.net.stepMsMean * 100) / 100,
                 resimTickMs: Math.round(run.net.resimTickMs * 1000) / 1000, rollbackWindow: run.net.session.rollbackWindow,
                 maxLateTicks: run.net.session.cfg.maxLateTicks, farBehind: this.farBehind,
                 steps: this.steps, framesRecorded: v.frames, framesSkipped: v.skipped, audioMixed: v.audioMixed, audioSkipped: v.audioSkipped,
                 texHits: v.texHits, texMisses: v.texMisses, texResets: v.texResets, postRaceHidden: v.postRaceHidden, frameBuildMs: v.us / 1000, hashesNotHeld: run.net.hashesNotHeld,
                 desyncsSuperseded: run.net.desyncsSuperseded, desyncsDeferred: run.net.desyncsDeferred, soundFramesDropped: this.soundFramesDropped, datagramsDropped: this.datagramsDropped, clockStepsTaken: run.net.session.clockSteps, clockPongsRejected: run.net.session.clockRejected, agreedTick: snaps.agreedTick ?? -2, agreedPromotions: snaps.agreedPromotions,
                 agreedMissed: snaps.agreedMissed, agreedDropped: snaps.agreedDropped, snapshotPeakKept: snaps.peakKept,
                 snapshotPeakUndoBytes: snaps.peakUndoBytes, snapshotPeakKeptBytes: snaps.peakKeptBytes, snapshotBytesKept: snaps.keptBytes,
                 snapshotSaves: snaps.saves, snapshotSaveMs: snaps.saveMs, snapshotRestores: snaps.restores, snapshotRestoreMs: snaps.restoreMs,
                 snapshotDeltaBytes: snaps.deltaBytes, snapshotLastPieces: snaps.lastSavePieces, simHeapBytes: this.m.HEAPU8.buffer.byteLength,
                 ...this.frameBytes() },
        heavyFrames: this.heavySteps,
        frameAge: this.frameAge,
        smooth: this.smoothStats(),
        spectators: this.spectators.summary(),
        buildBench: this.buildBench,
        cost: { all: { ...this.cost.all }, heavy: { ...this.cost.heavy },
                ticksPerFrame: Object.fromEntries([...this.ticksPerStep].map((n, i) => [String(i), n]).filter(([, n]) => n)) },
      },
    });
  }
}

/** A spectator's step simulates at most this many ticks (a catch-up runs over several steps); the last two of a step record frames. */
const WATCH_TICKS_PER_STEP = 8;
/** Before its snapshot is in, a spectator's loop looks again this often (ms). */
const WATCH_IDLE_MS = 16;

/** A spectator's snapshot as it went: the host's cost, the transfer, the inflate and the write here (ms). */
interface WatchSnapshotLog {
  tick: number;
  packedBytes: number;
  rawBytes: number;
  pieces: number;
  askedAt: number;
  firstPieceMs: number | null;
  transferMs: number | null;
  inflateMs: number;
  adoptMs: number;
}

/**
 * A spectator's race (web/online spectator; online/lib/protocol/spectate.ts): the canonical start, the timeline host's snapshot written
 * over it, then the canonical ticks only, played PlaybackClock's delay behind the newest one (no prediction, no rollback, no input, no hash
 * vote). Its frames, sound and build settings go to the page as a racer's do. The page owns the link to the host (watch-link.ts): the WATCH
 * goes out through it, the snapshot and the ticks come in through it.
 */
class WatchCore extends WorkerInstance {
  private run!: SpectatorRun;
  private readonly stream = new SpectatorStream();
  private readonly clock = new PlaybackClock();
  private started = false;
  private stopped = false;
  private adopting = false;
  private ended = false;
  private steps = 0;
  private askedAt = 0;
  private snapshot: WatchSnapshotLog | null = null;
  /** The timeline events of the ticks played (the racers' logs hold them all; these are the ones from the snapshot's tick on). */
  private readonly events: { tick: number; type: number; seat: number }[] = [];
  private readonly carsWatched: { tick: number; car: number; name: string }[] = [];
  private lastDatagramAt = Date.now();
  private seatCount = 0;
  private warmed = false;
  private helloWaiting = false;

  async init(msg: Extract<ToSim, { type: 'init' }>) {
    await this.loadInstance(msg);
    this.seatCount = msg.request.seatCount;
    this.run = new SpectatorRun({ module: this.m, onlineMatch: msg.onlineMatch });
    post({ type: 'ready', heapBytes: this.m.HEAPU8.buffer.byteLength });
  }

  begin() {
    const t0 = performance.now();
    this.slowly(() => this.run.begin());
    post({ type: 'begun', beginMs: Math.round(performance.now() - t0) });
  }

  start() {
    this.started = true;
    post({ type: 'started' });
    this.loop();
  }

  /** The renderer's warm-up a racer's instance runs before tick 0 (SpectatorRun.warmUp): its frames to the page, as a racer's. */
  warmUp(maxTicks: number, deadlineMs: number) {
    const w0 = performance.now();
    const ticks = this.slowly(() => this.run.warmUp(this.seatCount, () => this.postFrame(true), () => this.viewCounts().frames, maxTicks, deadlineMs));
    post({ type: 'warmed', ticks, textures: 0, ms: Math.round(performance.now() - w0) });
    this.warmed = true;
    if (this.helloWaiting) {
      this.helloWaiting = false;
      this.hello();
    }
  }

  /** The link to the timeline host is open (the first one, or a new host's): where this spectator is. */
  hello() {
    if (!this.warmed) {   // the WATCH waits for the warm-up: the snapshot is written over the start it leaves
      this.helloWaiting = true;
      return;
    }
    this.askedAt = Date.now();
    const bytes = this.stream.watchMessage();
    post({ type: 'send', to: -1, bytes }, [bytes.buffer]);
  }

  receive(bytes: Uint8Array) {
    if (this.ended) return;
    this.lastDatagramAt = Date.now();
    const had = this.stream.snapshot;
    this.stream.receive(bytes, Date.now(), this.run.simulatedTick);
    if (this.stream.restartNeeded && this.run.startTick >= 0) {
      this.end('THE RACE CHANGED ON ITS NEW HOST: WATCH IT AGAIN');
      return;
    }
    if (!had && this.stream.snapshot && this.run.startTick < 0 && !this.adopting) this.adopt();
  }

  /** The snapshot is whole: inflated and written over the start; the view watches the first car, and the playback starts at its tick. */
  private adopt() {
    const image = this.stream.snapshot!;
    this.adopting = true;
    readSnapshotImage(image)
      .then(({ state, inflateMs }) => {
        const t0 = performance.now();
        this.run.adopt(state);
        this.run.watch(0);
        const adoptMs = performance.now() - t0;
        const st = this.stream.stats;
        this.snapshot = {
          tick: state.tick, packedBytes: image.bytes.length, rawBytes: state.pieces.reduce((a, p) => a + p.bytes.length, 0),
          pieces: state.pieces.length, askedAt: this.askedAt,
          firstPieceMs: st.snapshotFirstAt !== null ? st.snapshotFirstAt - this.askedAt : null,
          transferMs: st.snapshotFirstAt !== null && st.snapshotDoneAt !== null ? st.snapshotDoneAt - st.snapshotFirstAt : null,
          inflateMs: round2(inflateMs), adoptMs: round2(adoptMs),
        };
        this.clock.start(state.tick, Date.now());
        this.noteCar();
        console.log(`[sim] watching from tick ${state.tick}: snapshot ${image.bytes.length} bytes (${this.snapshot.rawBytes} inflated, ` +
                    `${state.pieces.length} pieces), first piece ${this.snapshot.firstPieceMs} ms after the WATCH, sent in ` +
                    `${this.snapshot.transferMs} ms, inflated in ${this.snapshot.inflateMs} ms, written in ${this.snapshot.adoptMs} ms`);
      })
      .catch((e) => this.end(`COULD NOT JOIN THE RACE (${e instanceof Error ? e.message : String(e)})`.slice(0, 47)))
      .finally(() => (this.adopting = false));
  }

  viewCar(direction: number) {
    if (this.run.startTick < 0 || this.ended) return;
    this.run.stepCar(direction);
    this.noteCar();
  }

  private noteCar() {
    const w = this.run.watched();
    this.carsWatched.push({ tick: this.run.simulatedTick, car: w.car, name: w.name });
    console.log(`[sim] watching car ${w.car} (${w.name}, place ${w.place}, lap ${w.lap}/${w.laps}) at tick ${this.run.simulatedTick}`);
  }

  private end(reason: string) {
    if (this.ended) return;
    this.ended = true;
    console.log(`[sim] spectator: ${reason}`);
    post({ type: 'watch-ended', reason });
  }

  private loop = () => {
    if (this.stopped) return;
    try {
      this.step();
    } catch (e) {
      post({ type: 'error', message: e instanceof Error ? `${e.message}\n${e.stack ?? ''}` : String(e) });
      this.stopped = true;
      return;
    }
    let waitMs = WATCH_IDLE_MS;
    if (this.run.startTick >= 0) {
      const ahead = Math.floor(this.clock.tick) > this.run.simulatedTick && this.stream.has(this.run.simulatedTick + 1);
      waitMs = ahead ? 0 : Math.max(1, (Math.floor(this.clock.tick) + 1 - this.clock.tick) / this.clock.ticksPerMs + 0.25);
    }
    if (waitMs <= 0) queueMicrotaskTurn(this.loop);
    else setTimeout(this.loop, waitMs);
  };

  private step() {
    const run = this.run;
    const now = Date.now();
    const s0 = performance.now();
    this.slowMark = s0;
    let ticks = 0;
    if (run.startTick >= 0 && !this.ended) {
      const target = Math.floor(this.clock.update(now, this.stream.newest, this.stream.clock?.rate ?? 1));
      const from = run.simulatedTick;
      const end = Math.min(target, from + WATCH_TICKS_PER_STEP);
      for (let t = from + 1; t <= end && this.stream.has(t); t++) {
        const inputs = this.stream.inputsFor(t);
        for (const e of inputs.events as TimelineEvent[]) this.events.push({ tick: t, type: e.type, seat: e.seat });
        run.advance(inputs, t >= end - 1);
        ticks++;
        this.slowSince();
        this.pumpAudio();
      }
      this.stream.forgetThrough(run.simulatedTick);
    }
    this.postFrame(false);
    this.pumpAudio();
    const stepMs = performance.now() - s0;
    this.steps++;
    this.timing.stepMs += stepMs;
    this.timing.stepMsMax = Math.max(this.timing.stepMsMax, stepMs);
    this.timing.ticksPerStepMax = Math.max(this.timing.ticksPerStepMax, ticks);
    const at = nowPrecise();
    const adopted = run.startTick >= 0;
    post({
      type: 'step',
      clock: { tickAt: adopted ? this.clock.tick : -1, at, ticksPerMs: this.clock.ticksPerMs },
      state: {
        simulatedTick: run.simulatedTick, canonicalTick: this.stream.newest, role: 'spectator', epoch: this.stream.epoch, hostSeat: -1,
        finished: run.overTick !== null, overTick: run.overTick, results: run.results, clockOffsetMs: 0, inputDelay: 0, rttMs: 0,
        lastDatagramAt: this.lastDatagramAt, watched: adopted ? run.watched() : null, watchFrom: run.startTick,
      },
      sample: { stepMs: round2(stepMs), ticks, resimTicks: 0, resimMs: 0, rollbackDepth: null, stalled: false,
                behindTicks: round2(this.stream.newest - run.simulatedTick) },
      inputs: [],
      canons: [],
      notices: [],
      inputChanges: [],
    });
    if (this.steps % LOG_EVERY_STEPS === 0 || run.overTick !== null) this.postLog();
  }

  private postLog() {
    const run = this.run;
    const v = this.viewCounts();
    post({
      type: 'log',
      log: {
        hashes: Object.fromEntries([...run.hashes].map(([t, h]) => [String(t), h])),
        ticks: run.simulatedTick,
        ticksSimulated: run.ticksSimulated,
        overTick: run.overTick,
        results: run.results,
        term: this.stream.epoch,
        events: this.events,
        stats: { ...this.timing, steps: this.steps, canonicalTick: this.stream.newest, playbackWaits: this.clock.waits,
                 framesRecorded: v.frames, framesSkipped: v.skipped, audioMixed: v.audioMixed, audioSkipped: v.audioSkipped,
                 texHits: v.texHits, texMisses: v.texMisses, frameBuildMs: v.us / 1000, simHeapBytes: this.m.HEAPU8.buffer.byteLength,
                 ...this.frameBytes() },
        watching: { from: run.startTick, adoptedHash: run.adoptedHash, delayTicks: this.clock.delayTicks, snapshot: this.snapshot, stream: { ...this.stream.stats },
                    cars: this.carsWatched },
      },
    });
  }

  stop() {
    if (this.stopped) return;
    if (this.run) this.postLog();
    this.stopped = true;
    this.run?.dispose();
  }
}

/** Removes a folder of the instance's file system and everything in it (nothing when it is not there). */
function removeTree(m: SimModule, path: string) {
  let names: string[];
  try {
    names = m.FS.readdir(path);
  } catch {
    return;
  }
  for (const name of names) {
    if (name === '.' || name === '..') continue;
    const child = `${path}/${name}`;
    if (m.FS.isDir(m.FS.stat(child).mode)) removeTree(m, child);
    else m.FS.unlink(child);
  }
  m.FS.rmdir(path);
}

function emptyCost(): StepCost {
  return { ticks: 0, hashTicks: 0, recordedTicks: 0, tickMs: 0, hashTickMs: 0, recordedTickMs: 0, saves: 0, saveMs: 0, restoreMs: 0,
           resimTicks: 0, resimMs: 0 };
}

/** A turn of the worker's event loop without setTimeout's clamping (the datagrams and pads that came meanwhile are taken first). */
const turn = new MessageChannel();
let turnCallback: (() => void) | null = null;
turn.port1.onmessage = () => {
  const f = turnCallback;
  turnCallback = null;
  f?.();
};
function queueMicrotaskTurn(f: () => void) {
  turnCallback = f;
  turn.port2.postMessage(0);
}

let core: SimCore | null = null;
let watcher: WatchCore | null = null;
self.onmessage = (e: MessageEvent<ToSim>) => {
  const msg = e.data;
  try {
    if (msg.type === 'init') {
      // tests: the worker's wall clock as skewed as its page's (RUSH_TEST_CLOCK_MS; the harness shifts the page's)
      const skew = msg.settings?.clockSkewMs ?? 0;
      if (skew) {
        const realNow = Date.now.bind(Date);
        Date.now = () => realNow() + skew;
      }
      const made = msg.watch ? (watcher = new WatchCore()) : (core = new SimCore());
      made.init(msg).catch((err) => post({ type: 'error', message: `init: ${err instanceof Error ? err.stack : String(err)}` }));
      return;
    }
    if (watcher) {
      watchMessage(watcher, msg);
      return;
    }
    if (!core) return;
    switch (msg.type) {
      case 'begin':
        core.begin();
        break;
      case 'warm-up':
        core.warmUp(msg.maxTicks, msg.deadlineMs);
        break;
      case 'start':
        core.start(msg.now);
        break;
      case 'pad':
        core.setPad(msg.input, msg.coast);
        break;
      case 'datagram':
        core.receive(msg.from, msg.bytes);
        break;
      case 'lobby-host':
        core.lobbyHost(msg.hostSeat, msg.term, msg.resumeAt, msg.now);
        break;
      case 'confirm-host':
        core.confirmHost(msg.hostSeat, msg.term, msg.resumeAt, msg.now);
        break;
      case 'channel':
        core.adoptChannel(msg.seat, msg.linkId, msg.channel);
        break;
      case 'watcher-gone':
        core.dropWatcher(msg.link);
        break;
      case 'build-settings':
        core.setBuildSettings(msg.words);
        break;
      case 'audio':
        core.setAudio(msg.port, msg.rate, msg.sinc);
        break;
      case 'audio-interp':
        core.setAudioInterp(msg.sinc);
        break;
      case 'cut-network':
        core.cutNetwork(msg.on);
        break;
      case 'frame-buffer':
        core.returnFrameBuffer(msg.buffer);
        break;
      case 'probe-bytes':
        core.probeBytes(msg.id, msg.tick, msg.ranges);
        break;
      case 'stop':
        core.stop();
        break;
      default:
        break;
    }
  } catch (err) {
    post({ type: 'error', message: `${msg.type}: ${err instanceof Error ? err.stack : String(err)}` });
  }
};

/** A spectator's worker: the messages it takes. */
function watchMessage(w: WatchCore, msg: ToSim) {
  switch (msg.type) {
    case 'begin':
      w.begin();
      break;
    case 'start':
      w.start();
      break;
    case 'warm-up':
      w.warmUp(msg.maxTicks, msg.deadlineMs);
      break;
    case 'watch-hello':
      w.hello();
      break;
    case 'datagram':
      w.receive(msg.bytes);
      break;
    case 'view-car':
      w.viewCar(msg.direction);
      break;
    case 'build-settings':
      w.setBuildSettings(msg.words);
      break;
    case 'audio':
      w.setAudio(msg.port, msg.rate, msg.sinc);
      break;
    case 'audio-interp':
      w.setAudioInterp(msg.sinc);
      break;
    case 'frame-buffer':
      w.returnFrameBuffer(msg.buffer);
      break;
    case 'stop':
      w.stop();
      break;
    default:
      break;   // pads, host terms: a spectator has none
  }
}
