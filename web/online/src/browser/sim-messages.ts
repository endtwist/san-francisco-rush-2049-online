/**
 * The messages between the online page and its simulation worker (sim-worker.ts, worker-match.ts): an online race whose simulation,
 * rollbacks and re-simulations run in a Worker, so the page draws at the display's rate from the newest frame the worker built.
 *
 * Message passing only (no SharedArrayBuffer): a SharedArrayBuffer needs the page cross-origin isolated (COOP/COEP), which every
 * resource and API the page reaches from another origin would then have to allow; the frames are bytes the worker hands over
 * (transferred, not copied), the datagrams and pads are small.
 */
import type { MatchRequest } from '../lobby-client.js';
import type { OnlineResults } from '../online-types.js';
import type { DesyncRecord } from '../net-match.js';
import type { WatchedCar } from '../spectator-run.js';

/** What the OnlineMatchRun of the worker is made with (the page's settings, read on the page). */
export interface SimRunSettings {
  snapshotEvery: number | 'frontier';
  maxTicksPerStep: number;
  maxTicksWithFrame: number;
  /** NetMatch speculativeTicks (RUSH_SPECULATE), stepBudgetMs (RUSH_STEP_BUDGET_MS; 0: the tick counts alone). */
  speculativeTicks?: number;
  stepBudgetMs?: number;
  answerAtOnce: boolean;
  timeSync: boolean;
  /** The slowest the host runs the match's clock while a seat lags (ProtocolConfig.minRate; 1: never slower). */
  minRate: number;
  adaptiveInputDelay: boolean;
  /** The local input's delay at the start (RUSH_INPUT_DELAY; ProtocolConfig.inputDelay) and whether it is held at half the round trip
   *  (RUSH_DELAY_RTT_FLOOR=1; ProtocolConfig.inputDelayRttFloor). */
  inputDelay: number;
  inputDelayRttFloor: boolean;
  rollbackWindow: number;
  /** ProtocolConfig.adaptiveWindow (RUSH_ADAPTIVE_WINDOW=0: off) and the input delay's ceiling (RUSH_MAX_INPUT_DELAY). */
  adaptiveWindow: boolean;
  maxInputDelay: number;
  hostTimeoutMs: number;
  gatherTimeoutMs: number;
  startGraceMs: number;
  autopilot: boolean;
  testDesyncTick: number | null;
  /** Tests (RUSH_DESYNC_PROBE=1): at each of the first desync verdicts the state at its tick, for the test to compare between peers. */
  desyncProbe?: boolean;
  /** RUSH_CAR_PROBE: every frame carries every car's body state (tests). */
  carProbe: boolean;
  /** Tests: the worker's own work is stretched to this many times its length (a CPU throttle's emulation: DevTools throttles pages,
   *  not workers). 1: none. */
  slowdown: number;
  /** Tests (RUSH_BUILD_BENCH=T): from tick T on, every 600 ticks, the newest frame built 20 times over (web_sim_build_bench): the parts'
   *  mean times go to the log (buildBench). null: none. */
  buildBenchFrom: number | null;
  viewWarmup: boolean;
  /** Tests: the conditioned link (LinkConditioner), applied here to every datagram (the channels the worker owns and those relayed). */
  conditions: { delayMs: number; jitterMs: number; loss: number; seed: number } | null;
  /** Tests (RUSH_TEST_CLOCK_MS): this machine's wall clock (Date.now) runs this many ms off the true time, as two players' machines'
   *  clocks differ; the page's own Date.now is shifted by the test harness (web/test/online_e2e.mjs --clock-skew). 0: none. */
  clockSkewMs: number;
  /** Tests (RUSH_NET_TRACE=1): every step carries its StepTrace (the page keeps them with its display frames: window.rushNetTrace). */
  trace?: boolean;
}

