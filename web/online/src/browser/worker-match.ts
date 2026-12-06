/**
 * An online race simulated in a Worker (sim-worker.ts) and drawn on the page: the page's half.
 *
 * The page keeps what needs the page: the WebRTC star (and the test link conditioner), the lobby (host terms, the race's results and
 * net stats), the "connection lost" notice, the pad, and the drawing instance (RUSH_MATCH_INSTANCE=view: the app on the match canvas,
 * no game of its own). Each display frame it hands the drawing instance the frames the worker built since the last one
 * (web_view_put_frame, web_view_take_frame: the newest two make the pair the draw interpolates) and draws at the session's clock, which
 * the worker's last step gave. A long re-simulation or a frame's build in the worker never holds a display frame; the page's frames
 * stay at the display's rate whatever the simulation costs, as long as the worker keeps up with the clock.
 *
 * The match simulated on the page (online-page.ts MatchInstance) stays for ?RUSH_SIM_WORKER=0, the desync digests
 * (RUSH_DEBUG_DIGEST_TICK) and the sound's capture (RUSH_AUDIO_CAPTURE=1).
 *
 * A spectator's race (`watch`: WATCH RACE in the room lobby, a player with no seat in the running race; online/lib/protocol/spectate.ts)
 * runs the same way, with the worker's WatchCore: no star but one link to the timeline host (watch-link.ts), which the page follows to a
 * new host through the lobby's host term when it goes quiet; no pad but left / right, which switch the watched car; the race menu's BACK TO
 * LOBBY. At the race's end its results go to ONLINE RESULTS as a racer's do, and nothing goes to the lobby.
 */
import { wallAt, wallNow } from './wall-clock.js';
import type { MatchRequest, LobbyClient } from '../lobby-client.js';
import type { LobbyScreensHost } from '../screens-host.js';
import { SignalChannel } from '../signalling.js';
import { StarTransport, type SeatPlayer } from '../star-transport.js';
import { iceServers } from '../turn.js';
import type { DatagramSender } from '../net-match.js';
import { PageNetStats } from './net-stats-page.js';
import { ConnectionLostNotice, NOTICE_AFTER_MS } from './connection-lost.js';
import { RaceMenu, withoutPause, type RaceMenuState } from './race-menu.js';
import type { LocalPad } from './local-pad.js';
import type { AppModule, CarBodyCounts, MatchLog, PageState, RushApp } from './online-page.js';
import { deviceBench } from './device-bench.js';
import type { FromSim, SimClock, SimRunSettings, SimState, StepTrace, ToSim, VenueTables } from './sim-messages.js';
import { WatchLink } from '../watch-link.js';
import { SPECTATOR_LINK_BASE, isSpectatorLink } from '../../../../online/lib/protocol/spectate.js';

/** The drawing instance's exports beyond the match instance's (web/src/web_frame_transfer.c, web_main.c). */
interface ViewModule extends AppModule {
  _web_view_put_frame(msgPtr: number, len: number): number;
  _web_view_keep_texels(msgPtr: number, len: number): void;
  _web_view_take_frame(): void;
  _web_frame_header_words(): number;
  _web_view_build_settings(outPtr: number): void;
  _web_view_set_track_paths(inPtr: number): void;
  _web_view_set_paint_colors(inPtr: number): void;
}

/** Where things are in a frame message's header (web_frame_transfer.c W_*). */
const HEADER = { tick: 5, eyes: 13, carCount: 25, cars: 26, carState: 90, texelsFlush: 99 } as const;

/**
 * Tests (RUSH_NET_TRACE=1, window.rushNetTrace): every display frame and every worker step of the race, for the start's and the frame
 * pacing's measures (web/test/net_trace.mjs). A display frame is the row TRACE_FRAME_COLUMNS names; the steps are the worker's StepTrace.
 */
export const TRACE_FRAME_COLUMNS = ['at', 'intervalMs', 'workMs', 'putMs', 'putFrames', 'drawMs', 'cur', 'prev', 'factor', 'present',
  'eyeX', 'eyeY', 'eyeZ', 'localX', 'localY', 'localZ', 'remoteX', 'remoteY', 'remoteZ', 'camera', 'jsHeapMB'] as const;
export interface NetTrace {
  columns: readonly string[];
  frames: number[][];
  steps: StepTrace[];
  /** Main-thread tasks over 50 ms (PerformanceObserver 'longtask'): [start (wall ms), duration ms]. */
  longTasks: number[][];
  /** The tick 0's wall time (the session's clock: the worker's first step's tick at its time). */
  tick0At: number | null;
}
const TRACE_FRAMES_MAX = 60 * 60 * 6;
const LINGER_MS = 3000;
/**
 * The input delay's ceiling (ticks): the local car answers its pad within this many ticks at any round trip; a longer trip is taken by
 * deeper rollbacks (the adaptive window) and the host's longer wait for the late input, not by a later car.
 */
export const MAX_INPUT_DELAY = 3;
/**
 * The input delay a race starts with (ticks): none, the local pad reaches the local car in the tick it is read, at any round trip. The
 * host waits for a late seat's input (maxLateTicksAdaptive) and the other peers predict it, so the round trip goes into their rollbacks
 * (eased: race/car_view_smooth.h), not into this player's controls. Only a seat whose inputs still reach the host past its wait raises
 * its delay, up to MAX_INPUT_DELAY.
 */
export const INPUT_DELAY = 0;
/**
 * Ticks per worker step at most (per 60 Hz frame: NetMatch scales them for a slower worker), and in a step that builds the frame. The worker
 * has its own thread: a step that re-simulates a deep rollback whole delays only its own next step, where spreading it over steps put the
 * newest frame (the local car) a step or more behind for every rollback past 4 ticks (at 150 ms and over, nearly every step). A re-simulated
 * tick costs ~0.3 ms (the view off), so a whole rollback window's (40) is ~13 ms.
 */
const MAX_TICKS_PER_STEP = 48;
const MAX_TICKS_WITH_FRAME = 48;
/** NetMatch speculativeTicks (RUSH_SPECULATE): the newest frame shows the target's own state, a tick sooner (a tick simulated past it). */
const SPECULATIVE_TICKS = 1;
/** NetMatch stepBudgetMs (RUSH_STEP_BUDGET_MS, 0: the tick counts alone): a worker step simulates what fits in ~12 ms, a deeper rollback
 *  spreads over the steps after it (a loaded machine, ~2.5 ms a re-simulated tick, spreads like the 8-tick steps did). */
const STEP_BUDGET_MS = 12;
/** The slowest match clock (RUSH_MIN_RATE): 5 % slower than real time at most, a pitch the sound takes without notice. */
const DEFAULT_MIN_RATE = 0.95;
/** The renderer's warm-up before tick 0: up to this many of the race's first ticks, ending this long before tick 0 at the latest. */
const WARM_UP_TICKS = 120;
const WARM_UP_MARGIN_MS = 400;
const FRAMES_KEPT = 8;
/** The draw clock (WorkerMatch.presentTick): the share of its difference to the session's clock taken each frame, and the difference taken at once. */
const PRESENT_SLEW = 0.1;
const PRESENT_SNAP_TICKS = 6;
const GRACE_BANDS = 4;
/** The longest the page waits for the worker's last log after asking it to stop. */
const STOP_WAIT_MS = 500;
/** Now on the wall clock at performance.now's resolution, as the worker reads it (wall-clock.ts). */
const nowPrecise = wallNow;
/** A spectator: its link to the host quiet this long, it asks the lobby for the host term (a host change, the race's end). */
const WATCH_QUIET_MS = 3000;
/** ... and gives up after this long with no word from any host. */
const WATCH_GIVE_UP_MS = 20000;

/** What the page hands the worker match (online-page.ts startOnlinePage's state). */
export interface WorkerMatchContext {
  app: RushApp;
  settings: Record<string, string>;
  page: PageState;
  host: LobbyScreensHost;
  client: LobbyClient;
  pad: LocalPad;
  screensCanvas: HTMLCanvasElement;
  hostStatics: [number, number][];
  carBodyCounts: CarBodyCounts[];
  carProbeEvery: number;
  carProbeSamples: unknown[];
  shotCars: Record<string, unknown>;
  slowDeviceBenchMs: number;
  requestCapture(m: AppModule, carState?: () => unknown): void;
  /** A test asked for a capture of the next frame drawn. */
  capturePending(): boolean;
  fail(e: unknown): void;
  backToScreens(): void;
}

