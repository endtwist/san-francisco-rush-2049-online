/**
 * The browser app's online page (web/shell/index.html?RUSH_ONLINE_LOBBY=<lobby url>; loaded by web/shell/shell.js).
 *
 * Two instances of the app, one at a time on screen:
 *   1. the screens' instance: the game's own boot with the ONLINE screens (RUSH_ONLINE=1), whose host is this page's
 *      LobbyScreensHost over the lobby (WasmScreensPort);
 *   2. at the screens' countdown end, a match instance on its own canvas (RUSH_MATCH_INSTANCE=1): the canonical start
 *      of the match request (gcb_match_begin), then per display frame NetMatch.step over the WebRTC star and a drawing
 *      of the latest frame. The screens' instance waits meanwhile, with its lobby session and its screens as they were.
 *   3. when the race is over at a canonical tick, its results go to the lobby and to the ONLINE RESULTS screen, the
 *      match instance is dropped and the screens' instance carries on.
 * The same lobby's leaderboards are the online source of the game's records screens (RECORDS, the post-race table): a
 * RecordsHost over the screens' instance (records-host.ts), and RACE GHOST runs a board run in a match instance with the
 * entry's ghost, posted at its end (records-run.ts). The player's name and secret are the page's stored identity, shared with the
 * leaderboard page (leaderboard-client.ts); the ONLINE screens' NAME renames the player on the boards too.
 *
 * Settings (URL query): RUSH_ONLINE_LOBBY the lobby's base URL; RUSH_ONLINE_NAME the session's first name (default: the stored
 * name, or a random adjective + animal);
 * RUSH_ICE=none host candidates only (no STUN / TURN: a local test); RUSH_NET_DELAY_MS, RUSH_NET_JITTER_MS, RUSH_NET_LOSS
 * a conditioned link (LinkConditioner); RUSH_ONLINE_AUTOPILOT=1 the local car drives itself (gas and the drone pilot);
 * RUSH_ROLLBACK_EXCLUDE_HOST=0 snapshots keep the host's statics (the rollback test's control run); RUSH_LB_TICKS_PER_FRAME=N a
 * board run's N ticks a display frame (a fast test run); RUSH_ONLINE_AUTOPILOT_DELAY=N the board run's car waits N ticks on the grid;
 * RUSH_VIEW_WARMUP=0 no renderer warm-up before tick 0; RUSH_START_GRACE_MS the race start's grace for a silent host (6000).
 * window.rushOnline is the page's state for tests (hashes, rollbacks, results, the screens' position, captures).
 */
import { wallNow } from './wall-clock.js';
import { LobbyClient, type MatchRequest } from '../lobby-client.js';
import { LobbyScreensHost, matchFromBackend } from '../screens-host.js';
import { SignalChannel } from '../signalling.js';
import { StarTransport, type SeatPlayer } from '../star-transport.js';
import { iceServers } from '../turn.js';
import { LinkConditioner } from '../link-conditioner.js';
import { WasmScreensPort, type ScreensModuleExports } from '../wasm-screens-port.js';
import { encodeMatch } from '../state-layout.js';
import { OnlineMatchRun, emptyStepCost, type OnlineMatchModule, type StepCost } from '../online-match-run.js';
import { MatchNetStats } from './net-stats-page.js';
import type { DatagramSender, DesyncRecord } from '../net-match.js';
import type { OnlineResults } from '../online-types.js';
import { LocalPad, autopilotPad } from './local-pad.js';
import { ConnectionLostNotice, NOTICE_AFTER_MS } from './connection-lost.js';
import { RaceMenu, withoutPause, type RaceMenuState } from './race-menu.js';
import { markLeftSeats } from '../left-seats.js';
import { NEUTRAL_INPUT } from '../../../../online/lib/protocol/types.js';
import { LeaderboardClient, loadIdentity, saveIdentity } from '../leaderboard-client.js';
import { RecordsHost } from '../records-host.js';
import { WasmRecordsPort, type RecordsModuleExports } from '../wasm-records-port.js';
import { BoardRuns, type BoardRunLog } from './records-run.js';
import type { SoloApp, SoloModule } from './solo-session.js';
import { INPUT_DELAY, MAX_INPUT_DELAY, WorkerMatch } from './worker-match.js';
import { SpectatorService } from '../spectator-service.js';
import { isSpectatorLink } from '../../../../online/lib/protocol/spectate.js';
import { RoomInviteButton, takeRoomLink } from './room-invite.js';

import { SLOW_DEVICE_BENCH_MS, deviceBench } from './device-bench.js';
export { startRollbackTest } from './rollback-test-page.js';
export { startLeaderboardPage } from './leaderboard-page.js';
export { installControls } from './controls-screen.js';

/** The app module as the page sees it (web/build.sh app exports). */
export type AppModule = ScreensModuleExports &
  RecordsModuleExports &
  OnlineMatchModule & {
    canvas: HTMLCanvasElement;
    HEAPU8: Uint8Array<ArrayBuffer>;
    _web_frame(): void;
    _web_field(): number;
    _web_match_frame(wantHash: number): number;
    _web_input_flush(): void;
    _web_capture_next(namePtr: number): void;
    _web_online_screens_where(): number;
    _web_game_state(): number;
    _web_online_your_place(): number;
    _web_online_create_laps(): number;
    _web_online_create_track(): number;
    _web_online_create_mode(): number;
    _web_online_create_minutes(): number;
    _web_online_create_max(): number;
    _web_online_car_row_kind(): number;
    _web_online_car_team(): number;
    _web_snapshot_exclude(pairsPtr: number, count: number): number;
    _web_heap_zone(zone: number, outPtr: number): void;
    _web_view_counts(outPtr: number): void;
    _web_view_car_state(outPtr: number): void;
    _web_car_body_state(car: number, outPtr: number): void;
    _web_car_bodies(outPtr: number): void;
    _web_render_car_bodies(outPtr: number): void;
    /** The draw clock of the match frames (web_main.c): the present time in match ticks, negative for none. */
    _web_match_set_present_tick?(tick: number): void;
    _web_view_frame_clock?(outPtr: number): void;
    _web_frame_cars?(tick: number, outPtr: number): number;
    /** the tags over the other players' cars view `view` drew last frame (game/render/name_tags.h name_tags_state) */
    _web_name_tags(view: number, outPtr: number, max: number): number;
  };

/** The car bodies a match's views drew (window.rushOnline.carBodies): web_car_bodies (the game's side) and web_render_car_bodies (the
 * renderer's, summed over the frames drawn). */
export interface CarBodyCounts {
  frames: number; framesMissing: number; missingCars: number; ghosting: number; racing: number; ghostModels: number;
  graceFrames: number; graceShown: number; shownRuns: number; shortRuns: number; farCars: number;
  /** the ghosting cars' frames and those shown, by the time into the grace period: before 2 s, 2-4 s, 4-8 s, 8 s on */
  graceBands: { frames: number; shown: number }[];
  renderedBodies: number; renderedBodiesMissing: number; renderFramesMissing: number;
}

/** web/shell/shell.js window.RushApp */
export interface RushApp {
  settings: Record<string, string>;
  status(text: string): void;
  sizeCanvas(canvas: HTMLCanvasElement): void;
  firstCanvas: HTMLCanvasElement;
  createInstance(opts: {
    canvas: HTMLCanvasElement;
    env?: Record<string, string>;
    label?: string;
    pak?: boolean;
    inheritSettings?: boolean;
  }): Promise<AppModule>;
  destroyInstance(m: AppModule): void;
  pollGamepad(m: AppModule): void;
  audioAttach(m: AppModule | null): void;
  audioPump(m: AppModule): void;
  audioContextStart(): Promise<void>;
  /** The sound plays: the page's AudioContext runs (a key, click or pad press has started it), or the tests' capture. */
  audioRunning(): boolean;
  pakSaver(m: AppModule): () => void;
  /** The frame governor (shell.js): one display frame's work and interval (ms); the default look steps down when frames fall behind. */
  frameGovernor?(workMs: number, intervalMs: number): void;
  /** The CPU bench before a match instance is made (shell.js governorBench): slow, high quality off for that match, the sound cubic;
   *  never kept (the next match benches again). */
  governorBench?(slow: boolean, why: string, m?: AppModule | null): void;
  /** The sound fed from a worker's mixer: `ready` gets a port of its own to the AudioWorklet once the sound runs. */
  audioWorkerFeed(ready: (port: MessagePort, rate: number, sinc: boolean) => void): void;
  /** Whether the sound's resampler is the windowed sinc (else the cubic). */
  audioSinc(): boolean;
  /** The page's compiled rush2049.wasm (a worker's instance is made from it). */
  compiledModule(): Promise<WebAssembly.Module>;
}

