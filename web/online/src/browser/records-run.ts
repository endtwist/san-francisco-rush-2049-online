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
 */
import { boardsOfRun, type RunResult, type RunSetup } from '../../../../online/lib/leaderboards/boards.js';
import { decodeInputLog, encodeInputLog } from '../../../../online/lib/leaderboards/input-log.js';
import { packInput } from '../../../../online/lib/protocol/types.js';
import { LeaderboardClient, LeaderboardError, type SubmitResult } from '../leaderboard-client.js';
import { RecordsHost, type RaceGhostRequest } from '../records-host.js';
import { RecordsPostState } from '../records-layout.js';
import { WasmRecordsPort, type RecordsModuleExports } from '../wasm-records-port.js';
import { runSoloSession, type SoloApp, type SoloModule } from './solo-session.js';

/** The post-race screens' A press (the N64 pad word's A). */
const PAD_A = packInput(0x8000, 0, 0);
/** The post-race screens: at most this many ticks (about 2 minutes). */
const POST_RACE_MAX_TICKS = 7200;

export interface BoardRunLog {
  request: RaceGhostRequest;
  setup: RunSetup | null;
  ticks: number;
  result: RunResult | null;
  submit: SubmitResult | { error: string; status: number } | null;
  postRaceTicks: number;
  postRaceModes: number[];
  /** Live: the post-race screen's mode now (results_screen_mode; 0 before the post-race screens). */
  resultsMode: number;
  ghostModelsDrawn: number;
  error: string | null;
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
  raceGhost(request: RaceGhostRequest): void {
    if (this.active) return;
    this.active = true;
    this.opts.takeScreen();
    void this.play(request).finally(() => {
      this.active = false;
      this.opts.giveScreenBack();
    });
  }

  private async play(request: RaceGhostRequest): Promise<void> {
    const { client } = this.opts;
    const host = this.opts.host();
    const log: BoardRunLog = {
      request,
      setup: null,
      ticks: 0,
      result: null,
      submit: null,
      postRaceTicks: 0,
      postRaceModes: [],
      resultsMode: 0,
      ghostModelsDrawn: 0,
      error: null,
    };
    this.runs.push(log);
    let matchPort: WasmRecordsPort | null = null;
    let posting: Promise<void> | null = null;
    let answeredAt = -1;
    let tableAt = -1;
    try {
      const { run: stored } = await client.run(request.runId);
      const setup: RunSetup = {
        mode: stored.setup.mode,
        track: stored.setup.track,
        direction: stored.setup.direction,
        car: request.car,
        paint: -1,
        seed: crypto.getRandomValues(new Uint32Array(1))[0],
      };
      log.setup = setup;
      const ghost = { setup: stored.setup, pads: await decodeInputLog(stored.log) };
      this.opts.log(`[records] RACE GHOST: ${stored.name}'s run ${stored.runId} on ${request.boardId}, car ${setup.car}`);
      host.setPost({ state: RecordsPostState.None, key: request.key });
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
        onTick: (t) => (log.ticks = t + 1),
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
  private async post(setup: RunSetup, request: RaceGhostRequest, result: RunResult, pads: number[], log: BoardRunLog): Promise<void> {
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
      host.setPost({ state: RecordsPostState.Failed, key: request.key, value, message: le ? (le.code === 'invite_required' ? 'YOU NEED AN INVITE LINK' : le.code.replace(/_/g, ' ')) : 'THE LOBBY CANNOT BE REACHED' });
      this.opts.log(`[records] not posted: ${String(e)}`);
    }
  }
}