/** A frame the worker built, as the page keeps it until it is drawn. */
interface PendingFrame {
  /** The message: the first `length` bytes of `bytes` (a buffer of the worker's pool, sent back once the frame is copied out). */
  bytes: ArrayBuffer;
  length: number;
  tick: number;
  cars: Float32Array;
  carState: Int32Array;
  bodyCounts: Int32Array;
  carBodies: number[][] | null;
}

export class WorkerMatch {
  module: ViewModule | null = null;
  onScreen = false;
  private worker: Worker | null = null;
  private readonly canvas: HTMLCanvasElement;
  private transport: StarTransport | null = null;
  private sender: DatagramSender | null = null;
  private readonly log: MatchLog;
  private clock: SimClock | null = null;
  private state: SimState | null = null;
  private pending: PendingFrame[] = [];
  /** The local input's changes not displayed yet: when, and the tick each was scheduled for. */
  private readonly inputChanges: [number, number][] = [];
  /** The cars of the last frames handed to the drawing instance, by tick (the net stats' shown cars). */
  private readonly framedCars = new Map<number, Float32Array>();
  private shownCarState: Int32Array | null = null;
  /** RUSH_NET_TRACE=1: the race's display frames and steps (window.rushNetTrace), and the eyes of the framed ticks (view 0's). */
  private trace: NetTrace | null = null;
  /** The warm-up's first frame (holdStartFrame), and the time (Date.now) past which a warm-up frame is no longer drawn. */
  private startFrame: ArrayBuffer | null = null;
  private warmUpDeadline = Infinity;
  private readonly framedEyes = new Map<number, Float32Array>();
  private tracePut = { ms: 0, frames: 0 };
  private traceLastVsync: number | null = null;
  private bodyCountsNow: Int32Array | null = null;
  private bodyCounts: CarBodyCounts | null = null;
  private carBodiesNow: number[][] | null = null;
  private buildSettings = new Uint32Array(5);
  private netStats: PageNetStats | null = null;
  private netStatsSent = false;
  private notice: ConnectionLostNotice | null = null;
  /** START / Escape: the race menu over the running race (an online race never pauses); its car coasts while it is open. */
  private menu: RaceMenu | null = null;
  raceMenuState(): RaceMenuState | null {
    return this.menu?.state ?? null;
  }
  private frames = 0;
  private finishedAt = 0;
  private lastFrameAt = 0;
  private canonicalSeen = -1;
  private canonicalChangedAt = 0;
  private lastDatagramAt = 0;
  private hostCutOff = false;
  private lobbyProbe = { at: 0, pending: false };
  private lobbyAsk: Promise<void> | null = null;
  private networkCut = false;
  private closed = false;
  private audioSinc: boolean | null = null;
  private readonly waiters = new Map<string, (m: FromSim) => void>();
  private stopped: (() => void) | null = null;
  private workerStopped = false;
  private readonly frameWork = new Uint32Array(401);
  private readonly timing = { drawMs: 0, drawMsMax: 0, putMs: 0, framesPut: 0, framesDropped: 0 };

  /** A spectator's link to the timeline host, the host it links to and its term (watch mode). */
  private watchLink: WatchLink | null = null;
  private watchHost = { seat: -1, term: 0 };
  private watchProbe = { at: 0, pending: false };
  /** The spectator's car switch (left / right) last frame, and whether its first frame has taken the screen. */
  private lastSideways = 0;

  constructor(
    private readonly ctx: WorkerMatchContext,
    private readonly onlineMatch: Uint8Array,
    private readonly request: MatchRequest,
    /** A spectator's race (WATCH RACE): the page has no seat in it. */
    private readonly watch = false,
  ) {
    ctx.page.phase = 'starting';
    const seat = watch ? -1 : ctx.host.state.match.your_seat;
    this.log = {
      matchId: request.matchId, raceNo: request.raceNo, seat, hostSeat: request.hostSeat, hashes: {}, rollbacks: 0, maxRollbackDepth: 0,
      rollbackDepths: {}, ticks: -1, ticksSimulated: 0, overTick: null, results: null, notices: [], linkStates: {}, frames: 0,
      pixelHashes: {}, term: 0, hostChanges: [], events: [], canonicalGaps: [], beginMs: 0, lateMs: 0, stats: {}, desyncs: [],
      corrupted: null, connectionLost: { timesShown: 0, shownMs: 0, shown: false, left: false }, prewarmMs: 0, cpuBenchMs: 0,
      leftRace: false,
    };
    ctx.page.matches.push(this.log);
    if (ctx.settings.RUSH_DESYNC_PROBE === '1') {
      // tests (the desync probe): the states the worker took at desync verdicts' ticks, for online_e2e to compare between the pages
      Object.assign(ctx.page as unknown as Record<string, unknown>, {
        probes: () => Object.fromEntries(this.probes),
        probeBytes: (tick: number, ranges: [number, number][]) =>
          new Promise((resolve) => {
            const id = ++this.probeAsked;
            this.probeAnswers.set(id, resolve);
            this.post({ type: 'probe-bytes', id, tick, ranges });
          }),
      });
    }
    const screens = ctx.screensCanvas;
    this.canvas = document.createElement('canvas');
    this.canvas.width = screens.width;
    this.canvas.height = screens.height;
    this.canvas.className = screens.className;
    this.canvas.tabIndex = 0;
    ctx.app.sizeCanvas(this.canvas);
    this.canvas.style.display = 'none';
    screens.after(this.canvas);
    (watch ? this.startWatching() : this.start()).catch((e) => {
      ctx.fail(e);
      void this.close();
    });
  }

  /** Tests (the desync probe): the worker's probes by tick (4 KB digests per range, or why there is none), and the answers awaited. */
  private readonly probes = new Map<number, { start: number; digests: number[] }[] | string | null>();
  private readonly probeAnswers = new Map<number, (v: unknown) => void>();
  private probeAsked = 0;

  cutNetwork(on = true) {
    this.networkCut = on;
    this.post({ type: 'cut-network', on });
    console.log(on ? '[online] test: the network is cut' : '[online] test: the network is back');
  }

  private post(m: ToSim, transfer: Transferable[] = []) {
    this.worker?.postMessage(m, transfer);
  }

  /** The next message of this type from the worker. */
  private next<T extends FromSim['type']>(type: T): Promise<Extract<FromSim, { type: T }>> {
    return new Promise((resolve) => this.waiters.set(type, resolve as (m: FromSim) => void));
  }

  private runSettings(): SimRunSettings {
    const s = this.ctx.settings;
    return {
      snapshotEvery: s.RUSH_SNAPSHOT_EVERY ? Number(s.RUSH_SNAPSHOT_EVERY) : 'frontier',
      maxTicksPerStep: Number(s.RUSH_MAX_TICKS_PER_FRAME || MAX_TICKS_PER_STEP),
      maxTicksWithFrame: Number(s.RUSH_MAX_TICKS_WITH_FRAME || MAX_TICKS_WITH_FRAME),
      speculativeTicks: Number(s.RUSH_SPECULATE ?? SPECULATIVE_TICKS),
      stepBudgetMs: Number(s.RUSH_STEP_BUDGET_MS ?? STEP_BUDGET_MS),
      answerAtOnce: s.RUSH_NET_ANSWER_AT_ONCE !== '0',
      timeSync: s.RUSH_TIME_SYNC !== '0',
      minRate: Number(s.RUSH_MIN_RATE || DEFAULT_MIN_RATE),
      adaptiveInputDelay: s.RUSH_ADAPTIVE_DELAY !== '0',
      inputDelay: Number(s.RUSH_INPUT_DELAY ?? INPUT_DELAY),
      inputDelayRttFloor: s.RUSH_DELAY_RTT_FLOOR === '1',
      rollbackWindow: Number(s.RUSH_ROLLBACK_WINDOW || 8),
      adaptiveWindow: s.RUSH_ADAPTIVE_WINDOW !== '0',
      maxInputDelay: Number(s.RUSH_MAX_INPUT_DELAY || MAX_INPUT_DELAY),
      hostTimeoutMs: Number(s.RUSH_HOST_TIMEOUT_MS || 1200),
      gatherTimeoutMs: Number(s.RUSH_GATHER_TIMEOUT_MS || 1500),
      startGraceMs: Number(s.RUSH_START_GRACE_MS || 6000),
      autopilot: s.RUSH_ONLINE_AUTOPILOT === '1',
      testDesyncTick: s.RUSH_TEST_DESYNC_TICK ? Number(s.RUSH_TEST_DESYNC_TICK) : null,
      desyncProbe: s.RUSH_DESYNC_PROBE === '1',
      carProbe: this.ctx.carProbeEvery > 0,
      slowdown: Number(s.RUSH_SIM_SLOWDOWN || 1),
      buildBenchFrom: s.RUSH_BUILD_BENCH ? Number(s.RUSH_BUILD_BENCH) : null,
      viewWarmup: s.RUSH_VIEW_WARMUP !== '0',
      clockSkewMs: Number(s.RUSH_TEST_CLOCK_MS || 0),
      trace: s.RUSH_NET_TRACE === '1',
      conditions: Number(s.RUSH_NET_DELAY_MS || 0) > 0 || Number(s.RUSH_NET_JITTER_MS || 0) > 0 || Number(s.RUSH_NET_LOSS || 0) > 0
        ? { delayMs: Number(s.RUSH_NET_DELAY_MS || 0), jitterMs: Number(s.RUSH_NET_JITTER_MS || 0), loss: Number(s.RUSH_NET_LOSS || 0),
            seed: 2049 + this.log.seat }
        : null,
    };
  }