/** What tests read (window.rushOnline). */
export interface PageState {
  phase: 'loading' | 'screens' | 'starting' | 'racing' | 'finishing' | 'results-sent' | 'board-run' | 'error';
  error: string | null;
  name: string;
  where: number;
  /** The place ONLINE RESULTS says this player finished (0 = first), -1 when none. */
  yourPlace: number;
  /** The laps the CREATE ROOM screen shows. */
  createLaps: number;
  /** The track the CREATE ROOM screen shows (race 0-5, circuit 0-3, battle 0-7, stunt 0-3). */
  createTrack: number;
  /** The MAX PLAYERS the CREATE ROOM screen shows (2-16). */
  createMax: number;
  /** The MODE the CREATE ROOM screen shows (0 race, 1 circuit, 2 battle, 3 stunt). */
  createMode: number;
  /** The MINUTES the CREATE ROOM screen shows (a battle or stunt room's). */
  createMinutes: number;
  /** The game's car select (CHANGE CAR): the kind of the row under the cursor (10: TEAM), -1 while it is not on screen; the player's team (0-3). */
  carRowKind: number;
  carTeam: number;
  /** The game's state word (0x10: the MAIN MENU). */
  gameState: number;
  /** The screens' instance's field counter (a test holds a key until the game has run fields with it down, and up). */
  field: number;
  matches: MatchLog[];
  captureNext(name: string): void;
  /** The watched car when the match frame `name` was captured (null: not captured yet, or a screens frame). */
  shotCar(name: string): unknown;
  /** RUSH_CAR_PROBE=N: every N-th match frame drawn, what decides each car's body (web_car_body_state), with the tick. */
  carProbe(): unknown[];
  /** The car bodies the match's views drew (web_car_bodies), per match: frames checked, frames with a racing car's body missing, the cars
   * missing in the last such frame (bit per car), the last frame's ghosting cars and racing cars, the ghosting cars' translucent models;
   * the ghosting cars' frames, those with the body shown, the runs of shown frames and those shorter than 1.5 fields; the renderer's car body calls
   * with a GLB substitute over the frames drawn, those it did not draw, and the frames with one it did not draw (web_render_car_bodies). */
  carBodies(): CarBodyCounts[];
  /** RUSH_CAR_PROBE: every car's body state when the match frame `name` was captured. */
  shotBodies(name: string): unknown;
  memory(): MemoryReport;
  /** The screens' host state (rooms, room, match, results). */
  lobby(): unknown;
  /** Where the records screens' online view is (records_link.h records_online_where), and the records host's state. */
  recordsWhere: number;
  records(): unknown;
  /** The board runs started from RECORDS (RACE GHOST). */
  boardRuns: BoardRunLog[];
  /**
   * Tests: the current match's datagrams stop both ways from now on (with the browser context offline, a page that lost its network);
   * cutNetwork(false) lets them through again (a link that failed while both pages kept their lobby).
   */
  cutNetwork(on?: boolean): void;
  /** The race menu of the current match (race-menu.ts), null outside a race. */
  raceMenu(): RaceMenuState | null;
  /** The room link "Copy invite" made last (room-invite.ts), or null; copyInvite() makes one now. */
  inviteLink(): string | null;
  copyInvite(): Promise<string | null>;
}

export interface MatchLog {
  matchId: string;
  raceNo: number;
  seat: number;
  hostSeat: number;
  hashes: Record<string, string>;
  rollbacks: number;
  maxRollbackDepth: number;
  rollbackDepths: Record<string, number>;
  ticks: number;
  ticksSimulated: number;
  overTick: number | null;
  results: OnlineResults | null;
  notices: string[];
  linkStates: Record<string, string>;
  frames: number;
  pixelHashes: Record<string, number>;
  /** The host term (the protocol's epoch) and its host at the end; every host change seen. */
  term: number;
  hostChanges: { atTick: number; atMs: number; term: number; hostSeat: number; how: string }[];
  /** The timeline events of the canonical log (AI takeover 1, human return 2, park 3, host change 4). */
  events: { tick: number; type: number; seat: number }[];
  /** Every wall-clock gap of more than a second without a new canonical tick: when it ended, how long, the tick it ended at. */
  canonicalGaps: { endMs: number; ms: number; tick: number }[];
  beginMs: number;
  /** How late after tick 0 (the lobby's startAt) this peer started its session. */
  lateMs: number;
  stats: Record<string, number>;
  /** Where the display frames' work went (MatchInstance.cost), and the ticks per frame. */
  cost?: Record<string, Record<string, number>>;
  /** The first frames over 16.7 ms, with their step's cost. */
  heavyFrames?: Record<string, number>[];
  /** Every desync of this peer and its re-sync (NetMatch.desyncs), and the forced desync's flip (RUSH_TEST_DESYNC_TICK). */
  desyncs: DesyncRecord[];
  corrupted: { tick: number; address: number; what: string } | null;
  /** The "connection lost" notice: how many times it showed, for how long in all (ms), whether it is up now, whether the player left. */
  connectionLost: { timesShown: number; shownMs: number; shown: boolean; left: boolean };
  /** The player left the race through the race menu's LEAVE RACE. */
  leftRace: boolean;
  /** The renderer's warm-up before tick 0 (the race's first frame drawn while the clock has not started yet), ms. */
  prewarmMs: number;
  cpuBenchMs: number;
  /** The race's net stats (web/online/src/net-stats.ts NetStats.summary). */
  netStats?: Record<string, unknown>;
  /** A spectator's race (WATCH RACE, seat -1): the tick its state came from, the snapshot (its size, the host's cost to make it, its
   *  transfer, inflate and write), the cars watched, the stream's counts. */
  watching?: Record<string, unknown>;
  /** The timeline host's spectators: the WATCHes, snapshots made (size, cost), bytes and ticks sent (spectator-service.ts). */
  spectators?: Record<string, unknown>;
}

interface MemoryReport {
  screensWasmBytes: number;
  matchWasmBytes: number;
  zones: Record<string, number[]>;
  jsHeapBytes: number;
}

const HEAVY_FRAMES_KEPT = 400;
/** The u32 counts web_view_counts writes. */
const VIEW_COUNTS = 9;
const round2 = (x: number) => Math.round(x * 100) / 100;
/** The i32 counts web_car_bodies writes (render/ghost_car.h CAR_BODIES_COUNTS: 11, then two per band of GRACE_BANDS). */
const GRACE_BANDS = 4;
const CAR_BODIES_COUNTS = 11 + 2 * GRACE_BANDS;
/** The heartbeat's period, and how long after a display frame's step the protocol waits for the next one before it runs alone. */
const HEARTBEAT_MS = 50;

/**
 * A heartbeat that keeps ticking when the display frames do not: a Worker's timer posts to the page (a hidden tab's own timers are
 * throttled to once a second, and it gets no animation frames at all); a page timer where a Worker cannot be made.
 */
function startHeartbeat(beat: () => void): { stop(): void } {
  try {
    const url = URL.createObjectURL(new Blob([`setInterval(() => postMessage(0), ${HEARTBEAT_MS});`], { type: 'text/javascript' }));
    const worker = new Worker(url);
    worker.onmessage = () => beat();
    return {
      stop: () => {
        worker.terminate();
        URL.revokeObjectURL(url);
      },
    };
  } catch {
    const timer = setInterval(beat, HEARTBEAT_MS);
    return { stop: () => clearInterval(timer) };
  }
}

const LINGER_MS = 3000; // after the end: keep the session running so the other peers get every canonical tick and hash
/** The linger after the end: LINGER_MS, or RUSH_LINGER_MS (tests: a longer one reaches the game's post-race state, which is not drawn online). */
export const lingerMs = (settings: Record<string, string>) => Number(settings.RUSH_LINGER_MS || LINGER_MS);