export type ToSim =
  | {
      type: 'init';
      /** The page's compiled rush2049.wasm, the page's base URL (rush2049.js and its data bundles are fetched from it). */
      wasm: WebAssembly.Module;
      base: string;
      env: Record<string, string>;
      hostStatics: [number, number][];
      onlineMatch: Uint8Array;
      request: MatchRequest;
      seat: number;
      serverOffsetMs: number;
      settings: SimRunSettings;
      /** A spectator's race (spectator-run.ts): no seat, the canonical ticks only, from the timeline host's snapshot. */
      watch?: boolean;
    }
  /** The canonical start. */
  | { type: 'begin' }
  /** The renderer's warm-up frames (after the canonical start, once the drawing instance's build settings are in). */
  | { type: 'warm-up'; maxTicks: number; deadlineMs: number }
  /** The session's clock starts (the lobby's startAt reached on the page). */
  | { type: 'start'; now: number }
  /** The local pad (packed, START left out), read on the page once per display frame; `coast`: the race menu is open, the car coasts
   *  (a neutral pad, the drone pilot's too). */
  | { type: 'pad'; input: number; coast: boolean }
  | { type: 'datagram'; from: number; bytes: Uint8Array; at: number }
  /** A link's data channel, transferred: the worker sends and receives on it itself (no trip through the page's thread). */
  | { type: 'channel'; seat: number; linkId: number; channel: RTCDataChannel }
  /** The lobby's host term (its answer or signal), and a host check's confirmation. */
  | { type: 'lobby-host'; hostSeat: number; term: number; resumeAt: number; now: number }
  | { type: 'confirm-host'; hostSeat: number; term: number; resumeAt: number; now: number }
  /** The drawing instance's build settings (web_view_build_settings, 5 words). */
  | { type: 'build-settings'; words: Uint32Array }
  /** The sound: the AudioWorklet's port and its rate (the worker's mixer feeds the worklet itself); the resampler. */
  | { type: 'audio'; port: MessagePort; rate: number; sinc: boolean }
  | { type: 'audio-interp'; sinc: boolean }
  | { type: 'cut-network'; on: boolean }
  /** A frame message's buffer, back for the worker's next frames once the page copied the frame out (WorkerInstance.framePool). */
  | { type: 'frame-buffer'; buffer: ArrayBuffer }
  /** Tests (the desync probe): bytes of the probed state at tick `tick` ([address, length] each), and what each address is. */
  | { type: 'probe-bytes'; id: number; tick: number; ranges: [number, number][] }
  /** A spectator: its link to the timeline host is open (a first one, or a new host's): send the WATCH. */
  | { type: 'watch-hello' }
  /** A spectator: watch the next car in `direction` (+1 / -1). */
  | { type: 'view-car'; direction: number }
  /** The host: a spectator's link closed (relayed through the page). */
  | { type: 'watcher-gone'; link: number }
  | { type: 'stop' };

/** The clock the page draws by: the session's tick at `at` (the wall clock at performance.now's resolution: wall-clock.ts wallNow, ms) and its rate. */
export interface SimClock {
  tickAt: number;
  at: number;
  ticksPerMs: number;
}

/** One worker step, for the page's net stats (net-stats.ts SimStepSample) and its state. */
export interface StepSample {
  stepMs: number;
  ticks: number;
  resimTicks: number;
  resimMs: number;
  rollbackDepth: number | null;
  stalled: boolean;
  behindTicks: number;
  /** RUSH_NET_TRACE=1 only: the step in detail (StepTrace). */
  trace?: StepTrace;
}

/**
 * Tests (RUSH_NET_TRACE=1): one worker step in detail. Times are the wall clock at performance.now's resolution (wall-clock.ts), so the
 * page lines them up with its display frames.
 */
