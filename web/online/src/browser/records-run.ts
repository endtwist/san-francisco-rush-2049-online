/**
 * The game's records screens on the lobby's leaderboards (RECORDS and the post-race table; game/frontend/records_online.c), for
 * the online page's screens' instance (online-page.ts).
 *
 * RACE GHOST, from the menus to a run and back:
 *   1. the RECORDS screen posts RECORDS_ACT_RACE_GHOST (the board, the entry's run, its car); the RecordsHost hands it here;
 *   2. the entry's run (setup, input log) comes from the lobby; the screens' instance stops being stepped, with its RECORDS screen
 *      as it was, as the ONLINE screens wait during a match;
 *   3. a fresh match instance plays the board's direct start with the player's pad (solo-session.ts): the entry's car, a new
 *      seed, the entry's log replayed in a hidden ghost instance beside it. The match instance gets its own records port with
 *      board_run on, so its post-race top-5 table shows the online board;
 *   4. at the run's end the run is posted at once (the log up to its end): POSTING, then POSTED with the rank or FAILED, published
 *      into both instances; the match instance plays on through the game's post-race screens until the game leaves them;
 *   5. the match instance goes, the screens' instance carries on at RECORDS, which shows the posting and the board fetched again.
 * A run that did not finish, or was quit, posts nothing (NOT RANKED).
 *
 * TIME TRIAL (the MAIN MENU's row, boot_online.c) is the same run from the board the player picked (a race track's race time board in a
 * direction, or a stunt arena), with the car picked and the ghost picked: a board entry's run, the player's own best, or none. On a race
 * track a trial is the player's car alone (RunSetup.drones false: no drones; the ghost is drawn beside it), posted to the same boards. Without
 * a ghost, or when the ghost's run cannot be had, it is a plain run, posted all the same. Both kinds publish the ghost's name and result
 * on the board with the posting (RecordsPost.has_ghost), which the post-race table and TIME TRIAL show against the run's.
 */
import { boardsOfRun, type RunResult, type RunSetup } from '../../../../online/lib/leaderboards/boards.js';
import { decodeInputLog, encodeInputLog } from '../../../../online/lib/leaderboards/input-log.js';
import { packInput } from '../../../../online/lib/protocol/types.js';
import { LeaderboardClient, LeaderboardError, type StoredRun, type SubmitResult } from '../leaderboard-client.js';
import { RecordsHost, boardKeyOf, screenText, type RaceGhostRequest, type TrialRequest } from '../records-host.js';
import { RecordsMetric, RecordsPostState, type RecordsBoardKey } from '../records-layout.js';
import { WasmRecordsPort, type RecordsModuleExports } from '../wasm-records-port.js';
import { runSoloSession, type SoloApp, type SoloModule } from './solo-session.js';

/** The post-race screens' A press (the N64 pad word's A). */
const PAD_A = packInput(0x8000, 0, 0);
/** The post-race screens: at most this many ticks (about 2 minutes). */
const POST_RACE_MAX_TICKS = 7200;

/** A board run as the page plays it: RACE GHOST (a run with an entry's ghost) or TIME TRIAL. */
export interface BoardRunRequest {
  kind: 'ghost' | 'trial';
  key: RecordsBoardKey;
  boardId: string;
  /** The ghost's run, or null (a trial without one). */
  runId: string | null;
  /** The ghost's name as the screens listed it. */
  ghostName: string | null;
  car: number;
  paint: number;
}

/** A stored run's result on a board of the screens. */
function resultOn(key: RecordsBoardKey, r: RunResult): number {
  return key.metric === RecordsMetric.Stunt ? r.stuntScore : key.metric === RecordsMetric.Lap ? r.bestLapMs : r.timeMs;
}

export interface BoardRunLog {
  request: BoardRunRequest;
  /** The ghost raced (its name and result on the board), or null. */
  ghost: { name: string; value: number } | null;
  setup: RunSetup | null;
  ticks: number;
  result: RunResult | null;
  submit: SubmitResult | { error: string; status: number } | null;
  postRaceTicks: number;
  postRaceModes: number[];
  /** Live: the post-race screen's mode now (results_screen_mode; 0 before the post-race screens). */
  resultsMode: number;
  ghostModelsDrawn: number;
  /** The cars in the run's race at its tick CARS_PROBE_TICK (web_car_body_state): every car in the game and the drones among them. */
  carsInRace: { cars: number; drones: number } | null;
  error: string | null;
}

/** The tick the cars in a run's race are counted at (BoardRunLog.carsInRace): past the start, every car on the grid. */
const CARS_PROBE_TICK = 120;
/** The game's car slots (RACE_SEATS) and web_car_body_state's record: 16 i32, [0] Car.in_game (-1: no such car), [12] the slot's kind
 * (0 a drone, 6 a human). */