  private async start() {
    const { app, settings, host, client } = this.ctx;
    const request = this.request;
    const seat = this.log.seat;
    console.log(`[online] match ${request.matchId}: seat ${seat} of ${request.seatCount}, host seat ${request.hostSeat} (simulated in a worker)`);
    this.log.cpuBenchMs = await deviceBench(app, this.ctx.slowDeviceBenchMs);
    // the page's settings the instances take: RUSH_GHOSTING, RUSH_SOUND_TRACE=1 (development: the worker's game logs every sound it
    // starts, gcb_match.c sound_trace), RUSH_SMOOTH=0 (view only: the other cars drawn as simulated, race/car_view_smooth.h),
    // RUSH_RECORD_AT_SUBMIT=0 (frames recorded at the gfx task's start, 2-3 ticks later: web_main.c) and RUSH_VIEW_EXTRAPOLATE /
    // RUSH_VIEW_LEAD (ticks: how far the drawing may carry the newest frame on, and how far ahead it draws: Rush2049-Win/src/hle.c)
    const passed: Record<string, string> = {};
    for (const key of ['RUSH_GHOSTING', 'RUSH_SOUND_TRACE', 'RUSH_SMOOTH', 'RUSH_RECORD_AT_SUBMIT', 'RUSH_VIEW_EXTRAPOLATE', 'RUSH_VIEW_LEAD']) if (settings[key]) passed[key] = settings[key];
    // the worker's instance and the drawing instance load side by side
    this.worker = new Worker('sim-worker.js');
    this.worker.onmessage = (e: MessageEvent<FromSim>) => this.onMessage(e.data);
    this.worker.onerror = (e) => this.ctx.fail(new Error(`simulation worker: ${e.message}`));
    const wasm = await app.compiledModule();
    const ready = this.next('ready');
    this.post({
      type: 'init', wasm, base: new URL('.', document.baseURI).href,
      env: { RUSH_MATCH_INSTANCE: 'sim', ...passed },
      hostStatics: this.ctx.hostStatics, onlineMatch: this.onlineMatch, request, seat, serverOffsetMs: host.localMinusServerMs,
      settings: this.runSettings(),
    });
    const m = (await app.createInstance({
      canvas: this.canvas, env: { RUSH_MATCH_INSTANCE: 'view', ...passed }, label: 'match', pak: false, inheritSettings: false,
    })) as ViewModule;
    this.module = m;
    await ready;
    // a key goes to the worker as it is pressed or let go, not at the next display frame (up to a frame sooner on the car; a gamepad,
    // which has no events, is read every display frame as before)
    window.addEventListener('keydown', this.padNow);
    window.addEventListener('keyup', this.padNow);
    // the transport first: its signalling runs while the worker's canonical start runs
    const players: SeatPlayer[] = request.seats
      .filter((s) => (s.kind === 'human' || s.kind === 'parked') && s.playerId)
      .map((s) => ({ seat: s.seat, playerId: s.playerId! }));
    const ice = settings.RUSH_ICE === 'none' ? [] : (await iceServers(client)).iceServers;
    // the datagrams go to the worker: the links' channels themselves where the browser can transfer them (Chromium), so a busy page
    // thread holds none of them; else each one through this page (?RUSH_CHANNEL_IN_WORKER=0: always through the page). The test link
    // conditioner runs in the worker, on both paths.
    let transferChannels = settings.RUSH_CHANNEL_IN_WORKER !== '0';
    const transport = new StarTransport({
      signal: new SignalChannel(client, request.roomId, { waitMs: 2000 }),
      selfSeat: seat,
      hostSeat: request.hostSeat,
      players,
      iceServers: ice,
      ...(settings.RUSH_ICE === 'relay' ? { iceTransportPolicy: 'relay' as const } : {}),
      matchId: request.matchId,
      onHostTerm: (t) => this.hostTerm(t.hostSeat, t.term, t.resumeAt, 'lobby signal'),
      onMessage: (from, bytes) => {
        if (this.networkCut) return;
        this.lastDatagramAt = Date.now();
        const copy = bytes.slice();
        this.post({ type: 'datagram', from, bytes: copy, at: Date.now() }, [copy.buffer]);
      },
      onLinkState: (s, state, reason) => {
        if (isSpectatorLink(s)) {
          if (state === 'closed') this.post({ type: 'watcher-gone', link: s });
          console.log(`[online] spectator link ${s - SPECTATOR_LINK_BASE}: ${state}${reason ? ` - ${reason}` : ''}`);
          return;
        }
        this.log.linkStates[String(s)] = state;
        const errors = this.transport?.errors.length ? ` (transport errors: ${this.transport.errors.join('; ')})` : '';
        console.log(`[online] link to seat ${s}: ${state}${reason ? ` - ${reason}` : ''}${errors}`);
      },
      adoptChannel: (s, channel, linkId) => {
        if (!transferChannels || !this.worker) return false;
        try {
          const message: ToSim = { type: 'channel', seat: s, linkId, channel: channel as unknown as RTCDataChannel };
          this.worker.postMessage(message, [channel as unknown as Transferable]);
          return true;
        } catch (e) {
          console.log(`[online] the links stay on the page (a data channel cannot move to the worker here: ${e})`);
          transferChannels = false;
          return false;
        }
      },
    });
    this.transport = transport;
    this.sender = { send: (to, bytes) => transport.send(to, bytes) };
    await transport.start();
    const begun = this.next('begun');
    this.post({ type: 'begin' });
    this.log.beginMs = (await begun).beginMs;
    console.log(`[online] canonical start in ${this.log.beginMs} ms`);
    // the renderer is made only now (its look, its view detail), and the worker builds with its settings from the warm-up on, as the
    // match simulated on the page does (its renderer is made by the warm-up's first draw)
    m._web_match_frame(0);
    this.sendBuildSettings();
    if (settings.RUSH_VIEW_WARMUP !== '0') {
      const warmed = this.next('warmed');
      // the race's fade-in (its first WARM_UP_TICKS): the renderer meets those textures here, not in the race (a slow machine's file
      // loads held its first frames 100-400 ms each), as long as there is time before tick 0
      const deadlineMs = request.startAt + host.localMinusServerMs - WARM_UP_MARGIN_MS;
      this.warmUpDeadline = deadlineMs;
      this.post({ type: 'warm-up', maxTicks: WARM_UP_TICKS, deadlineMs });
      const w = await warmed;
      this.warmUpDeadline = Infinity;
      this.log.prewarmMs = w.ms;
      console.log(`[online] renderer warmed up before tick 0 in ${w.ms} ms (${w.ticks} ticks, ${w.textures} textures)`);
      this.holdStartFrame();
    }
    const linkDeadline = Date.now() + 15000;
    while (Date.now() < linkDeadline && !transport.remoteSeats().every((s) => transport.linkState(s) === 'open'))
      await new Promise((r) => setTimeout(r, 50));
    const startLocal = request.startAt + host.localMinusServerMs;
    // tests (RUSH_TEST_LATE_START_MS): this page starts that much after tick 0, as a page whose start-up ran long does
    const lateStart = startLocal + Number(settings.RUSH_TEST_LATE_START_MS || 0);
    while (Date.now() < lateStart) await new Promise((r) => setTimeout(r, 10));
    this.log.lateMs = Date.now() - startLocal;
    this.onScreen = true;
    this.ctx.screensCanvas.style.display = 'none';
    this.canvas.style.display = '';
    const started = this.next('started');
    this.post({ type: 'start', now: Date.now() });
    await started;
    const shown = {
      frameClock: (): [number, number, number] | null => {
        if (!m._web_view_frame_clock) return null;
        const p = m._web_malloc(32);
        m._web_view_frame_clock(p);
        const c = new Float64Array(m.HEAPU8.buffer, p, 4);
        const out: [number, number, number] = [c[0], c[1], c[2]];
        m._web_free(p);
        return out;
      },
      carsAt: (tick: number) => this.framedCars.get(tick) ?? null,
      localCar: () => (this.shownCarState ? this.shownCarState[0] : -1),
    };
    this.netStats = new PageNetStats(shown, transport, () => ({ role: this.state?.role ?? 'peer', hostSeat: this.state?.hostSeat ?? -1 }),
      settings.RUSH_NETSTATS === '1');
    if (settings.RUSH_NET_TRACE === '1') {
      const trace: NetTrace = { columns: TRACE_FRAME_COLUMNS, frames: [], steps: [], longTasks: [], tick0At: null };
      this.trace = trace;
      this.tracePut = { ms: 0, frames: 0 };
      (window as unknown as { rushNetTrace: NetTrace }).rushNetTrace = trace;
      try {
        new PerformanceObserver((list) => {
          for (const e of list.getEntries()) trace.longTasks.push([Math.round(wallAt(e.startTime)), Math.round(e.duration)]);
        }).observe({ type: 'longtask', buffered: false });
      } catch { /* no long task timing */ }
    }
    this.canonicalChangedAt = Date.now();
    this.lastDatagramAt = Date.now();
    this.notice = new ConnectionLostNotice(document.body, () => void this.leave('connection lost'));
    this.menu = new RaceMenu(document.body, {
      openSettings: () => (window as unknown as { RushSite?: { openSettings(): void } }).RushSite?.openSettings(),
      settingsOpen: () => !(document.getElementById('settings')?.hidden ?? true),
      leave: () => void this.leave('left'),
      available: () => !this.notice?.shown && !this.finishedAt,
    });
    app.audioAttach(null);
    app.audioWorkerFeed((port, rate, sinc) => {
      this.audioSinc = sinc;
      this.post({ type: 'audio', port, rate, sinc }, [port]);
    });
    this.ctx.page.phase = 'racing';
    console.log(`[online] racing (${this.log.lateMs} ms after tick 0)`);
    requestAnimationFrame((at) => this.frame(at));
  }

