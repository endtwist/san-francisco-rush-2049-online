/**
 * The host of the game's records screens (game/frontend/records_link.h, records_online.c): the lobby's leaderboards in RECORDS
 * and in the post-race table of a board run.
 *
 * The screens post SHOW_BOARD (a track, direction and board) and RACE_GHOST (an entry); the host answers with RecordsStates:
 *   - SHOW_BOARD: LOADING at once, then the board's top 10, the player's own row and rank (the lobby's GET /api/leaderboards/<id>);
 *     an entry's ghost is offered when the entry is valid on this page's build (validBuilds, the re-validation);
 *   - TRIAL (TIME TRIAL, the MAIN MENU's row): handed to the page (`trial`) as RACE_GHOST is, with the board, the car and the
 *     ghost the player picked (an entry's run, or none); the screens offer it while `trials` is published (the page runs them);
 *   - RACE_GHOST: handed to the page (`raceGhost`), which plays the run in a fresh match instance with the entry's ghost and
 *     posts its result; the page reports the posting back (setPost), which the screens show under the board and in the
 *     post-race table.
 * The player's name and secret are the page's stored identity (leaderboard-client.ts), shared with the leaderboard page; the
 * ONLINE screens' NAME entry renames the player here too (setPlayerName).
 */
import { boardId, type BoardKey, type Direction } from '../../../online/lib/leaderboards/boards.js';
import { LeaderboardError, ghostReplaysOn, type BoardView } from './leaderboard-client.js';
import {
  RecordsActionKind,
  RecordsBoardStatus,
  RecordsConnection,
  RecordsMetric,
  RecordsPostState,
  RECORDS_ROWS,
  emptyEntry,
  emptyRecordsState,
  type RecordsAction,
  type RecordsBoardKey,
  type RecordsEntry,
  type RecordsPost,
  type RecordsState,
} from './records-layout.js';

/** Where the host publishes and takes actions: the module of an app instance (wasm-records-port.ts), or a test's. */
export interface RecordsPort {
  publish(state: RecordsState): void;
  takeActions(): RecordsAction[];
}

/** The lobby calls the host makes (LeaderboardClient). */
export interface BoardsClient {
  playerId: string | null;
  board(id: string, limit?: number): Promise<BoardView>;
  setName(name: string): Promise<{ playerId: string; name: string }>;
}

export interface RaceGhostRequest {
  key: RecordsBoardKey;
  boardId: string;
  runId: string;
  /** The entry's car: the run is raced with it (the ghost is drawn with the player's car model). */
  car: number;
}

/** TIME TRIAL: a solo run of a board (its race time board, or a stunt board), with a ghost or none. */
export interface TrialRequest {
  key: RecordsBoardKey;
  boardId: string;
  /** The ghost's run (a board entry's, the player's own best), or null: no ghost. */
  runId: string | null;
  /** The ghost's name and result on the board as the screens listed it (the post-race comparison); null without a ghost. */
  ghost: { name: string; value: number } | null;
  car: number;
  /** -1: the car's own paint; 0-2. */
  paint: number;
}

const DIRECTIONS: Direction[] = ['forward', 'mirror', 'backward'];

/** The lobby's board of a screens' key. */
export function boardKeyOf(k: RecordsBoardKey): BoardKey {
  if (k.metric === RecordsMetric.Stunt) return { metric: 'stunt', track: k.track };
  return { metric: k.metric === RecordsMetric.Lap ? 'lap' : 'time', track: k.track, direction: DIRECTIONS[k.direction] };
}

/** The screens' key of a lobby board id (race-time.t1.forward, stunt.a2). */
export function recordsKeyOf(id: string): RecordsBoardKey | null {
  const m = /^(?:race-(time|lap)\.t([1-6])\.(forward|mirror|backward)|stunt\.a([1-4]))$/.exec(id);
  if (!m) return null;
  if (m[4]) return { metric: RecordsMetric.Stunt, track: Number(m[4]) - 1, direction: 0 };
  return {
    metric: m[1] === 'lap' ? RecordsMetric.Lap : RecordsMetric.Time,
    track: Number(m[2]) - 1,
    direction: DIRECTIONS.indexOf(m[3] as Direction),
  };
}