const CAR_SLOTS = 16;
const CAR_BODY_WORDS = 16;

/** Count the cars in the race of a run's instance (BoardRunLog.carsInRace). */
function carsInRace(m: SoloModule): { cars: number; drones: number } | null {
  const probe = (m as unknown as { _web_car_body_state?(car: number, out: number): void })._web_car_body_state;
  if (!probe) return null;
  const buf = m._malloc(CAR_BODY_WORDS * 4);
  let cars = 0;
  let drones = 0;
  for (let car = 0; car < CAR_SLOTS; car++) {
    probe.call(m, car, buf);
    const o = new Int32Array(m.memory.buffer, buf, CAR_BODY_WORDS);
    if (o[0] <= 0) continue;
    cars++;
    if (o[12] === 0) drones++;
  }
  return { cars, drones };
}

export interface BoardRunsOptions {
  app: SoloApp;
  client: LeaderboardClient;
  host: () => RecordsHost;
  buildId: string | null;
  /** The player's pad for a tick of the run (keyboard or gamepad; the drone pilot in tests). */
  pad(m: SoloModule): number;
  /** Tests: the post-race screens are walked with A presses once the posting is answered (else the player's pad). */
  autopilot: boolean;
  fastTicks: number;
  /** The run takes the screen from the screens' instance (it stops being stepped), and gives it back. */
  takeScreen(): void;
  giveScreenBack(): void;
  /** Every display frame of the run (captures). */
  onFrame?(m: SoloModule): void;
  log(line: string): void;
}

export class BoardRuns {
  readonly runs: BoardRunLog[] = [];
  /** A run is on: the screens' instance is not stepped. */
  active = false;

  constructor(private readonly opts: BoardRunsOptions) {}

  /** RECORDS_ACT_RACE_GHOST from the screens (RecordsHost.raceGhost). */
  raceGhost(r: RaceGhostRequest): void {
    this.start({ kind: 'ghost', key: r.key, boardId: r.boardId, runId: r.runId, ghostName: null, car: r.car, paint: -1 });
  }

  /** RECORDS_ACT_TRIAL from the screens (RecordsHost.trial): TIME TRIAL. */
  trial(r: TrialRequest): void {
    this.start({ kind: 'trial', key: r.key, boardId: r.boardId, runId: r.runId, ghostName: r.ghost?.name ?? null, car: r.car, paint: r.paint });
  }

  private start(request: BoardRunRequest): void {
    if (this.active) return;
    this.active = true;
    this.opts.takeScreen();
    void this.play(request).finally(() => {
      this.active = false;
      this.opts.giveScreenBack();
    });
  }