  /**
   * A spectator's race: the worker's instance begins the match as every peer did; meanwhile the link to the timeline host (the lobby's host
   * term now) comes up and the WATCH goes out. The match canvas takes the screen with the first frame after the snapshot.
   */
  private async startWatching() {
    const { app, settings, client } = this.ctx;
    const request = this.request;
    this.log.watching = { from: -1 };
    this.worker = new Worker('sim-worker.js');
    this.worker.onmessage = (e: MessageEvent<FromSim>) => this.onMessage(e.data);
    this.worker.onerror = (e) => this.ctx.fail(new Error(`simulation worker: ${e.message}`));
    const wasm = await app.compiledModule();
    const ready = this.next('ready');
    this.post({
      type: 'init', watch: true, wasm, base: new URL('.', document.baseURI).href,
      env: { RUSH_MATCH_INSTANCE: 'sim' },
      hostStatics: this.ctx.hostStatics, onlineMatch: this.onlineMatch, request, seat: -1, serverOffsetMs: this.ctx.host.localMinusServerMs,
      settings: this.runSettings(),
    });
    const m = (await app.createInstance({
      canvas: this.canvas, env: { RUSH_MATCH_INSTANCE: 'view' }, label: 'match', pak: false, inheritSettings: false,
    })) as ViewModule;
    this.module = m;
    await ready;
    const now = await client.getMatch(request.roomId).catch(() => null);
    if (!now?.match || now.match.matchId !== request.matchId) {
      await this.endWatching('THE RACE IS OVER');
      return;
    }
    this.watchHost = { seat: now.hostTerm?.hostSeat ?? request.hostSeat, term: now.hostTerm?.term ?? 0 };
    this.log.hostSeat = this.watchHost.seat;
    console.log(`[online] watching match ${request.matchId}: host seat ${this.watchHost.seat} (term ${this.watchHost.term})`);
    const ice = settings.RUSH_ICE === 'none' ? [] : (await iceServers(client)).iceServers;
    this.watchLink = new WatchLink({
      signal: new SignalChannel(client, request.roomId, { waitMs: 2000 }),
      matchId: request.matchId,
      hostPlayerId: this.playerOfSeat(this.watchHost.seat),
      iceServers: ice,
      ...(settings.RUSH_ICE === 'relay' ? { iceTransportPolicy: 'relay' as const } : {}),
      onOpen: () => {
        console.log(`[online] spectator link to seat ${this.watchHost.seat}: open`);
        this.lastDatagramAt = Date.now();
        this.post({ type: 'watch-hello' });
      },
      onMessage: (bytes) => {
        this.lastDatagramAt = Date.now();
        const copy = bytes.slice();
        this.post({ type: 'datagram', from: this.watchHost.seat, bytes: copy, at: Date.now() }, [copy.buffer]);
      },
      onClose: (reason) => console.log(`[online] spectator link to seat ${this.watchHost.seat}: closed - ${reason}`),
    });
    this.sender = { send: (_to, bytes) => this.watchLink?.send(bytes) ?? false };
    this.lastDatagramAt = Date.now();
    this.watchLink.start();
    const begun = this.next('begun');
    this.post({ type: 'begin' });
    this.log.beginMs = (await begun).beginMs;
    console.log(`[online] canonical start in ${this.log.beginMs} ms (spectator)`);
    m._web_match_frame(0);
    this.sendBuildSettings();
    // the racers' warm-up (the race's first ticks, then back to the start): the view zone as theirs, which the host's state points into
    const warmed = this.next('warmed');
    this.post({ type: 'warm-up', maxTicks: WARM_UP_TICKS, deadlineMs: Date.now() + 20000 });
    const w = await warmed;
    this.log.prewarmMs = w.ms;
    console.log(`[online] spectator warm-up: ${w.ticks} ticks in ${w.ms} ms`);
    // the sound as a racer's: the mixer started before the race's ticks run here (its state is the game's, as every racer's)
    app.audioAttach(null);
    app.audioWorkerFeed((port, rate, sinc) => {
      this.audioSinc = sinc;
      this.post({ type: 'audio', port, rate, sinc }, [port]);
    });
    const started = this.next('started');
    this.post({ type: 'start', now: Date.now() });
    await started;
    this.menu = new RaceMenu(document.body, {
      spectating: true,
      openSettings: () => (window as unknown as { RushSite?: { openSettings(): void } }).RushSite?.openSettings(),
      settingsOpen: () => !(document.getElementById('settings')?.hidden ?? true),
      leave: () => void this.endWatching(''),
      available: () => this.onScreen && !this.finishedAt,
    });
    this.ctx.page.phase = 'racing';
    requestAnimationFrame((at) => this.frame(at));
  }

  /** The player id of a human seat of the match. */
  private playerOfSeat(seat: number): string {
    const p = this.request.seats.find((s) => s.seat === seat)?.playerId;
    if (!p) throw new Error(`seat ${seat} has no player in match ${this.request.matchId}`);
    return p;
  }