export interface StepTrace {
  /** When the step began, and its parts (ms): the protocol and the ticks (run.step), the frame's take and post. */
  at: number;
  stepMs: number;
  postMs: number;
  /** The newest tick simulated after the step, the newest canonical tick, the session's tick now (fractional). */
  simulated: number;
  canonical: number;
  tickNow: number;
  /** Ticks simulated, re-simulated, the rollback's depth (0: none), the snapshot saves and their time, the restores' time. */
  ticks: number;
  resimTicks: number;
  depth: number;
  saves: number;
  saveMs: number;
  restoreMs: number;
  /** The ticks' own time less the saves (ms), the recording ticks' (their frame's build). */
  tickMs: number;
  recordedTickMs: number;
  /** The session: its rollback window, the time sync's lag, the host's wait for late inputs (ticks), the round trip (ms), the clock offset. */
  window: number;
  simLag: number;
  maxLate: number;
  rttMs: number;
  clockOffsetMs: number;
  inputDelay: number;
  /** The speculative tick paused, the steps' mean time (ms), the worker's module memory (MB). */
  specPaused: boolean;
  stepMean: number;
  heapMB: number;
}

/** What the page follows of the session after each step (the "connection lost" notice, the race's end). */
export interface SimState {
  simulatedTick: number;
  canonicalTick: number;
  role: string;
  epoch: number;
  hostSeat: number;
  finished: boolean;
  overTick: number | null;
  results: OnlineResults | null;
  clockOffsetMs: number;
  inputDelay: number;
  rttMs: number;
  /** When a datagram last came from any peer (Date.now), on the channels the worker owns or relayed. */
  lastDatagramAt: number;
  /** A spectator: the car watched (null before the snapshot is in), and the tick its state came from (-1: none yet). */
  watched?: WatchedCar | null;
  watchFrom?: number;
}

export type FromSim =
  | { type: 'ready'; heapBytes: number }
  | { type: 'begun'; beginMs: number }
  | { type: 'warmed'; ticks: number; textures: number; ms: number }
  | { type: 'started' }
  /** A datagram to send (the page owns the WebRTC star). */
  | { type: 'send'; to: number; bytes: Uint8Array }
  /** A built frame: web_sim_take_frame's message (the drawing instance takes it as it is), with the car bodies' counters. */
  /** A built frame: its message is the first `length` bytes of `bytes`, a buffer of the worker's pool the page sends back ('frame-buffer'). */
  | { type: 'frame'; bytes: ArrayBuffer; length: number; warm: boolean; bodyCounts: Int32Array; carBodies: number[][] | null }
  /** After every step: the clock, the session's state, the step's sample and the measurement hooks' events since the last. */
  | {
      type: 'step';
      clock: SimClock;
      state: SimState;
      sample: StepSample;
      inputs: [number, number, number][];
      canons: [number, number][];
      notices: string[];
      /** The local input's changes in this step: when (wall-clock.ts wallNow, ms) and the tick it was scheduled for. */
      inputChanges: [number, number][];
    }
  /** The race's log fields the worker keeps (MatchLog's: hashes, rollbacks, ticks, stats, costs, desyncs...), every so often. */
  | { type: 'log'; log: Record<string, unknown> }
  /** A line of the game's for the page's console (the development sound trace: a worker's own console is not the page's). */
  | { type: 'print'; text: string }
  | { type: 'desync'; record: DesyncRecord; phase: 'found' | 'recovered' }
  /** Tests (the desync probe): the state after hash tick `tick` taken (its 4 KB digests per snapshot range), or why not. */
  | { type: 'probe'; tick: number; blocks: { start: number; digests: number[] }[] | null; why?: string }
  | { type: 'probe-bytes'; id: number; bytes: (number[] | null)[]; what: string[] }
  /** A transferred channel's state (StarTransport.channelState). */
  | { type: 'link'; seat: number; linkId: number; state: 'open' | 'closed' }
  /** The venue's tables for the drawing instance, before the venue's first frame. */
  | { type: 'venue'; tables: VenueTables }
  | { type: 'rumble'; on: number }
  /** A spectator cannot go on (the snapshot could not be taken, or the timeline it played was replaced): the page leaves the race. */
  | { type: 'watch-ended'; reason: string }

  | { type: 'error'; message: string };

/** The track paths and the paint table go with the first frame of a venue (bytes the drawing instance takes once). */
export interface VenueTables {
  venue: number;
  trackPaths: ArrayBuffer;
  paintColors: Uint32Array;
}