  private async play(request: BoardRunRequest): Promise<void> {
    const { client } = this.opts;
    const host = this.opts.host();
    const log: BoardRunLog = {
      request,
      ghost: null,
      setup: null,
      ticks: 0,
      result: null,
      submit: null,
      postRaceTicks: 0,
      postRaceModes: [],
      resultsMode: 0,
      ghostModelsDrawn: 0,
      carsInRace: null,
      error: null,
    };
    this.runs.push(log);
    let matchPort: WasmRecordsPort | null = null;
    let posting: Promise<void> | null = null;
    let answeredAt = -1;
    let tableAt = -1;
    try {
      // the ghost's run (RACE GHOST: always; TIME TRIAL: when one was picked; a trial whose ghost cannot be had runs without one)
      let stored: StoredRun | null = null;
      if (request.runId) {
        try {
          stored = (await client.run(request.runId)).run;
        } catch (e) {
          if (request.kind === 'ghost') throw e;
          this.opts.log(`[records] TIME TRIAL: the ghost's run ${request.runId} cannot be had (${String(e)}): no ghost`);
        }
      }
      const board = boardKeyOf(request.key);
      const setup: RunSetup = {
        mode: stored && request.kind === 'ghost' ? stored.setup.mode : board.metric === 'stunt' ? 'stunt' : 'race',
        track: stored && request.kind === 'ghost' ? stored.setup.track : board.track,
        direction: stored && request.kind === 'ghost' ? stored.setup.direction : (board.direction ?? 'forward'),
        car: request.car,
        paint: request.paint,
        seed: crypto.getRandomValues(new Uint32Array(1))[0],
        // TIME TRIAL on a race track: the player's car alone (no drones); RACE GHOST: the entry's own setup
        ...(request.kind === 'trial'
          ? board.metric === 'stunt'
            ? {}
            : { drones: false }
          : stored?.setup.drones === false
            ? { drones: false }
            : {}),
      };
      log.setup = setup;
      const ghost = stored ? { setup: stored.setup, pads: await decodeInputLog(stored.log) } : null;
      log.ghost = stored ? { name: screenText(request.ghostName ?? stored.name), value: resultOn(request.key, stored.result) } : null;
      this.opts.log(
        `[records] ${request.kind === 'trial' ? 'TIME TRIAL' : 'RACE GHOST'} on ${request.boardId}, car ${setup.car}` +
          (stored ? `, ${stored.name}'s run ${stored.runId} as the ghost` : ', no ghost'),
      );
      host.setPost({
        state: RecordsPostState.None,
        key: request.key,
        has_ghost: log.ghost ? 1 : 0,
        ghost_name: log.ghost?.name ?? '',
        ghost_value: log.ghost?.value ?? -1,
      });
      const session = await runSoloSession(this.opts.app, {
        setup,
        ghost,
        fastTicks: this.opts.fastTicks,
        keepLastFrame: false,
        quit: () => false,
        pad: (m) => this.opts.pad(m),
        onInstance: (m) => {
          matchPort = new WasmRecordsPort(m as unknown as RecordsModuleExports);
          host.addPort(matchPort);
          host.setBoardRun(request.key);
        },
        onFrame: (m) => this.opts.onFrame?.(m),
        onTick: (t, m) => {
          log.ticks = t + 1;
          if (t === CARS_PROBE_TICK) log.carsInRace = carsInRace(m);
        },
        postRace: {
          maxTicks: POST_RACE_MAX_TICKS,
          onRunOver: (result, pads) => {
            log.result = result;
            log.ticks = pads.length;
            posting = this.post(setup, request, result, pads, log).finally(() => (answeredAt = performance.now()));
          },
          pad: (m, phase) => {
            log.resultsMode = phase.resultsMode;
            if (!this.opts.autopilot) return this.opts.pad(m);
            // tests: through the result and the name entry with A; the top-5 table stays until the posting is answered and both
            // have been on screen 3 s
            const now = performance.now();
            if (phase.resultsMode === 5) {
              if (tableAt < 0) tableAt = now;
              if (answeredAt < 0 || now - Math.max(answeredAt, tableAt) < 3000) return 0;
            }
            return Math.floor(now / 16.7) % 45 < 2 ? PAD_A : 0;
          },
        },
      });
      log.postRaceTicks = session.postRaceTicks;
      log.postRaceModes = session.postRaceModes;
      log.ghostModelsDrawn = session.ghostModelsDrawn;
      if (log.result === null) {
        log.result = session.result;
        host.setPost({ state: RecordsPostState.NotRanked, key: request.key });
      }
      if (posting) await posting;
    } catch (e) {
      log.error = e instanceof Error ? `${e.message}\n${e.stack ?? ''}` : String(e);
      this.opts.log(`[records] the run failed: ${log.error}`);
      host.setPost({ state: RecordsPostState.Failed, key: request.key, message: 'THE RUN COULD NOT START' });
    } finally {
      if (matchPort) host.removePort(matchPort);
      host.setBoardRun(null);
      await host.showBoard(request.key);
    }
  }

  /** Post a finished run (the lobby replays it); the screens see POSTING, then the answer. */
  private async post(setup: RunSetup, request: BoardRunRequest, result: RunResult, pads: number[], log: BoardRunLog): Promise<void> {
    const host = this.opts.host();
    const value = setup.mode === 'stunt' ? result.stuntScore : result.timeMs;
    if (result.overTick === null || boardsOfRun(setup, result).length === 0) {
      host.setPost({ state: RecordsPostState.NotRanked, key: request.key });
      return;
    }
    host.setPost({ state: RecordsPostState.Posting, key: request.key, value });
    try {
      const r = await this.opts.client.submit({
        buildId: this.opts.buildId ?? '',
        setup,
        ticks: pads.length,
        log: await encodeInputLog(pads),
        claim: { timeMs: result.timeMs, bestLapMs: result.bestLapMs, stuntScore: result.stuntScore },
      });
      log.submit = r;
      host.setPost(RecordsHost.postOf(request.key, request.boardId, r.boards));
      this.opts.log(`[records] posted: ${JSON.stringify(r.boards)}`);
      void host.showBoard(request.key); // the board with the new entry, in the post-race table too
    } catch (e) {
      const le = e instanceof LeaderboardError ? e : null;
      log.submit = { error: le?.code ?? String(e), status: le?.status ?? 0 };
      host.setPost({ state: RecordsPostState.Failed, key: request.key, value, message: le ? le.code.replace(/_/g, ' ') : 'THE LOBBY CANNOT BE REACHED' });
      this.opts.log(`[records] not posted: ${String(e)}`);
    }
  }
}