  /**
   * A spectator's link to the host has been quiet for WATCH_QUIET_MS: the lobby says whether the race goes on and on which host. A new host
   * (a host change) gets a new offer and the WATCH; the same host, a link that closed, gets a new offer too. A race no longer running, or
   * no word from any host for WATCH_GIVE_UP_MS, ends the watching (unless the race already ended here).
   */
  private followWatchHost(now: number) {
    const probe = this.watchProbe;
    if (!this.watchLink || this.finishedAt || probe.pending || now - this.lastDatagramAt < WATCH_QUIET_MS || now - probe.at < 1000) return;
    probe.pending = true;
    probe.at = now;
    this.ctx.client
      .getMatch(this.request.roomId)
      .then(async (r) => {
        if (this.closed || this.finishedAt) return;
        if (!r.match || r.match.matchId !== this.request.matchId || r.phase !== 'racing') {
          await this.endWatching('THE RACE IS OVER');
          return;
        }
        const t = r.hostTerm;
        if (t && (t.term > this.watchHost.term || t.hostSeat !== this.watchHost.seat)) {
          console.log(`[online] spectator: the host moved to seat ${t.hostSeat} (term ${t.term})`);
          this.log.hostChanges.push({ atTick: this.state?.simulatedTick ?? -1, atMs: Date.now(), term: t.term, hostSeat: t.hostSeat, how: 'spectator' });
          this.watchHost = { seat: t.hostSeat, term: t.term };
          this.log.hostSeat = t.hostSeat;
          this.lastDatagramAt = Date.now();
          this.watchLink?.setHost(this.playerOfSeat(t.hostSeat));
        } else if (Date.now() - this.lastDatagramAt > WATCH_GIVE_UP_MS) {
          await this.endWatching('LOST THE RACE');
        } else if (this.watchLink?.state === 'closed') {
          this.watchLink.setHost(this.playerOfSeat(this.watchHost.seat));
        }
      })
      .catch((e: Error) => console.warn(`[online] spectator: the lobby's host term: ${e.message}`))
      .finally(() => (probe.pending = false));
  }

  /** The spectator stops watching (BACK TO LOBBY, or the race cannot be followed): back to the room lobby, `status` on its line. */
  private async endWatching(status: string) {
    if (this.closed) return;
    this.log.leftRace = true;
    console.log(`[online] spectator: back to the lobby${status ? ` (${status})` : ''}`);
    await this.close();
    this.ctx.host.watchLeft(status);
    this.ctx.backToScreens();
  }

  /** A spectator's frame work: left / right switch the watched car; the first frame after the snapshot takes the screen. */
  private watchFrame(now: number) {
    const dir = this.menu?.isOpen ? 0 : this.ctx.pad.sideways();
    if (dir !== 0 && dir !== this.lastSideways) this.post({ type: 'view-car', direction: dir });
    this.lastSideways = dir;
    const from = this.state?.watchFrom ?? -1;
    if (!this.onScreen && from >= 0) {
      // the frames of the start (before the snapshot) are not shown; their textures are kept (each one's pixels come once)
      for (const f of this.pending.filter((x) => x.tick <= from)) this.keepTexels(f);
      this.pending = this.pending.filter((x) => x.tick > from);
    }
    if (!this.onScreen && this.pending.length && from >= 0) {
      this.onScreen = true;
      this.ctx.screensCanvas.style.display = 'none';
      this.canvas.style.display = '';
      console.log(`[online] spectating from tick ${from}`);
    }
    this.followWatchHost(now);
    if (this.state?.watched) this.log.watching = { ...this.log.watching, from: this.state.watchFrom ?? -1, watched: this.state.watched };
  }

  private onMessage(msg: FromSim) {
    const waiter = this.waiters.get(msg.type);
    if (waiter) {
      this.waiters.delete(msg.type);
      waiter(msg);
    }
    switch (msg.type) {
      case 'send':
        if (!this.networkCut) this.sender?.send(msg.to, msg.bytes);
        break;
      case 'frame':
        this.takeFrame(msg.bytes, msg.length, msg.bodyCounts, msg.carBodies, msg.warm);
        break;
      case 'step':
        this.onStep(msg);
        break;
      case 'link':
        this.transport?.channelState(msg.seat, msg.linkId, msg.state);
        break;
      case 'venue':
        this.setVenue(msg.tables);
        break;
      case 'print':
        console.log(msg.text);
        break;
      case 'log': {
        const page = new Set(['notices', 'linkStates', 'frames', 'pixelHashes', 'hostChanges', 'connectionLost', 'netStats', 'lateMs',
                              'beginMs', 'prewarmMs', 'cpuBenchMs', 'matchId', 'raceNo', 'seat', 'leftRace', ...(this.watch ? ['hostSeat'] : [])]);
        if (this.watch && msg.log.watching) msg.log.watching = { ...this.log.watching, ...(msg.log.watching as object) };
        for (const [k, v] of Object.entries(msg.log)) if (!page.has(k)) (this.log as unknown as Record<string, unknown>)[k] = v;
        this.log.stats = { ...this.log.stats, ...this.timing, ...this.frameWorkPercentiles() };
        if (this.stopped) this.stopped();
        break;
      }
      case 'desync': {
        const d = msg.record;
        if (msg.phase === 'found')
          console.error(`[online] DESYNC at tick ${d.tick}: own hash ${d.ownHash}, majority ${d.majorityHash}; re-sync from ` +
            (d.how === 'agreed' ? `agreed tick ${d.from}` : 'the start') + ` (was at tick ${d.simulatedBefore})`);
        else
          console.error(`[online] DESYNC at tick ${d.tick} re-synced in ${d.recoveryMs} ms (${d.ticksResimulated} ticks): hash now ` +
            `${d.resimulatedHash} (${d.recovered ? 'the majority' : d.recovered === null ? 'unknown' : 'STILL DIFFERS'}); first difference: ` +
            (d.differences?.length ? d.differences.slice(0, 4).join('; ') : 'none found'));
        break;
      }
      case 'probe':
        this.probes.set(msg.tick, msg.blocks ?? msg.why ?? null);
        console.log(`[online] desync probe at tick ${msg.tick}: ${msg.blocks ? `${msg.blocks.reduce((a, b) => a + b.digests.length, 0)} blocks` : msg.why}`);
        break;
      case 'probe-bytes':
        this.probeAnswers.get(msg.id)?.({ bytes: msg.bytes, what: msg.what });
        this.probeAnswers.delete(msg.id);
        break;
      case 'rumble':
        break;
      case 'watch-ended':
        void this.endWatching(msg.reason);
        break;
      case 'error':
        this.ctx.fail(new Error(`simulation worker: ${msg.message}`));
        void this.close();
        break;
    }
  }

  private onStep(msg: Extract<FromSim, { type: 'step' }>) {
    this.clock = msg.clock;
    this.state = msg.state;
    if (this.trace && msg.sample.trace) {
      this.trace.steps.push(msg.sample.trace);
      if (this.trace.tick0At === null && msg.clock.ticksPerMs > 0) this.trace.tick0At = msg.clock.at - msg.clock.tickAt / msg.clock.ticksPerMs;
    }
    const stats = this.netStats?.stats;
    if (stats) {
      stats.simStep(msg.sample);
      for (const [seat, tick, lead] of msg.inputs) stats.inputArrived(seat, tick, lead);
      for (const [tick, lag] of msg.canons) stats.canonArrived(tick, lag);
      stats.clock(msg.state.clockOffsetMs);
      stats.setInputDelay(msg.state.inputDelay);
    }
    for (const change of msg.inputChanges) this.inputChanges.push(change);
    if (this.inputChanges.length > 64) this.inputChanges.splice(0, this.inputChanges.length - 64);
    for (const text of msg.notices) {
      this.log.notices.push(text);
      const n = JSON.parse(text) as { type: string; seat: number; epoch: number; humans: number[]; next: number; tick: number };
      if (n.type === 'desync') console.error('[online] DESYNC ' + text);
      if (n.type === 'host-silent') this.reportHostSilent(n.seat, n.epoch, n.humans, n.next);
      if (n.type === 'host-check') this.checkHostTerm();
      if (n.type === 'host-change') console.log(`[online] host: seat ${n.seat}, term ${n.epoch}, from tick ${n.tick}`);
    }
  }