function validKey(k: RecordsBoardKey): boolean {
  if (k.metric === RecordsMetric.Stunt) return k.track >= 0 && k.track < 4 && k.direction === 0;
  return (
    (k.metric === RecordsMetric.Time || k.metric === RecordsMetric.Lap) &&
    k.track >= 0 &&
    k.track < 6 &&
    k.direction >= 0 &&
    k.direction < 3
  );
}

const sameKey = (a: RecordsBoardKey, b: RecordsBoardKey) =>
  a.metric === b.metric && a.track === b.track && a.direction === b.direction;

/** The game's character set: upper case letters, digits, a few marks; anything else becomes a space. */
export function screenText(text: string): string {
  return text.toUpperCase().replace(/[^A-Z0-9 .,:!?'\-/()]/g, ' ');
}

export interface RecordsHostOptions {
  /** The build this page runs (build-id.json): an entry's ghost is offered when it is valid on it. */
  buildId: string | null;
  playerName: string;
  /** RACE GHOST on an entry the ghost of which replays here. */
  raceGhost(request: RaceGhostRequest): void;
  /** TIME TRIAL from the MAIN MENU (absent: the screens do not offer it). */
  trial?(request: TrialRequest): void;
  /** Log lines (tests read them). */
  log?(line: string): void;
}

export class RecordsHost {
  readonly state: RecordsState = emptyRecordsState();
  /** Fetches answered after a newer SHOW_BOARD are dropped. */
  private fetchSerial = 0;
  readonly requests: RaceGhostRequest[] = [];

  constructor(
    private readonly ports: RecordsPort[],
    private readonly client: BoardsClient,
    private readonly opts: RecordsHostOptions,
  ) {
    this.state.connection = RecordsConnection.Connected;
    this.state.player_name = screenText(opts.playerName);
    this.state.trials = opts.trial ? 1 : 0;
  }

  /** Publish to every port (the screens' instance; while a board run is on, its match instance too). */
  publish(): void {
    for (const p of this.ports) p.publish(this.state);
  }

  addPort(port: RecordsPort): void {
    this.ports.push(port);
    port.publish(this.state);
  }

  removePort(port: RecordsPort): void {
    const i = this.ports.indexOf(port);
    if (i >= 0) this.ports.splice(i, 1);
  }

  /** Take the screens' actions (once per frame of the screens' instance). */
  pump(): void {
    for (const port of this.ports)
      for (const a of port.takeActions()) {
        if (a.kind === RecordsActionKind.ShowBoard) void this.showBoard(a.key);
        else if (a.kind === RecordsActionKind.RaceGhost) this.raceGhost(a);
        else if (a.kind === RecordsActionKind.Trial) this.trial(a);
      }
  }

  /** Ask the lobby for a board and publish it (LOADING first). */
  async showBoard(key: RecordsBoardKey): Promise<void> {
    if (!validKey(key)) return;
    const serial = ++this.fetchSerial;
    this.state.key = { ...key };
    this.state.status = RecordsBoardStatus.Loading;
    this.state.message = '';
    this.publish();
    try {
      const view = await this.client.board(boardId(boardKeyOf(key)), RECORDS_ROWS);
      if (serial !== this.fetchSerial) return;
      this.applyBoard(view);
    } catch (e) {
      if (serial !== this.fetchSerial) return;
      this.state.status = RecordsBoardStatus.Error;
      this.state.message = screenText(
        e instanceof LeaderboardError ? `BOARD NOT AVAILABLE: ${e.code}` : 'THE LOBBY CANNOT BE REACHED',
      );
      this.opts.log?.(`[records] board ${boardId(boardKeyOf(key))}: ${String(e)}`);
    }
    this.publish();
  }

  /** The board on screen again (after a post). */
  refresh(): Promise<void> {
    return this.showBoard(this.state.key);
  }

  private entryOf(row: BoardView['entries'][number]): RecordsEntry {
    return {
      rank: row.rank,
      name: screenText(row.name),
      value: row.value,
      car: row.car,
      ghost: ghostReplaysOn(row, this.opts.buildId) ? 1 : 0,
      run_id: row.runId,
    };
  }

  private applyBoard(view: BoardView): void {
    this.state.status = RecordsBoardStatus.Ready;
    this.state.total = view.total;
    this.state.entries = view.entries.slice(0, RECORDS_ROWS).map((r) => this.entryOf(r));
    this.state.count = this.state.entries.length;
    this.state.has_you = view.you ? 1 : 0;
    this.state.you = view.you ? this.entryOf(view.you) : emptyEntry();
  }

  private raceGhost(a: RecordsAction): void {
    if (!validKey(a.key) || !/^run[0-9a-f]{16}$/.test(a.run_id)) return;
    const entry = this.state.entries.find((e) => e.run_id === a.run_id);
    if (entry && !entry.ghost) return; // not valid on this build: the screens offer no RACE GHOST for it
    const request: RaceGhostRequest = {
      key: { ...a.key },
      boardId: boardId(boardKeyOf(a.key)),
      runId: a.run_id,
      car: a.value >= 0 && a.value <= 12 ? a.value : 2,
    };
    this.requests.push(request);
    this.opts.log?.(`[records] RACE GHOST ${request.runId} on ${request.boardId}`);
    this.opts.raceGhost(request);
  }

  private trial(a: RecordsAction): void {
    if (!this.opts.trial || !validKey(a.key) || a.key.metric === RecordsMetric.Lap) return;
    const runId = /^run[0-9a-f]{16}$/.test(a.run_id) ? a.run_id : null;
    // the ghost's name and result as listed: the board on screen, or the player's own row
    const sameBoard = sameKey(this.state.key, a.key);
    const entry = runId && sameBoard ? [...this.state.entries, ...(this.state.has_you ? [this.state.you] : [])].find((e) => e.run_id === runId) : undefined;
    if (entry && !entry.ghost) return;
    const request: TrialRequest = {
      key: { ...a.key },
      boardId: boardId(boardKeyOf(a.key)),
      runId,
      ghost: runId ? { name: entry?.name ?? 'GHOST', value: entry ? entry.value : -1 } : null,
      car: a.value >= 0 && a.value <= 12 ? a.value : 2,
      paint: a.paint >= 0 && a.paint <= 2 ? a.paint : -1,
    };
    this.opts.log?.(`[records] TIME TRIAL on ${request.boardId}, car ${request.car}, ghost ${runId ?? 'none'}`);
    this.opts.trial(request);
  }

  /** A board run's state for the post-race table: on (its key) or off. */
  setBoardRun(key: RecordsBoardKey | null): void {
    this.state.board_run = key ? 1 : 0;
    if (key) {
      this.state.post = { ...this.state.post, state: RecordsPostState.None, key: { ...key }, message: '' };
      this.state.key = { ...key };
    }
    this.publish();
  }

  /** The posting of the last run (POSTING, POSTED with its rank, FAILED with why, NOT RANKED). */
  setPost(post: Partial<RecordsPost> & { state: RecordsPostState }): void {
    this.state.post = {
      ...this.state.post,
      ...post,
      key: post.key ? { ...post.key } : this.state.post.key,
      message: screenText(post.message ?? ''),
    };
    this.publish();
  }

  /** The ONLINE screens' NAME (or the page's) becomes the player's name on the boards too. */
  async setPlayerName(name: string): Promise<boolean> {
    try {
      const r = await this.client.setName(name);
      this.state.player_name = screenText(r.name);
      this.publish();
      return true;
    } catch (e) {
      this.opts.log?.(`[records] name ${name}: ${String(e)}`);
      if (e instanceof LeaderboardError && e.code === 'name_taken') {
        this.state.message = screenText(`THE NAME ${name} IS TAKEN ON THE BOARDS`);
        this.publish();
      }
      return false;
    }
  }

  /** The result of a post as the screens show it. */
  static postOf(key: RecordsBoardKey, boardIdText: string, r: { board: string; value: number; rank: number | null; improved: boolean; best: number }[]): Partial<RecordsPost> & { state: RecordsPostState } {
    const first = r.find((b) => b.board === boardIdText) ?? r[0];
    const k = first ? (recordsKeyOf(first.board) ?? key) : key;
    return {
      state: RecordsPostState.Posted,
      key: k,
      value: first?.value ?? 0,
      rank: first && first.rank !== null ? first.rank + 1 : 0,
      improved: first?.improved ? 1 : 0,
      best: first?.best ?? 0,
    };
  }

  /** Whether the posting shown is for this board. */
  postIsFor(key: RecordsBoardKey): boolean {
    return sameKey(this.state.post.key, key);
  }
}