export async function startOnlinePage(app: RushApp): Promise<void> {
  const settings = app.settings;
  const lobbyUrl = settings.RUSH_ONLINE_LOBBY;
  const storage = (() => {
    try {
      return window.localStorage;
    } catch {
      return null;
    }
  })();
  // the player's identity on the boards, shared with the leaderboard page: the ONLINE screens start with its name
  // (a new browser's first name is a random adjective + animal: leaderboard-client.ts loadIdentity)
  const identity = loadIdentity(storage);
  if (settings.RUSH_ONLINE_NAME) identity.name = settings.RUSH_ONLINE_NAME.toUpperCase();
  saveIdentity(storage, identity);
  const firstName = identity.name;
  const page: PageState = {
    phase: 'loading',
    error: null,
    name: firstName,
    where: -1,
    gameState: 0,
    field: 0,
    yourPlace: -1,
    createLaps: 0,
    createTrack: 0,
    createMax: 0,
    createMode: 0,
    createMinutes: 0,
    carRowKind: -1,
    carTeam: 0,
    matches: [],
    captureNext: (name) => pendingCaptures.push(name),
    shotCar: (name) => shotCars[name] ?? null,
    carProbe: () => carProbeSamples,
    carBodies: () => carBodyCounts,
    shotBodies: (name) => shotBodies[name] ?? null,
    memory: () => memoryReport(),
    lobby: () => structuredClone(host.state),
    recordsWhere: -1,
    records: () => structuredClone(records.state),
    boardRuns: [],
    cutNetwork: (on = true) => match?.cutNetwork(on),
    raceMenu: () => match?.raceMenuState() ?? null,
    inviteLink: () => inviteButton?.lastLink ?? null,
    copyInvite: async () => (await inviteButton?.copy()) ?? null,
  };
  let inviteButton: RoomInviteButton | null = null;
  (window as unknown as { rushOnline: PageState }).rushOnline = page;
  const pendingCaptures: string[] = [];
  const fail = (e: unknown) => {
    page.phase = 'error';
    page.error = e instanceof Error ? `${e.message}\n${e.stack ?? ''}` : String(e);
    app.status('online: ' + page.error);
    console.error('[online] ' + page.error);
  };

  // ---- the screens' instance
  const screensCanvas = app.firstCanvas;
  const screens = await app.createInstance({
    canvas: screensCanvas,
    env: { RUSH_ONLINE: '1', RUSH_ONLINE_HOST: 'page' },
    label: 'screens',
  });
  const port = new WasmScreensPort(screens);
  // the records screens' online source: installed before the boot reaches a records screen
  const buildId = await fetch('build-id.json')
    .then((r) => (r.ok ? (r.json() as Promise<{ buildId: string }>) : null))
    .then((j) => j?.buildId ?? null)
    .catch(() => null);
  const leaderboards = new LeaderboardClient(lobbyUrl, identity);
  const recordsPort = new WasmRecordsPort(screens);
  const pad = new LocalPad();
  let padModule: SoloModule | null = null;
  let padTicks = 0;
  const boardRuns: BoardRuns = new BoardRuns({
    app: app as unknown as SoloApp,
    client: leaderboards,
    host: () => records,
    buildId,
    pad: (m) => {
      if (settings.RUSH_ONLINE_AUTOPILOT !== '1') return pad.read();
      // tests: RUSH_ONLINE_AUTOPILOT_DELAY=N gives the board run's first N ticks the player's own pad (no key held: the car waits on the
      // grid, its ghost then ahead, in view; a key held: the player drives those ticks), then the drone pilot drives
      if (m !== padModule) [padModule, padTicks] = [m, 0];
      return padTicks++ < Number(settings.RUSH_ONLINE_AUTOPILOT_DELAY || 0) ? pad.read() : autopilotPad(m._gcb_web_autopilot_stick(0));
    },
    autopilot: settings.RUSH_ONLINE_AUTOPILOT === '1',
    fastTicks: Number(settings.RUSH_LB_TICKS_PER_FRAME || 0),
    takeScreen: () => (page.phase = 'board-run'),
    giveScreenBack: () => backToScreens(),
    onFrame: (m) => requestCapture(m as unknown as AppModule),
    log: (line) => console.log(line),
  });
  page.boardRuns = boardRuns.runs;
  const records = new RecordsHost([recordsPort], leaderboards, {
    buildId,
    playerName: firstName,
    raceGhost: (request) => boardRuns.raceGhost(request),
    trial: (request) => boardRuns.trial(request),
    log: (line) => console.log(line),
  });
  records.publish();
  void records.setPlayerName(firstName);
  let recordsName = firstName;
  // the identity's secret makes this browser the same lobby player on every visit: a reload takes back its room seat
  const client = new LobbyClient(lobbyUrl, { browserSecret: identity.secret });
  const host = new LobbyScreensHost(client, port, { pollMs: 1000 });
  // a closing tab leaves its room now (best effort); without it the seat goes when its presence expires
  window.addEventListener('pagehide', () => host.leaveOnUnload((url, body) => navigator.sendBeacon(url, body)));
  await host.connect(firstName);
  host.startLoop(100);
  page.phase = 'screens';
  // the room link (room-invite.ts): a page opened with ?room=<code> joins that room, after the session (connect above; shell.js redeemed the
  // link's ?invite= before this page started), and the game opens its ONLINE screens wherever it is: the room lobby, or ONLINE with the
  // reason the join failed. The game takes the request when its front end gets to the title, attract or MAIN MENU (online_link.h).
  const roomFromLink = takeRoomLink();
  if (roomFromLink) {
    console.log(`[online] room link: joining room ${roomFromLink}`);
    void host.joinFromLink(roomFromLink).then(() => {
      const r = host.state.room;
      console.log(r.in_room ? `[online] room link: in room ${r.code}` : `[online] room link: not joined: ${host.state.status}`);
    });
  }
  inviteButton = new RoomInviteButton(host, client, () => page.phase === 'screens' && !match?.onScreen && !boardRuns.active);
  setInterval(() => inviteButton?.update(), 250);
  app.audioAttach(screens);
  void app.audioContextStart();
  const savePak = app.pakSaver(screens);
  const hostStatics = await loadHostStatics(settings.RUSH_ROLLBACK_EXCLUDE_HOST !== '0');

  let match: MatchInstance | WorkerMatch | null = null;
  // an online race simulates in a Worker and draws here (worker-match.ts), unless ?RUSH_SIM_WORKER=0, the desync digests or the sound's
  // capture ask for the match simulated on the page (MatchInstance)
  const simInWorker = settings.RUSH_SIM_WORKER !== '0' && settings.RUSH_DEBUG_DIGEST_TICK === undefined && settings.RUSH_AUDIO_CAPTURE !== '1' &&
    typeof Worker !== 'undefined';
  const workerContext = () => ({
    app, settings, page, host, client, pad, screensCanvas, hostStatics, carBodyCounts, carProbeEvery, carProbeSamples, shotCars,
    slowDeviceBenchMs: Number(settings.RUSH_SLOW_DEVICE_BENCH_MS || SLOW_DEVICE_BENCH_MS), fail, backToScreens,
    requestCapture: (m: AppModule, carState?: () => unknown) => requestCapture(m, carState),
    capturePending: () => pendingCaptures.length > 0,
  });
  let screensFrames = 0;

  /** The next capture asked for is taken of the frame the module draws next (web_capture_next; it lands in window.rushShots). */
  /** The watched car when each match frame was captured (name -> web_view_car_state), set by the match instance. */
  const shotCars: Record<string, unknown> = {};
  /** RUSH_CAR_PROBE samples (tests: web/test/online_e2e.mjs --car-probe) */
  const carProbeEvery = Number(settings.RUSH_CAR_PROBE || 0);
  /** The match frames interpolate on the draw clock (MatchInstance.frame); RUSH_VIEW_INTERP=0 draws each as built. */
  const viewInterp = settings.RUSH_VIEW_INTERP !== '0';
  /** A match page behind the clock skips draws to catch up (MatchInstance.frame). */
  const catchUpSkip = settings.RUSH_CATCH_UP_SKIP !== '0';
  const CATCH_UP_BEHIND_TICKS = 3, CATCH_UP_SKIP_MS = 100;
  const carProbeSamples: unknown[] = [];
  const shotBodies: Record<string, unknown> = {};
  /** web_car_bodies of each match this page played, the last frame's (window.rushOnline.carBodies) */
  const carBodyCounts: CarBodyCounts[] = [];
  let carProbeFrames = 0;
  function requestCapture(m: AppModule, carState?: () => unknown, carBodies?: () => unknown) {
    const name = pendingCaptures.shift();
    if (!name) return;
    if (carState) shotCars[name] = carState();
    if (carBodies && carProbeEvery > 0) shotBodies[name] = carBodies();
    const bytes = new TextEncoder().encode(`${name}.png`);
    const p = m._web_malloc(bytes.length + 1);
    m.HEAPU8.set(bytes, p);
    m.HEAPU8[p + bytes.length] = 0;
    m._web_capture_next(p);
    m._web_free(p);
  }

  let preparedFor: string | null = null;
  function screensFrame() {
    if (match?.onScreen || boardRuns.active) return;
    try {
      app.pollGamepad(screens);
      requestCapture(screens);
      screens._web_frame();
      app.audioPump(screens);
      savePak();
      page.where = screens._web_online_screens_where();
      page.gameState = screens._web_game_state() >>> 0;
      page.field = screens._web_field();
      page.yourPlace = screens._web_online_your_place();
      page.createLaps = screens._web_online_create_laps();
      page.createTrack = screens._web_online_create_track();
      page.createMax = screens._web_online_create_max();
      page.createMode = screens._web_online_create_mode();
      page.createMinutes = screens._web_online_create_minutes();
      page.carRowKind = screens._web_online_car_row_kind();
      page.carTeam = screens._web_online_car_team();
      page.name = host.state.player_name;
      records.pump();
      page.recordsWhere = recordsPort.where();
      // the lobby's name is upper-cased: the stored one keeps its CamelCase while only the case differs
      if (host.state.player_name && host.state.player_name !== recordsName.toUpperCase()) {
        // the ONLINE screens' NAME: the player's name on the boards too
        recordsName = host.state.player_name;
        identity.name = recordsName;
        saveIdentity(storage, identity);
        void records.setPlayerName(recordsName);
      }
      if (boardRuns.active) return;
      screensFrames++;
      if (screensFrames % 30 === 0)
        app.status(`online: ${host.state.player_name} field ${screens._web_field()}` + (app.audioRunning() ? '' : '  (press a key or click for sound)'));
      // the match instance is made as soon as the lobby's request arrives: its canonical start and its links are ready by the
      // request's startAt, when the screens' countdown ends (the screens' own hand-over, takeMatchStart, is then only a signal)
      port.takeMatchStart();
      const request = host.matchRequest;
      if (request && !match && preparedFor !== request.matchId && host.state.match.valid) {
        preparedFor = request.matchId;
        match = simInWorker ? new WorkerMatch(workerContext(), encodeMatch(host.state.match), request)
                            : new MatchInstance(encodeMatch(host.state.match), request);
      }
      // WATCH RACE (a player with no seat in the room's running race): that race, watched (worker-match.ts watch mode)
      const watchRequest = host.takeWatchRequest();
      if (watchRequest && !match) {
        console.log(`[online] WATCH RACE: match ${watchRequest.matchId}`);
        // the match begun as its host's machine began it, on the host's seat (the view seat): the start every racer has, which the
        // host's snapshot is a change of (the spectator's view moves to the car it watches once the snapshot is in)
        const hostPlayer = watchRequest.seats.find((x) => x.seat === watchRequest.hostSeat)?.playerId ?? null;
        match = new WorkerMatch(workerContext(), encodeMatch(matchFromBackend(watchRequest, hostPlayer, host.serverNow())), watchRequest, true);
      }
      if (match?.onScreen) return;
    } catch (e) {
      fail(e);
      return;
    }
    requestAnimationFrame(screensFrame);
  }

  function backToScreens() {
    match = null;
    screensCanvas.style.display = '';
    screens._web_input_flush();
    app.audioAttach(screens);
    page.phase = 'screens';
    requestAnimationFrame(screensFrame);
  }

  function memoryReport(): MemoryReport {
    const zones: Record<string, number[]> = {};
    const read = (m: AppModule, label: string) => {
      const out = m._web_malloc(20);
      for (const z of [0, 1]) {
        m._web_heap_zone(z, out);
        const v = new Uint32Array(m.HEAPU8.buffer, out, 5);
        zones[`${label}.${z ? 'view' : 'sim'}`] = [v[0], v[1], v[2], v[3], v[4]];
      }
      m._web_free(out);
    };
    read(screens, 'screens');
    if (match?.module) read(match.module, 'match');
    const perf = performance as unknown as { memory?: { usedJSHeapSize: number } };
    return {
      screensWasmBytes: screens.HEAPU8.buffer.byteLength,
      matchWasmBytes: match?.module ? match.module.HEAPU8.buffer.byteLength : 0,
      zones,
      jsHeapBytes: perf.memory?.usedJSHeapSize ?? 0,
    };
  }

  /** One match: its instance, its transport, its run, from the canonical start to the results. */
  class MatchInstance {
    module: AppModule | null = null;
    private canvas: HTMLCanvasElement;
    private transport: StarTransport | null = null;
    private run: OnlineMatchRun | null = null;
    private readonly log: MatchLog;
    private finishedAt = 0;
    private frames = 0;
    /** The heartbeat that runs the protocol between display frames (a hidden tab has none, slow frames leave gaps). */
    private heartbeat: { stop(): void } | null = null;
    /** When the last display frame's step ran, and when the canonical log last grew (the "connection lost" notice's clock). */
    private lastStepAt = 0;
    private canonicalSeen = -1;
    private canonicalChangedAt = 0;
    private notice: ConnectionLostNotice | null = null;
    /** When the last datagram came from any peer; whether this host is cut off (no peer heard, the lobby unreachable). */
    private lastDatagramAt = 0;
    private hostCutOff = false;
    private lobbyProbe: { at: number; pending: boolean } = { at: 0, pending: false };
    /** Tests (cutNetwork): no datagram goes out or comes in. */
    private networkCut = false;
    /** The race's net stats (net-stats-page.ts), and whether they went to the lobby. */
    private netStats: MatchNetStats | null = null;
    private netStatsSent = false;
    /** When the last display frame ended (performance.now), for the frame governor. */
    private lastFrameAt = 0;
    /** When the match frame was last drawn (Date.now), and the display frames that skipped the draw to catch up. */
    private lastDrawAt = 0;
    /** The last display frame's interval (ms): what the next one will take, about. */
    private lastFrameMs = 0;
    private drawsSkipped = 0;
    /** This peer's spectators while it is the timeline host (spectator-service.ts). */
    private readonly spectators = new SpectatorService();

    cutNetwork(on = true) {
      this.networkCut = on;
      console.log(on ? '[online] test: the network is cut' : '[online] test: the network is back');
    }
    /** START / Escape: the race menu over the running race (an online race never pauses); its car coasts while it is open. */
    private menu: RaceMenu | null = null;
    raceMenuState(): RaceMenuState | null {
      return this.menu?.state ?? null;
    }
    private readonly timing = { stepMs: 0, stepMsMax: 0, ticksPerStepMax: 0, drawMs: 0, canonicalGapMaxMs: 0, simulatedGapMaxMs: 0 };
    /** The work of each display frame (step + draw, ms) in 0.25 ms buckets up to 100 ms (the last bucket takes the rest): its p50 / p95 / p99. */
    private readonly frameWork = new Uint32Array(401);
    /** Where the display frames' work went: summed over every frame, and over the frames of more than 16.7 ms (one 60 Hz frame). */
    private readonly cost = { all: { frames: 0, stepMs: 0, drawMs: 0, builds: 0, buildMs: 0, texMisses: 0, ...emptyStepCost() },
                              heavy: { frames: 0, stepMs: 0, drawMs: 0, builds: 0, buildMs: 0, texMisses: 0, ...emptyStepCost() } };
    /** The first HEAVY_FRAMES_KEPT frames over 16.7 ms, each with its step's cost (builds: the frames the renderer's build made in it). */
    private readonly heavyFrames: Record<string, number>[] = [];
    /** The view side's counts buffer (web_view_counts), read around every step: the frames built and their build time. */
    private countsPtr = 0;
    private builtCounts(): { frames: number; us: number; texMisses: number; texResets: number } {
      const m = this.module!;
      if (!this.countsPtr) this.countsPtr = m._web_malloc(VIEW_COUNTS * 4);
      m._web_view_counts(this.countsPtr);
      const v = new Uint32Array(m.HEAPU8.buffer, this.countsPtr, VIEW_COUNTS);
      return { frames: v[0], us: v[4], texMisses: v[6], texResets: v[7] };
    }
    /** Ticks simulated per display frame (0..40, the last bucket takes the rest). */
    private readonly ticksPerFrame = new Uint32Array(41);
    /**
     * Wall-clock freezes: the longest time without a new canonical tick (what a player at full speed would see stall, less the
     * rollback window it may predict ahead), and without a new simulated tick (what this page showed).
     */
    private readonly gaps = { canonical: -1, canonicalAt: 0, simulated: -1, simulatedAt: 0 };

    constructor(
      private readonly onlineMatch: Uint8Array,
      private readonly request: MatchRequest,
    ) {
      page.phase = 'starting';
      const seat = host.state.match.your_seat;
      this.log = {
        matchId: request.matchId,
        raceNo: request.raceNo,
        seat,
        hostSeat: request.hostSeat,
        hashes: {},
        rollbacks: 0,
        maxRollbackDepth: 0,
        rollbackDepths: {},
        ticks: -1,
        ticksSimulated: 0,
        overTick: null,
        results: null,
        notices: [],
        linkStates: {},
        frames: 0,
        pixelHashes: {},
        term: 0,
        hostChanges: [],
        events: [],
        canonicalGaps: [],
        beginMs: 0,
        lateMs: 0,
        stats: {},
        desyncs: [],
        corrupted: null,
        connectionLost: { timesShown: 0, shownMs: 0, shown: false, left: false },
        leftRace: false,
        prewarmMs: 0,
        cpuBenchMs: 0,
      };
      page.matches.push(this.log);
      this.canvas = document.createElement('canvas');
      this.canvas.width = screensCanvas.width;
      this.canvas.height = screensCanvas.height;
      this.canvas.className = screensCanvas.className;
      this.canvas.tabIndex = 0;
      app.sizeCanvas(this.canvas);
      this.canvas.style.display = 'none';
      screensCanvas.after(this.canvas);
      this.start().catch((e) => {
        fail(e);
        this.close();
      });
    }

    private async start() {
      const request = this.request;
      const seat = this.log.seat;
      console.log(`[online] match ${request.matchId}: seat ${seat} of ${request.seatCount}, host seat ${request.hostSeat}`);
      // a slow device gets the original look from the instance's start (a look changed on a made instance leaves car bodies undrawn)
      this.log.cpuBenchMs = await deviceBench(app, Number(settings.RUSH_SLOW_DEVICE_BENCH_MS || SLOW_DEVICE_BENCH_MS));
      const m = await app.createInstance({
        canvas: this.canvas,
        // the page settings it takes: RUSH_GHOSTING (view only: how a car in its grace period after a re-placement is drawn,
        // render/ghost_car.h), RUSH_SOUND_TRACE=1 (development: every sound the game starts on the console, gcb_match.c sound_trace) and
        // RUSH_SMOOTH=0 (view only: the other cars drawn as simulated, not eased after a rollback's correction: race/car_view_smooth.h)
        env: { RUSH_MATCH_INSTANCE: '1',
               ...Object.fromEntries(['RUSH_GHOSTING', 'RUSH_SOUND_TRACE', 'RUSH_SMOOTH'].filter((k) => settings[k]).map((k) => [k, settings[k]])) },
        label: 'match',
        pak: false,
        inheritSettings: false,
      });
      this.module = m;
      if (hostStatics.length) {
        const ptr = m._web_malloc(hostStatics.length * 8);
        const words = new Uint32Array(m.HEAPU8.buffer, ptr, hostStatics.length * 2);
        hostStatics.forEach(([lo, hi], i) => {
          words[2 * i] = lo;
          words[2 * i + 1] = hi;
        });
        m._web_snapshot_exclude(ptr, hostStatics.length);
        m._web_free(ptr);
      }
      // the transport first: its signalling runs while the canonical start below holds the page
      const players: SeatPlayer[] = request.seats
        .filter((s) => (s.kind === 'human' || s.kind === 'parked') && s.playerId)
        .map((s) => ({ seat: s.seat, playerId: s.playerId! }));
      const ice = settings.RUSH_ICE === 'none' ? [] : (await iceServers(client)).iceServers;
      let conditioner: LinkConditioner | null = null;
      const deliver = (from: number, bytes: Uint8Array) => this.run?.receive(from, bytes, Date.now());
      const transport = new StarTransport({
        signal: new SignalChannel(client, request.roomId, { waitMs: 2000 }),
        selfSeat: seat,
        hostSeat: request.hostSeat,
        players,
        iceServers: ice,
      ...(settings.RUSH_ICE === 'relay' ? { iceTransportPolicy: 'relay' as const } : {}),
        matchId: request.matchId,
        // the lobby moved the host term: the star has moved already; the session follows
        onHostTerm: (t) => this.hostTerm(t.hostSeat, t.term, t.resumeAt, 'lobby signal'),
        onMessage: (from, bytes) => {
          if (this.networkCut) return;
          if (this.spectators.take(from, bytes, Date.now())) return;   // a spectator's link: reliable, never conditioned
          this.lastDatagramAt = Date.now();
          if (conditioner) conditioner.deliver(from, bytes);
          else deliver(from, bytes);
        },
        onLinkState: (s, state, reason) => {
          if (isSpectatorLink(s)) {
            if (state === 'closed') this.spectators.drop(s);
            console.log(`[online] spectator link ${s}: ${state}${reason ? ` - ${reason}` : ''}`);
            return;
          }
          this.log.linkStates[String(s)] = state;
          const errors = this.transport?.errors.length ? ` (transport errors: ${this.transport.errors.join('; ')})` : '';
          console.log(`[online] link to seat ${s}: ${state}${reason ? ` - ${reason}` : ''}${errors}`);
        },
      });
      this.transport = transport;
      let sender: DatagramSender = transport;
      const delayMs = Number(settings.RUSH_NET_DELAY_MS || 0);
      const jitterMs = Number(settings.RUSH_NET_JITTER_MS || 0);
      const loss = Number(settings.RUSH_NET_LOSS || 0);
      if (delayMs > 0 || jitterMs > 0 || loss > 0) {
        conditioner = new LinkConditioner({ delayMs, jitterMs, loss, seed: 2049 + seat }, transport, deliver);
        sender = conditioner;
        console.log(`[online] link conditioned: ${delayMs} ms + jitter ${jitterMs} ms, loss ${loss}`);
      }
      await transport.start();
      const autopilot = settings.RUSH_ONLINE_AUTOPILOT === '1';
      this.run = new OnlineMatchRun({
        module: m,
        request,
        onlineMatch: this.onlineMatch,
        seat,
        transport: { send: (to, bytes) => !this.networkCut && sender.send(to, bytes) },
        serverOffsetMs: host.localMinusServerMs,
        localPad: (run) => (this.menu?.isOpen ? NEUTRAL_INPUT : withoutPause(autopilot ? autopilotPad(run.autopilotStick()) : pad.read())),
        snapshotEvery: settings.RUSH_SNAPSHOT_EVERY ? Number(settings.RUSH_SNAPSHOT_EVERY) : 'frontier',
        maxTicksPerStep: Number(settings.RUSH_MAX_TICKS_PER_FRAME || 8),
        maxTicksWithFrame: Number(settings.RUSH_MAX_TICKS_WITH_FRAME || 4),
        answerAtOnce: settings.RUSH_NET_ANSWER_AT_ONCE !== '0',
        // a peer that cannot keep its simulation at the clock runs a little behind it (?RUSH_TIME_SYNC=0: catches up in bursts instead)
        timeSync: settings.RUSH_TIME_SYNC !== '0',
        // the star has no links between peers, so the peers cannot agree on a new host among themselves (two of them that each
        // claimed it once split the match): the lobby is the arbiter. A peer reports a silent host (host-lost), the lobby moves
        // the host term on a majority of reports and signals it to everyone, and the star re-forms around the new host.
        config: {
          hostArbiter: 'lobby',
          // a peer whose inputs reach the host late schedules them further ahead (?RUSH_ADAPTIVE_DELAY=0: the request's fixed delay)
          adaptiveInputDelay: settings.RUSH_ADAPTIVE_DELAY !== '0',
          // the pad in the tick it is read at any round trip (?RUSH_INPUT_DELAY=N), not held at half the round trip (?RUSH_DELAY_RTT_FLOOR=1)
          inputDelay: Number(settings.RUSH_INPUT_DELAY ?? INPUT_DELAY),
          inputDelayRttFloor: settings.RUSH_DELAY_RTT_FLOOR === '1',
          // how far a peer predicts past its newest canonical tick before it holds (?RUSH_ROLLBACK_WINDOW=N): 8, the usual rollback cap; a
          // slow peer stays within it by the time sync (timeSync) rather than by predicting deeper
          rollbackWindow: Number(settings.RUSH_ROLLBACK_WINDOW || 8),
          // deeper with the round trip, and the input delay at most MAX_INPUT_DELAY (worker-match.ts)
          adaptiveWindow: settings.RUSH_ADAPTIVE_WINDOW !== '0',
          maxInputDelay: Number(settings.RUSH_MAX_INPUT_DELAY || MAX_INPUT_DELAY),
          hostTimeoutMs: Number(settings.RUSH_HOST_TIMEOUT_MS || 1200),
          gatherTimeoutMs: Number(settings.RUSH_GATHER_TIMEOUT_MS || 1500),   // late peers catch up after (the new host's ticks win)
          relinkGraceMs: 10000,
          // the race's first frames are its heaviest (texture uploads, the model trees): a host slow there is not gone
          startGraceMs: Number(settings.RUSH_START_GRACE_MS || 6000),
        },
      });
      this.run.debugTick = Number(settings.RUSH_DEBUG_DIGEST_TICK ?? -1);
      this.run.debugStacks = settings.RUSH_DEBUG_STACKS === '1';
      // the forced-desync test: one hashed byte of this peer's state flipped at this tick
      if (settings.RUSH_TEST_DESYNC_TICK) this.run.corruptAfterTick = Number(settings.RUSH_TEST_DESYNC_TICK);
      const debugRun = this.run;
      Object.assign(page, {
        debugBlocks: (tick?: number) => (tick === undefined ? debugRun.debugBlocks : debugRun.debugBlocksByTick[tick] ?? null),
        debugStartBlocks: () => debugRun.debugStartBlocks,
        debugTickDigests: () => debugRun.debugTickDigests,
        debugInputs: () => debugRun.debugInputs,
        // the hashed bytes after RUSH_DEBUG_DIGEST_TICK at [address, address + n), and what the byte at an address is
        debugBytes: (address: number, n: number) => {
          const img = debugRun.debugImage;
          return img ? Array.from(img.bytes.subarray(address - img.lo, address - img.lo + n)) : null;
        },
        describeAddress: (address: number) => debugRun.describeAddress(address),
        // the watched car now (web_view_car_state): what a captured frame shows of it
        carState: () => this.carState(),
      });
      const t0 = performance.now();
      this.run.begin();
      this.log.beginMs = Math.round(performance.now() - t0);
      console.log(`[online] canonical start in ${this.log.beginMs} ms`);
      this.prewarm();
      // the links up before the session's clock starts (at most 15 s: a missing peer is then the protocol's to handle)
      const linkDeadline = Date.now() + 15000;
      while (Date.now() < linkDeadline && !transport.remoteSeats().every((s) => transport.linkState(s) === 'open'))
        await new Promise((r) => setTimeout(r, 50));
      // the match takes the screen at the request's tick 0 (the lobby's startAt, on this machine's clock)
      const startLocal = request.startAt + host.localMinusServerMs;
      // tests (RUSH_TEST_LATE_START_MS): this page starts that much after tick 0, as a page whose start-up ran long does
      const lateStart = startLocal + Number(settings.RUSH_TEST_LATE_START_MS || 0);
      while (Date.now() < lateStart) await new Promise((r) => setTimeout(r, 10));
      this.log.lateMs = Date.now() - startLocal;
      this.onScreen = true;
      screensCanvas.style.display = 'none';
      this.canvas.style.display = '';
      this.run.startSession(Date.now());
      const t = this.termBeforeStart;
      if (t) this.run.net.session.lobbyHost(t.hostSeat, t.term, Date.now(), t.resumeAt);
      this.netStats = new MatchNetStats(m, this.run, transport, settings.RUSH_NETSTATS === '1');
      this.canonicalChangedAt = Date.now();
      this.lastDatagramAt = Date.now();
      this.heartbeat = startHeartbeat(() => this.pumpBetweenFrames());
      this.notice = new ConnectionLostNotice(document.body, () => void this.leave('connection lost'));
      this.menu = new RaceMenu(document.body, {
        openSettings: () => (window as unknown as { RushSite?: { openSettings(): void } }).RushSite?.openSettings(),
        settingsOpen: () => !(document.getElementById('settings')?.hidden ?? true),
        leave: () => void this.leave('left'),
        available: () => !this.notice?.shown && !this.finishedAt,
      });
      this.run.net.onDesync = (d, phase) => {
        if (phase === 'found')
          console.error(
            `[online] DESYNC at tick ${d.tick}: own hash ${d.ownHash}, majority ${d.majorityHash}; re-sync from ` +
              (d.how === 'agreed' ? `agreed tick ${d.from}` : 'the start') + ` (was at tick ${d.simulatedBefore})`,
          );
        else
          console.error(
            `[online] DESYNC at tick ${d.tick} re-synced in ${d.recoveryMs} ms (${d.ticksResimulated} ticks): hash now ${d.resimulatedHash}` +
              ` (${d.recovered ? 'the majority' : d.recovered === null ? 'unknown' : 'STILL DIFFERS'}); first difference: ` +
              (d.differences?.length ? d.differences.slice(0, 4).join('; ') : 'none found'),
          );
      };
      app.audioAttach(m);
      page.phase = 'racing';
      console.log(`[online] racing (${this.log.lateMs} ms after tick 0)`);
      requestAnimationFrame(() => this.frame());
    }

    /** The match is on screen (from its tick 0 to its results); the screens' instance waits meanwhile. */
    onScreen = false;

    private frame() {
      if (!this.run || !this.module) return; // closed (the player left the race)
      const run = this.run;
      const m = this.module;
      try {
        const now = Date.now();
        this.lastStepAt = now;
        app.pollGamepad(m);
        const built0 = this.builtCounts();
        const s0 = performance.now();
        const stalls0 = run.net.session.stats.stalls;
        const r = run.step(now);
        if (!this.networkCut) this.spectators.serve(run, (to, bytes) => this.transport?.send(to, bytes));
        const stepMs = performance.now() - s0;
        const stalled = run.net.session.stats.stalls !== stalls0;
        const built1 = this.builtCounts();
        this.trackGaps(now);
        this.updateNotice(now);
        this.timing.stepMs += stepMs;
        this.timing.stepMsMax = Math.max(this.timing.stepMsMax, stepMs);
        this.timing.ticksPerStepMax = Math.max(this.timing.ticksPerStepMax, r.simulated);
        for (const n of r.notices) {
          const text = JSON.stringify(n, (_k, v) => (typeof v === 'bigint' ? v.toString(16) : v));
          this.log.notices.push(text);
          if (n.type === 'desync') console.error('[online] DESYNC ' + text);
          if (n.type === 'host-silent') this.reportHostSilent(n.seat, n.epoch, n.humans, n.next);
          if (n.type === 'host-check') this.checkHostTerm();
          if (n.type === 'host-change') console.log(`[online] host: seat ${n.seat}, term ${n.epoch}, from tick ${n.tick}`);
        }
        const wantHash = settings.RUSH_PIXEL_HASH === '1' ? 1 : 0;
        requestCapture(m, () => this.carState(), () => this.carBodies());
        const d0 = performance.now();
        // a page behind the clock (a slow machine catching up) gives the frame's time to the simulation: no draw while it is more than
        // CATCH_UP_BEHIND_TICKS behind, for at most CATCH_UP_SKIP_MS at a time (?RUSH_CATCH_UP_SKIP=0: draws every frame)
        const behind = run.net.session.tickNow(now) - run.timeline.simulatedTick;
        // the skip never makes the picture older than CATCH_UP_SKIP_MS by the next frame's end: a slow page's frames are long, and a skip
        // there showed as a freeze (the next frame's work, about this one's, is added to the time since the last draw)
        const skipDraw = catchUpSkip && !wantHash && behind > CATCH_UP_BEHIND_TICKS && now - this.lastDrawAt + this.lastFrameMs < CATCH_UP_SKIP_MS;
        let pixels = 0;
        if (!skipDraw) {
          // the draw clock: the frames interpolate between the last two built at the timeline's tick now (?RUSH_VIEW_INTERP=0: drawn as built)
          m._web_match_set_present_tick?.(viewInterp ? run.net.session.tickNow(wallNow()) : -1);
          pixels = m._web_match_frame(wantHash);
          if (carProbeEvery > 0 && ++carProbeFrames % carProbeEvery === 0) carProbeSamples.push(this.carBodies());
          this.countCarBodies();
          this.lastDrawAt = now;
        } else this.drawsSkipped++;
        const drawMs = performance.now() - d0;
        this.timing.drawMs += drawMs;
        this.frameWork[Math.min(400, Math.floor((stepMs + drawMs) * 4))]++;
        this.ticksPerFrame[Math.min(40, r.simulated)]++;
        const builds = built1.frames - built0.frames, buildMs = ((built1.us - built0.us) >>> 0) / 1000;
        const heavy = stepMs + drawMs > 1000 / 60;
        for (const sum of heavy ? [this.cost.all, this.cost.heavy] : [this.cost.all]) {
          sum.frames++;
          sum.stepMs += stepMs;
          sum.drawMs += drawMs;
          sum.builds += builds;
          sum.buildMs += buildMs;
          sum.texMisses += built1.texMisses - built0.texMisses;
          for (const [k, v] of Object.entries(run.stepCost) as [keyof StepCost, number][]) sum[k] += v;
        }
        if (heavy && this.heavyFrames.length < HEAVY_FRAMES_KEPT)
          this.heavyFrames.push({ tick: run.timeline.simulatedTick, stepMs: round2(stepMs), drawMs: round2(drawMs), builds, buildMs: round2(buildMs),
            texMisses: built1.texMisses - built0.texMisses, texResets: built1.texResets - built0.texResets,
            ...Object.fromEntries(Object.entries(run.stepCost).map(([k, v]) => [k, round2(v)])) });
        this.frames++;
        if (wantHash) this.log.pixelHashes[String(run.timeline.simulatedTick)] = pixels >>> 0;
        app.audioPump(m);
        const frameAt = performance.now();
        app.frameGovernor?.(stepMs + drawMs, this.lastFrameAt ? frameAt - this.lastFrameAt : 0);
        this.lastFrameMs = this.lastFrameAt ? frameAt - this.lastFrameAt : 0;
        this.lastFrameAt = frameAt;
        this.netStats?.afterFrame(frameAt, r, stepMs, drawMs, stalled);
        this.sync();
        if (this.frames % 30 === 0)
          app.status(`online: tick ${run.timeline.simulatedTick} rollbacks ${run.net.session.stats.rollbacks}`);
        if (run.finished && !this.finishedAt) {
          this.finishedAt = now;
          page.phase = 'finishing';
          console.log(`[online] race over at tick ${run.overTick}: ${JSON.stringify(run.results)}`);
        }
        if (this.finishedAt && now - this.finishedAt >= lingerMs(settings)) {
          void this.finish();
          return;
        }
      } catch (e) {
        fail(e);
        this.close();
        return;
      }
      requestAnimationFrame(() => this.frame());
    }

    /** The watched car now (web_view_car_state): what a frame drawn now shows of it (camera 4: the wreck camera). */
    private bodyCounts: CarBodyCounts | null = null;

    /** web_car_bodies after a frame drawn: this match's entry of window.rushOnline.carBodies, and a console line at each frame with a
     * racing car's body missing (the views left its root hidden) */
    countCarBodies() {
      const m = this.module!;
      if (!m._web_car_bodies) return;
      const p = m._web_malloc(CAR_BODIES_COUNTS * 4);
      m._web_car_bodies(p);
      const v = new Int32Array(m.HEAPU8.buffer, p, CAR_BODIES_COUNTS);
      const now = { frames: v[0], framesMissing: v[1], missingCars: v[2] >>> 0, ghosting: v[3] >>> 0, racing: v[4], ghostModels: v[5],
                    graceFrames: v[6], graceShown: v[7], shownRuns: v[8], shortRuns: v[9], farCars: v[10] >>> 0,
                    graceBands: Array.from({ length: GRACE_BANDS }, (_, b) => ({ frames: v[11 + 2 * b], shown: v[12 + 2 * b] })),
                    renderedBodies: 0, renderedBodiesMissing: 0, renderFramesMissing: 0 };
      // the renderer's side (web_render_car_bodies): the car body calls with a GLB substitute in the frame drawn, and those it drew
      let renderedBodies = 0, missing = 0;
      if (m._web_render_car_bodies) {
        m._web_render_car_bodies(p);
        const rv = new Int32Array(m.HEAPU8.buffer, p, 2);
        renderedBodies = rv[0];
        missing = rv[0] - rv[1];
      }
      m._web_free(p);
      const before = this.bodyCounts;
      const rendered = {
        renderedBodies: (before?.renderedBodies ?? 0) + renderedBodies,
        renderedBodiesMissing: (before?.renderedBodiesMissing ?? 0) + missing,
        renderFramesMissing: (before?.renderFramesMissing ?? 0) + (missing > 0 ? 1 : 0),
      };
      if (missing > 0 && !(before && before.renderFramesMissing > 0))
        console.error(`[online] car body not drawn by the renderer: ${missing} of ${renderedBodies} at tick ${this.run!.timeline.simulatedTick}`);
      Object.assign(now, rendered);
      if (!this.bodyCounts) carBodyCounts.push((this.bodyCounts = now));
      else if (now.framesMissing > this.bodyCounts.framesMissing)
        console.error(`[online] car body missing: cars 0x${now.missingCars.toString(16)} at tick ${this.run!.timeline.simulatedTick}`);
      Object.assign(this.bodyCounts, now);
    }

    /** Every car's body state now (web_car_body_state: 16 i32 each), with the simulated tick. */
    carBodies() {
      const m = this.module!;
      const p = m._web_malloc(16 * 4);
      const cars: number[][] = [];
      for (let car = 0; car < 16; car++) {
        m._web_car_body_state(car, p);
        const v = Array.from(new Int32Array(m.HEAPU8.buffer, p, 16));
        if (v[0] === -1) break;
        cars.push(v);
      }
      m._web_free(p);
      return { tick: this.run!.timeline.simulatedTick, cars };
    }

    carState() {
      const m = this.module!;
      const p = m._web_malloc(9 * 4);
      m._web_view_car_state(p);
      const v = new Int32Array(m.HEAPU8.buffer, p, 9);
      const out = { tick: this.run!.timeline.simulatedTick, car: v[0], crash: v[1], wreck: v[2], respawnEvent: v[3], respawn: v[4],
                    camera: v[5], placeLocked: v[6], place: v[7], speed: v[8], nameTags: this.nameTags() };
      m._web_free(p);
      return out;
    }

    /** the name tags view 0 drew last frame: player, position on the framebuffer, alpha, depth (0: not depth tested), distance */
    nameTags() {
      const m = this.module!;
      const max = 16, fields = 6;
      const p = m._web_malloc((1 + max * fields) * 4);
      const n = m._web_name_tags(0, p, max);
      const v = new Int32Array(m.HEAPU8.buffer, p, 1 + max * fields);
      const tags = Array.from({ length: n }, (_, i) => {
        const o = 1 + i * fields;
        return { player: v[o], x: v[o + 1], y: v[o + 2], alpha: v[o + 3], depth: v[o + 4], distance: v[o + 5] };
      });
      m._web_free(p);
      return tags;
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

    private trackGaps(now: number) {
      const run = this.run!;
      const g = this.gaps;
      const canonical = run.net.session.log.last;
      const simulated = run.timeline.simulatedTick;
      if (g.canonical < 0 && canonical < 0) g.canonicalAt = now;
      if (canonical !== g.canonical) {
        if (g.canonical >= 0) {
          this.timing.canonicalGapMaxMs = Math.max(this.timing.canonicalGapMaxMs, now - g.canonicalAt);
          if (now - g.canonicalAt > 1000) this.log.canonicalGaps.push({ endMs: now, ms: now - g.canonicalAt, tick: canonical });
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

    /**
     * The race's first frame drawn before tick 0, while the page waits for the links and the start: the renderer is made, the
     * texture pack, the model trees and the track's paths load, and the shaders build here instead of in the first race frames
     * (684 ms in one frame measured, longer on a loaded machine: long enough for the peers to take this host for gone).
     * The machine is back at its start afterwards (OnlineMatchRun.warmUpView); the canvas is not on screen yet.
     */
    private prewarm() {
      if (settings.RUSH_VIEW_WARMUP === '0') {
        console.log('[online] RUSH_VIEW_WARMUP=0: no renderer warm-up before tick 0');
        return;
      }
      const m = this.module!;
      const t0 = performance.now();
      const warm = this.run!.warmUpView(
        () => m._web_match_frame(0),
        () => this.builtCounts(),
      );
      this.log.prewarmMs = Math.round(performance.now() - t0);
      console.log(`[online] renderer warmed up before tick 0 in ${this.log.prewarmMs} ms (${warm.ticks} ticks, ${warm.textures} textures)`);
    }

    /** The heartbeat: the protocol runs when no display frame has for a while (the next frame simulates and draws). */
    private pumpBetweenFrames() {
      const now = Date.now();
      if (!this.run || now - this.lastStepAt < HEARTBEAT_MS) return;
      try {
        this.run.pump(now);
      } catch (e) {
        fail(e);
        void this.close();
      }
    }

    /**
     * The "connection lost" notice (none after the race is over). A peer waits for the canonical ticks: how long the log has not grown.
     * A host makes its own, so it cannot tell that way: when no peer has been heard for NOTICE_AFTER_MS it asks the lobby. A lobby it
     * cannot reach means this page is cut off (the notice counts from the last datagram); a lobby that answers means the peers left
     * (no notice), or names a newer host term, which this page then follows.
     */
    private updateNotice(now: number) {
      const session = this.run!.net.session;
      const canonical = session.log.last;
      if (canonical !== this.canonicalSeen) {
        this.canonicalSeen = canonical;
        this.canonicalChangedAt = now;
      }
      const peerSilentMs = now - this.lastDatagramAt;
      const hostAlone = session.role === 'host' && this.transport!.remoteSeats().length > 0 && peerSilentMs >= NOTICE_AFTER_MS;
      if (hostAlone) this.probeLobby(now);
      else this.hostCutOff = false;
      const notice = this.notice;
      if (!notice) return;
      const waitingMs = this.finishedAt ? 0 : this.hostCutOff ? peerSilentMs : now - this.canonicalChangedAt;
      notice.update(now, waitingMs);
      this.log.connectionLost = { ...this.log.connectionLost, timesShown: notice.timesShown, shownMs: notice.shownMs, shown: notice.shown };
    }

    /** A host that hears no peer: is the lobby there, and does it still hold this host's term? (at most every 2 s) */
    private probeLobby(now: number) {
      const probe = this.lobbyProbe;
      if (probe.pending || now - probe.at < 2000) return;
      probe.pending = true;
      probe.at = now;
      client
        .getMatch(this.request.roomId)
        .then((r) => {
          this.hostCutOff = false;
          const t = r.hostTerm;
          if (t && t.matchId === this.request.matchId && this.run && t.term > this.run.net.session.epoch)
            this.hostTerm(t.hostSeat, t.term, t.resumeAt, 'lobby check');
        })
        .catch(() => {
          if (!this.hostCutOff) console.log('[online] no peer heard and the lobby unreachable: this page is cut off');
          this.hostCutOff = true;
        })
        .finally(() => (probe.pending = false));
    }

    /**
     * The player left the race: gave up on a lost connection, or chose LEAVE RACE in the race menu. The match instance goes and the
     * lobby hears that this game left the race; the other peers see the seat drop as for a lost connection (the drone takes it over,
     * and their results list it as DNF: left-seats.ts). A host that leaves hands the match on as a host that drops does (the lobby's
     * host-lost arbiter).
     */
    private async leave(why: 'connection lost' | 'left') {
      if (why === 'connection lost') this.log.connectionLost = { ...this.log.connectionLost, left: true, shown: false };
      else this.log.leftRace = true;
      this.sync();
      await this.close();
      await host
        .matchLeft(why === 'connection lost' ? 'CONNECTION LOST: YOU LEFT THE RACE' : 'YOU LEFT THE RACE')
        .catch((e: Error) => console.warn(`[online] leaving the race: ${e.message}`));
      backToScreens();
    }

    /** The results at the race's end, with the seats that left marked DNF (the same on every peer: the canonical events). */
    private finalResults(): OnlineResults | null {
      const run = this.run!;
      if (!run.results || run.overTick === null) return run.results;
      return markLeftSeats(run.results, run.net.session.log.allEvents(), run.overTick);
    }

    private lobbyAsk: Promise<void> | null = null;

    /** The host has been silent: tell the lobby (one report at a time; the session repeats them while it stays silent). */
    private reportHostSilent(hostSeat: number, term: number, humans: number[], next: number) {
      if (this.lobbyAsk || this.raceOverAtLobby) return;
      if (this.silentLogged !== `${hostSeat}/${term}`) console.log(`[online] host seat ${hostSeat} silent (term ${term}): reporting it`);
      this.silentLogged = `${hostSeat}/${term}`;
      this.lobbyAsk = client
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

    private raceOverAtLobby = false;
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

    /** Back from a freeze as the host: the lobby says whether this tab still is. */
    private checkHostTerm() {
      console.log('[online] this host was frozen, or a peer is on a newer term: asking the lobby for the host term');
      client
        .getMatch(this.request.roomId)
        .then((r) => {
          const t = r.hostTerm;
          if (!t || t.matchId !== this.request.matchId || !this.run) return;
          this.transport?.setHost(t.hostSeat);
          this.run.net.session.confirmHost(t.hostSeat, t.term, Date.now(), t.resumeAt);
          this.noteHost(t.hostSeat, t.term, 'host check');
        })
        .catch((e: Error) => console.warn(`[online] host check: ${e.message}`));
    }

    /** The lobby's host term (from its answer or its signal): the star around its host, the session on it. */
    /** A host term the lobby sent before the session started: the session takes it as it starts (it must not host a replaced term). */
    private termBeforeStart: { hostSeat: number; term: number; resumeAt: number } | null = null;

    private hostTerm(hostSeat: number, term: number, resumeAt: number, how: string) {
      this.transport?.setHost(hostSeat);
      if (!this.run?.started) {
        if (!this.termBeforeStart || term >= this.termBeforeStart.term) this.termBeforeStart = { hostSeat, term, resumeAt };
      } else this.run.net.session.lobbyHost(hostSeat, term, Date.now(), resumeAt);
      this.noteHost(hostSeat, term, how);
    }

    private noteHost(hostSeat: number, term: number, how: string) {
      const last = this.log.hostChanges[this.log.hostChanges.length - 1];
      if (term === 0 || (last && last.term >= term)) return;
      this.log.hostChanges.push({ atTick: this.run?.timeline.simulatedTick ?? -1, atMs: Date.now(), term, hostSeat, how });
      console.log(`[online] host term ${term}: seat ${hostSeat} (${how})`);
    }

    private sync() {
      const run = this.run!;
      const s = run.net.session.stats;
      this.log.hashes = Object.fromEntries([...run.hashes].map(([t, h]) => [String(t), h]));
      this.log.rollbacks = s.rollbacks;
      this.log.maxRollbackDepth = s.maxRollbackDepth;
      const depths: Record<string, number> = {};
      for (const rb of run.rollbacks) depths[String(rb.depth)] = (depths[String(rb.depth)] ?? 0) + 1;
      this.log.rollbackDepths = depths;
      this.log.ticks = run.timeline.simulatedTick;
      this.log.ticksSimulated = run.ticksSimulated;
      this.log.overTick = run.overTick;
      this.log.results = this.finalResults();
      this.log.frames = this.frames;
      this.log.hostSeat = run.net.session.hostSeat;
      this.log.term = run.net.session.epoch;
      this.log.events = run.net.session.log.allEvents();
      this.log.desyncs = run.net.desyncs.map((d) => ({ ...d }));
      this.log.corrupted = run.corrupted;
      this.log.stats = { ...s, rttMs: run.net.session.rttMs, canonicalTick: run.net.session.log.last, resyncs: run.net.resyncs, ...this.timing, ...this.frameWorkPercentiles(), ...this.viewCounts(), hashesNotHeld: run.net.hashesNotHeld, desyncsSuperseded: run.net.desyncsSuperseded, desyncsDeferred: run.net.desyncsDeferred, agreedTick: run.snapshots.agreedTick ?? -2, agreedPromotions: run.snapshots.agreedPromotions, agreedMissed: run.snapshots.agreedMissed, agreedDropped: run.snapshots.agreedDropped, snapshotPeakKept: run.snapshots.peakKept, snapshotPeakUndoBytes: run.snapshots.peakUndoBytes, snapshotPeakKeptBytes: run.snapshots.peakKeptBytes, snapshotBytesKept: run.snapshots.keptBytes, snapshotSaves: run.snapshots.saves, snapshotSaveMs: run.snapshots.saveMs, snapshotRestores: run.snapshots.restores, snapshotRestoreMs: run.snapshots.restoreMs, snapshotDeltaBytes: run.snapshots.deltaBytes, snapshotLastPieces: run.snapshots.lastSavePieces };
      this.log.heavyFrames = this.heavyFrames;
      this.log.spectators = this.spectators.summary();
      if (this.netStats && (this.frames % 30 === 0 || run.finished)) this.log.netStats = { ...this.netStats.stats.summary(), drawsSkipped: this.drawsSkipped };
      this.log.cost = { all: { ...this.cost.all }, heavy: { ...this.cost.heavy }, ticksPerFrame: Object.fromEntries([...this.ticksPerFrame].map((n, i) => [String(i), n]).filter(([, n]) => n)) };
    }

    private viewCounts(): Record<string, number> {
      const m = this.module!;
      const p = m._web_malloc(VIEW_COUNTS * 4);
      m._web_view_counts(p);
      const v = new Uint32Array(m.HEAPU8.buffer, p, VIEW_COUNTS);
      const out = { framesRecorded: v[0], framesSkipped: v[1], audioMixed: v[2], audioSkipped: v[3], texHits: v[5], texMisses: v[6], texResets: v[7], postRaceHidden: v[8] };
      m._web_free(p);
      return out;
    }

    private async finish() {
      this.sync();
      this.sendNetStats();
      const results = this.finalResults()!;
      await host.matchFinished(results);
      page.phase = 'results-sent';
      await this.close();
      backToScreens();
    }

    /** The race's net stats to the lobby (online/lib/server/netstats.ts), once; ?RUSH_NETSTATS_SEND=0: not sent. */
    private sendNetStats() {
      const stats = this.netStats;
      if (!stats || this.netStatsSent || settings.RUSH_NETSTATS_SEND === '0') return;
      this.netStatsSent = true;
      const summary = { ...stats.stats.summary(), ua: navigator.userAgent.slice(0, 160) };
      client.netStats(this.log.matchId, this.log.seat, summary).catch((e) => console.warn(`[online] net stats not sent: ${e}`));
    }

    private async close() {
      this.sendNetStats();
      this.netStats?.dispose();
      this.netStats = null;
      this.heartbeat?.stop();
      this.heartbeat = null;
      this.notice?.remove();
      this.notice = null;
      this.menu?.remove();
      this.menu = null;
      try {
        await this.transport?.close();
      } catch {
        /* the links are gone */
      }
      this.run?.dispose();
      if (this.module) app.destroyInstance(this.module);
      this.canvas.remove();
      this.module = null;
      this.run = null;
    }
  }

  requestAnimationFrame(screensFrame);
}

/** The host's statics of this build (web/tools/host_statics.py), which a snapshot leaves out. */
async function loadHostStatics(exclude: boolean): Promise<[number, number][]> {
  if (!exclude) {
    console.warn('[online] RUSH_ROLLBACK_EXCLUDE_HOST=0: snapshots keep the host statics');
    return [];
  }
  const r = await fetch('rush2049.host_statics.json');
  if (!r.ok) throw new Error(`rush2049.host_statics.json: ${r.status}`);
  const j = (await r.json()) as { ranges: [number, number][]; bytes: number };
  console.log(`[online] host statics left out of snapshots: ${j.ranges.length} ranges, ${j.bytes} bytes`);
  return j.ranges;
}