  /** A frame from the worker: kept for the next display frame (the newest two), or drawn now while warming up before tick 0. */
  private takeFrame(bytes: ArrayBuffer, length: number, bodyCounts: Int32Array, carBodies: number[][] | null, warm: boolean) {
    const header = new Int32Array(bytes, 0, HEADER.carState + 9);
    const ncars = header[HEADER.carCount];
    const frame: PendingFrame = {
      bytes, length, tick: header[HEADER.tick], cars: new Float32Array(bytes.slice(HEADER.cars * 4, (HEADER.cars + 4 * ncars) * 4)),
      carState: header.slice(HEADER.carState, HEADER.carState + 9), bodyCounts, carBodies,
    };
    if (warm && !this.watch && !this.startFrame && frame.tick >= 0) {
      // the race's first frame, kept to hold the screen from tick 0 until the race's own frames come (holdStartFrame); as a copy that
      // asks no texel flush (the first message of a match flushes the store, which by then holds the whole warm-up's textures)
      const copy = bytes.slice(0, length);
      new Int32Array(copy, HEADER.texelsFlush * 4, 1)[0] = 0;
      this.startFrame = copy;
    }
    if (warm && Date.now() >= this.warmUpDeadline) {
      // past the warm-up's deadline (tick 0 less its margin): the frame is not drawn, only its textures kept, so the page is at tick 0
      // on time. Drawing every warm-up frame however long it took held a loaded page's start 400-800 ms past tick 0, and the race then
      // began with that much to catch up.
      this.keepTexels(frame);
      return;
    }
    const c = this.clock;
    if (c && !warm && frame.tick >= 0) this.netStats?.stats.frameArrivalMs.add(nowPrecise() - (c.at + (frame.tick - c.tickAt) / c.ticksPerMs));
    this.pending.push(frame);
    if (this.pending.length > 2) {
      // not drawn, but its texels go to the drawing instance's store: the worker sends each texture's pixels once (web_frame_transfer.c)
      const dropped = this.pending.shift()!;
      this.keepTexels(dropped);
      this.timing.framesDropped++;
    }
    if (warm && this.module) {
      this.putPending();
      this.module._web_match_frame(0);
      this.sendBuildSettings();
    }
  }

  private keepTexels(f: PendingFrame) {
    const m = this.module;
    if (m) {
      const p = m._web_malloc(f.length);
      m.HEAPU8.set(new Uint8Array(f.bytes, 0, f.length), p);
      m._web_view_keep_texels(p, f.length);
      m._web_free(p);
    }
    this.returnFrameBuffer(f);
  }

  /** A frame's message buffer back to the worker's pool (sim-worker.ts WorkerInstance.framePool), once the frame is copied out. */
  private returnFrameBuffer(f: PendingFrame) {
    if (!this.worker || f.bytes.byteLength === 0) return;
    this.post({ type: 'frame-buffer', buffer: f.bytes }, [f.bytes]);
  }

  /**
   * After the warm-up, before tick 0: the race's first frame (kept from the warm-up) becomes both frames of the drawing instance's pair,
   * and is drawn. The warm-up's last frames (ticks 110-120 of the countdown's fly-in) were otherwise the pair the race's first display
   * frames drew, until the race's own frames came: the camera showed the fly-in two seconds on, then jumped ~400 ft back to its start.
   */
  private holdStartFrame() {
    const m = this.module, f = this.startFrame;
    if (!m || !f) return;
    for (let k = 0; k < 2; k++) {
      const p = m._web_malloc(f.byteLength);
      m.HEAPU8.set(new Uint8Array(f), p);
      m._web_view_put_frame(p, f.byteLength);
      m._web_free(p);
      m._web_view_take_frame();
    }
    m._web_match_frame(0);
    this.startFrame = null;
  }

  private lastPutTick: number | null = null;
  /** The frames that came since the last display frame become the drawing instance's, in order. */
  private putPending() {
    const m = this.module!;
    const t0 = performance.now();
    for (const f of this.pending) {
      const p = m._web_malloc(f.length);
      m.HEAPU8.set(new Uint8Array(f.bytes, 0, f.length), p);
      m._web_view_put_frame(p, f.length);
      m._web_free(p);
      m._web_view_take_frame();
      if (this.lastPutTick !== null) this.netStats?.stats.frameStepTicks.add(f.tick - this.lastPutTick);
      this.lastPutTick = f.tick;
      this.framedCars.set(f.tick, f.cars);
      if (this.framedCars.size > FRAMES_KEPT) this.framedCars.delete(this.framedCars.keys().next().value as number);
      if (this.trace) {
        this.framedEyes.set(f.tick, new Float32Array(f.bytes.slice(HEADER.eyes * 4, (HEADER.eyes + 3) * 4)));
        if (this.framedEyes.size > FRAMES_KEPT) this.framedEyes.delete(this.framedEyes.keys().next().value as number);
      }
      this.shownCarState = f.carState;
      this.bodyCountsNow = f.bodyCounts;
      this.carBodiesNow = f.carBodies;
      this.timing.framesPut++;
      this.returnFrameBuffer(f);
    }
    this.tracePut.ms += performance.now() - t0;
    this.tracePut.frames += this.pending.length;
    this.pending = [];
    this.timing.putMs += performance.now() - t0;
  }

  private setVenue(tables: VenueTables) {
    const m = this.module;
    if (!m) return;
    const p = m._web_malloc(tables.trackPaths.byteLength);
    m.HEAPU8.set(new Uint8Array(tables.trackPaths), p);
    m._web_view_set_track_paths(p);
    m._web_free(p);
    const c = m._web_malloc(32 * 4);
    new Uint32Array(m.HEAPU8.buffer, c, 32).set(tables.paintColors);
    m._web_view_set_paint_colors(c);
    m._web_free(c);
  }

  /** The drawing instance's build settings to the worker, when they changed (its window, the look, high quality). */
  private sendBuildSettings() {
    const m = this.module;
    if (!m) return;
    const p = m._web_malloc(20);
    m._web_view_build_settings(p);
    const now = new Uint32Array(m.HEAPU8.buffer, p, 5).slice();
    m._web_free(p);
    if (now.every((w, i) => w === this.buildSettings[i])) return;
    this.buildSettings = now;
    this.post({ type: 'build-settings', words: now });
  }

  private carState() {
    const v = this.shownCarState;
    if (!v) return null;
    return { tick: this.state?.simulatedTick ?? -1, car: v[0], crash: v[1], wreck: v[2], respawnEvent: v[3], respawn: v[4], camera: v[5],
             placeLocked: v[6], place: v[7], speed: v[8] };
  }

  /** One display frame; `vsyncAt` is the animation frame's time (performance.now's clock): the vsync the frame starts at, which the
   *  picture is drawn for (its draw clock) and which the net stats measure it at, whatever the frame's own work before the draw. */
  private frame(vsyncAt: number) {
    const m = this.module;
    if (!m || this.closed) return;
    const { app, settings } = this.ctx;
    try {
      const now = Date.now();
      const f0 = performance.now();
      if (this.watch) {
        this.watchFrame(now);
        if (!this.onScreen) {
          requestAnimationFrame((at) => this.frame(at));
          return;
        }
      } else this.post({ type: 'pad', input: withoutPause(this.ctx.pad.read()), coast: !!this.menu?.isOpen });
      this.updateNotice(now);
      const capturing = this.ctx.capturePending();
      this.ctx.requestCapture(m, () => this.carState());
      if (this.pending.length) this.putPending();
      const wantHash = settings.RUSH_PIXEL_HASH === '1' ? 1 : 0;
      const d0 = performance.now();
      // the draw clock: the session's tick now, from the worker's last step (?RUSH_VIEW_INTERP=0: drawn as built)
      const present = settings.RUSH_VIEW_INTERP !== '0' ? this.presentTick(wallAt(vsyncAt)) : -1;
      m._web_match_set_present_tick?.(present);
      const pixels = m._web_match_frame(wantHash);
      const drawMs = performance.now() - d0;
      this.timing.drawMs += drawMs;
      this.timing.drawMsMax = Math.max(this.timing.drawMsMax, drawMs);
      if (wantHash && this.state) this.log.pixelHashes[String(this.state.simulatedTick)] = pixels >>> 0;
      this.countCarBodies();
      this.sendBuildSettings();
      this.frames++;
      this.log.frames = this.frames;
      const sinc = app.audioSinc();
      if (this.audioSinc !== null && sinc !== this.audioSinc) {
        this.audioSinc = sinc;
        this.post({ type: 'audio-interp', sinc });
      }
      const frameAt = performance.now();
      const workMs = frameAt - f0;
      this.frameWork[Math.min(400, Math.floor(workMs * 4))]++;
      app.frameGovernor?.(workMs, this.lastFrameAt ? frameAt - this.lastFrameAt : 0);
      this.lastFrameAt = frameAt;
      this.measureDisplay(present);
      if (this.trace) this.traceFrame(vsyncAt, workMs, drawMs, present);
      if (capturing) this.netStats?.stats.skipGap();   // a test's capture: the PNG it writes holds this frame, no player sees that
      this.netStats?.afterDisplayFrame(vsyncAt, workMs);
      if (this.netStats && (this.frames % 30 === 0 || this.state?.finished))
        this.log.netStats = { ...this.netStats.stats.summary(), framesPut: this.timing.framesPut, framesDropped: this.timing.framesDropped };
      if (this.frames % 30 === 0 && this.state)
        app.status(`online: tick ${this.state.simulatedTick} rollbacks ${this.log.rollbacks}`);
      const st = this.state;
      if (st?.finished && !this.finishedAt) {
        this.finishedAt = now;
        this.log.overTick = st.overTick;
        this.log.results = st.results;
        this.ctx.page.phase = 'finishing';
        console.log(`[online] race over at tick ${st.overTick}: ${JSON.stringify(st.results)}`);
      }
      if (this.finishedAt && now - this.finishedAt >= Number(this.ctx.settings.RUSH_LINGER_MS || LINGER_MS)) {
        void this.finish();
        return;
      }
    } catch (e) {
      this.ctx.fail(e);
      void this.close();
      return;
    }
    requestAnimationFrame((at) => this.frame(at));
  }

  /**
   * The draw clock: the session's tick now, run smooth. The worker's clock moves in steps (the time sync's lag grows and eases in quarter
   * ticks, the clock offset follows the pongs), and every step of it moved every car on screen at once (a slow page's cars all jittered).
   * The draw clock runs at the tick rate and slews towards the session's by a tenth of the difference a frame; a difference over
   * PRESENT_SNAP_TICKS (a re-sync, a host change) is taken at once.
   */
  private present: { tick: number; at: number } | null = null;
  private presentTick(now: number): number {
    const c = this.clock;
    if (!c) return -1;
    const target = c.tickAt + (now - c.at) * c.ticksPerMs;
    const p = this.present;
    let tick = target;
    if (p) {
      const ahead = p.tick + (now - p.at) * c.ticksPerMs;
      const error = target - ahead;
      tick = Math.abs(error) > PRESENT_SNAP_TICKS ? target : ahead + error * PRESENT_SLEW;
    }
    this.present = { tick, at: now };
    return tick;
  }

  /** RUSH_NET_TRACE=1: the display frame just drawn (TRACE_FRAME_COLUMNS): its times, the frames it blends, the eye and cars it shows. */
  private traceFrame(vsyncAt: number, workMs: number, drawMs: number, present: number) {
    const m = this.module!, t = this.trace!;
    const at = wallAt(vsyncAt);
    const interval = this.traceLastVsync === null ? 0 : vsyncAt - this.traceLastVsync;
    this.traceLastVsync = vsyncAt;
    let cur = -1, prev = -1, factor = 1;
    if (m._web_view_frame_clock) {
      const p = m._web_malloc(32);
      m._web_view_frame_clock(p);
      [cur, prev, factor] = new Float64Array(m.HEAPU8.buffer, p, 3);
      m._web_free(p);
    }
    // what the draw blends: the newer frame's values, towards the older's below factor 1 (hle.c), as the net stats' shown cars
    const blend = (a: Float32Array | undefined, b: Float32Array | undefined, i: number) =>
      a === undefined ? NaN : b !== undefined && factor !== 1 ? b[i] + (a[i] - b[i]) * factor : a[i];
    const eyeA = this.framedEyes.get(cur), eyeB = prev >= 0 ? this.framedEyes.get(prev) : undefined;
    const carsA = this.framedCars.get(cur), carsB = prev >= 0 ? this.framedCars.get(prev) : undefined;
    const local = this.shownCarState ? this.shownCarState[0] : -1;
    let remote = -1;
    if (carsA) for (let i = 0; i < carsA.length / 4; i++) if (i !== local && carsA[4 * i + 3] === 2) { remote = i; break; }
    const car = (i: number, c: number) => (i < 0 ? NaN : blend(carsA, carsB, 4 * i + c));
    const mem = (performance as unknown as { memory?: { usedJSHeapSize: number } }).memory;
    const r = (x: number, k = 100) => Math.round(x * k) / k;
    t.frames.push([r(at), r(interval), r(workMs), r(this.tracePut.ms), this.tracePut.frames, r(drawMs), cur, prev, r(factor, 1000), r(present, 1000),
      r(blend(eyeA, eyeB, 0), 1000), r(blend(eyeA, eyeB, 1), 1000), r(blend(eyeA, eyeB, 2), 1000),
      r(car(local, 0), 1000), r(car(local, 1), 1000), r(car(local, 2), 1000), r(car(remote, 0), 1000), r(car(remote, 1), 1000), r(car(remote, 2), 1000),
      this.shownCarState ? this.shownCarState[5] : -1, mem ? r(mem.usedJSHeapSize / 1048576, 1000) : -1]);
    this.tracePut = { ms: 0, frames: 0 };
    if (t.frames.length > TRACE_FRAMES_MAX) t.frames.shift();
  }

  /** Where the picture just drawn is on the session's clock: how far behind now, and the local inputs it shows for the first time. */
  private measureDisplay(present: number) {
    const m = this.module!, stats = this.netStats?.stats;
    if (!stats || !m._web_view_frame_clock || present < 0) return;
    const p = m._web_malloc(32);
    m._web_view_frame_clock(p);
    const [cur, prev, factor] = new Float64Array(m.HEAPU8.buffer, p, 3);
    m._web_free(p);
    if (cur < 0) return;
    const shown = prev >= 0 && factor !== 1 ? prev + (cur - prev) * factor : cur;
    stats.displayBehindTicks.add(present - shown);
    const at = nowPrecise();
    while (this.inputChanges.length && this.inputChanges[0][1] <= shown) stats.inputToDisplayMs.add(at - this.inputChanges.shift()![0]);
  }

  /** The car bodies (online-page.ts countCarBodies): the game's counters from the worker, the renderer's from the drawing instance. */
  private countCarBodies() {
    const m = this.module!;
    const v = this.bodyCountsNow;
    if (!v) return;
    if (this.ctx.carProbeEvery > 0 && this.carBodiesNow && this.frames % this.ctx.carProbeEvery === 0)
      this.ctx.carProbeSamples.push({ tick: this.state?.simulatedTick ?? -1, cars: this.carBodiesNow });
    const now: CarBodyCounts = {
      frames: v[0], framesMissing: v[1], missingCars: v[2] >>> 0, ghosting: v[3] >>> 0, racing: v[4], ghostModels: v[5],
      graceFrames: v[6], graceShown: v[7], shownRuns: v[8], shortRuns: v[9], farCars: v[10] >>> 0,
      graceBands: Array.from({ length: GRACE_BANDS }, (_, b) => ({ frames: v[11 + 2 * b], shown: v[12 + 2 * b] })),
      renderedBodies: 0, renderedBodiesMissing: 0, renderFramesMissing: 0,
    };
    let renderedBodies = 0, missing = 0;
    if (m._web_render_car_bodies) {
      const p = m._web_malloc(8);
      m._web_render_car_bodies(p);
      const rv = new Int32Array(m.HEAPU8.buffer, p, 2);
      renderedBodies = rv[0];
      missing = rv[0] - rv[1];
      m._web_free(p);
    }
    const before = this.bodyCounts;
    now.renderedBodies = (before?.renderedBodies ?? 0) + renderedBodies;
    now.renderedBodiesMissing = (before?.renderedBodiesMissing ?? 0) + missing;
    now.renderFramesMissing = (before?.renderFramesMissing ?? 0) + (missing > 0 ? 1 : 0);
    if (missing > 0 && !(before && before.renderFramesMissing > 0))
      console.error(`[online] car body not drawn by the renderer: ${missing} of ${renderedBodies} at tick ${this.state?.simulatedTick}`);
    if (!this.bodyCounts) this.ctx.carBodyCounts.push((this.bodyCounts = now));
    else if (now.framesMissing > this.bodyCounts.framesMissing)
      console.error(`[online] car body missing: cars 0x${now.missingCars.toString(16)} at tick ${this.state?.simulatedTick}`);
    Object.assign(this.bodyCounts, now);
  }

  private frameWorkPercentiles() {
    const total = this.frameWork.reduce((a, b) => a + b, 0);
    const at = (q: number) => {
      let seen = 0;
      for (let i = 0; i < this.frameWork.length; i++) {
        seen += this.frameWork[i];
        if (seen > q * total) return (i + 1) / 4;
      }
      return 0;
    };
    return { frameWorkP50: at(0.5), frameWorkP95: at(0.95), frameWorkP99: at(0.99) };
  }

  /** The "connection lost" notice (online-page.ts MatchInstance.updateNotice), from the worker's last state. */
  private updateNotice(now: number) {
    const st = this.state;
    if (!st) return;
    if (st.canonicalTick !== this.canonicalSeen) {
      this.canonicalSeen = st.canonicalTick;
      this.canonicalChangedAt = now;
    }
    const peerSilentMs = now - Math.max(this.lastDatagramAt, st.lastDatagramAt);
    const hostAlone = st.role === 'host' && this.transport!.remoteSeats().length > 0 && peerSilentMs >= NOTICE_AFTER_MS;
    if (hostAlone) this.probeLobby(now);
    else this.hostCutOff = false;
    const notice = this.notice;
    if (!notice) return;
    const waitingMs = this.finishedAt ? 0 : this.hostCutOff ? peerSilentMs : now - this.canonicalChangedAt;
    notice.update(now, waitingMs);
    this.log.connectionLost = { ...this.log.connectionLost, timesShown: notice.timesShown, shownMs: notice.shownMs, shown: notice.shown };
  }

  private probeLobby(now: number) {
    const probe = this.lobbyProbe;
    if (probe.pending || now - probe.at < 2000) return;
    probe.pending = true;
    probe.at = now;
    this.ctx.client
      .getMatch(this.request.roomId)
      .then((r) => {
        this.hostCutOff = false;
        const t = r.hostTerm;
        if (t && t.matchId === this.request.matchId && this.state && t.term > this.state.epoch) this.hostTerm(t.hostSeat, t.term, t.resumeAt, 'lobby check');
      })
      .catch(() => {
        if (!this.hostCutOff) console.log('[online] no peer heard and the lobby unreachable: this page is cut off');
        this.hostCutOff = true;
      })
      .finally(() => (probe.pending = false));
  }

  /** The player left the race: gave up on a lost connection, or chose LEAVE RACE in the race menu (online-page.ts MatchInstance.leave). */
  private async leave(why: 'connection lost' | 'left') {
    if (why === 'connection lost') this.log.connectionLost = { ...this.log.connectionLost, left: true, shown: false };
    else this.log.leftRace = true;
    await this.close();
    await this.ctx.host
      .matchLeft(why === 'connection lost' ? 'CONNECTION LOST: YOU LEFT THE RACE' : 'YOU LEFT THE RACE')
      .catch((e: Error) => console.warn(`[online] leaving the race: ${e.message}`));
    this.ctx.backToScreens();
  }

  private raceOverAtLobby = false;

  private reportHostSilent(hostSeat: number, term: number, humans: number[], next: number) {
    if (this.lobbyAsk || this.raceOverAtLobby) return;
    if (this.silentLogged !== `${hostSeat}/${term}`) console.log(`[online] host seat ${hostSeat} silent (term ${term}): reporting it`);
    this.silentLogged = `${hostSeat}/${term}`;
    this.lobbyAsk = this.ctx.client
      .reportHostLost(this.request.roomId, { matchId: this.request.matchId, term, hostSeat, humans, next })
      .then((t) => {
          if (t.hostLive) this.hostLiveAtLobby(t.hostSeat, t.term);
          this.hostTerm(t.hostSeat, t.term, t.resumeAt, 'report answer');
        })
      .catch((e: Error) => {
        // the lobby's race is over (the host finished it): this page's reports change nothing any more; it says so once
        const over = (e as { code?: string }).code === 'not_racing';
        if (!over || !this.raceOverAtLobby) console.warn(`[online] host-lost report: ${e.message}`);
        if (over) this.raceOverAtLobby = true;
      })
      .finally(() => (this.lobbyAsk = null));
  }

  private silentLogged = '';

  /**
   * The lobby still sees the host this peer cannot hear (the report's hostLive): the term stays, and this peer's link to the host is the
   * likelier fault, so it asks the host for a new link (the transport's 'restart', at most every few seconds).
   */
  private hostLiveAtLobby(hostSeat: number, term: number) {
    if (this.liveLogged !== `${hostSeat}/${term}`)
      console.log(`[online] the lobby still sees host seat ${hostSeat} (term ${term}): asking it for a new link (${this.transport?.describe()})`);
    this.liveLogged = `${hostSeat}/${term}`;
    this.transport?.askForLink();
  }
  private liveLogged = '';

  private checkHostTerm() {
    console.log('[online] this host was frozen, or a peer is on a newer term: asking the lobby for the host term');
    this.ctx.client
      .getMatch(this.request.roomId)
      .then((r) => {
        const t = r.hostTerm;
        if (!t || t.matchId !== this.request.matchId || this.closed) return;
        this.transport?.setHost(t.hostSeat);
        this.post({ type: 'confirm-host', hostSeat: t.hostSeat, term: t.term, resumeAt: t.resumeAt, now: Date.now() });
        this.noteHost(t.hostSeat, t.term, 'host check');
      })
      .catch((e: Error) => console.warn(`[online] host check: ${e.message}`));
  }

  private hostTerm(hostSeat: number, term: number, resumeAt: number, how: string) {
    if (this.closed) return;
    this.transport?.setHost(hostSeat);
    this.post({ type: 'lobby-host', hostSeat, term, resumeAt, now: Date.now() });
    this.noteHost(hostSeat, term, how);
  }

  private noteHost(hostSeat: number, term: number, how: string) {
    const last = this.log.hostChanges[this.log.hostChanges.length - 1];
    if (term === 0 || (last && last.term >= term)) return;
    this.log.hostChanges.push({ atTick: this.state?.simulatedTick ?? -1, atMs: Date.now(), term, hostSeat, how });
    console.log(`[online] host term ${term}: seat ${hostSeat} (${how})`);
  }

  private async finish() {
    await this.stopWorker();
    this.sendNetStats();
    const results = this.log.results ?? this.state?.results;
    if (!results) throw new Error('the race is over without results');
    if (this.watch) this.ctx.host.watchFinished(results);
    else await this.ctx.host.matchFinished(results);
    this.ctx.page.phase = 'results-sent';
    await this.close();
    this.ctx.backToScreens();
  }

  private sendNetStats() {
    const stats = this.netStats;
    if (!stats || this.netStatsSent || this.ctx.settings.RUSH_NETSTATS_SEND === '0') return;
    this.netStatsSent = true;
    this.log.netStats = { ...stats.stats.summary(), framesPut: this.timing.framesPut, framesDropped: this.timing.framesDropped };
    const summary = { ...stats.stats.summary(), ua: navigator.userAgent.slice(0, 160) };
    this.ctx.client.netStats(this.log.matchId, this.log.seat, summary).catch((e) => console.warn(`[online] net stats not sent: ${e}`));
  }

  /** The worker stops its loop and sends its last log (at most STOP_WAIT_MS). */
  private async stopWorker() {
    if (!this.worker || this.workerStopped) return;
    this.workerStopped = true;
    await new Promise<void>((resolve) => {
      const timer = setTimeout(resolve, STOP_WAIT_MS);
      this.stopped = () => {
        clearTimeout(timer);
        resolve();
      };
      this.post({ type: 'stop' });
    });
    this.stopped = null;
  }

  /** The local pad to the worker now (a key's press or release: frame() sends it every display frame too). */
  private readonly padNow = () => {
    if (!this.closed && this.worker) this.post({ type: 'pad', input: withoutPause(this.ctx.pad.read()), coast: !!this.menu?.isOpen });
  };

  private async close() {
    if (this.closed) return;
    this.closed = true;
    window.removeEventListener('keydown', this.padNow);
    window.removeEventListener('keyup', this.padNow);
    await this.stopWorker();
    this.sendNetStats();
    this.netStats?.dispose();
    this.netStats = null;
    this.notice?.remove();
    this.notice = null;
    this.menu?.remove();
    this.menu = null;
    try {
      await this.transport?.close();
      await this.watchLink?.close();
    } catch {
      /* the links are gone */
    }
    this.worker?.terminate();
    this.worker = null;
    if (this.module) this.ctx.app.destroyInstance(this.module);
    this.canvas.remove();
    this.module = null;
  }
}
