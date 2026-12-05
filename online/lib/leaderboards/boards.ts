/**
 * The leaderboards' boards and runs, shared by the lobby (lib/server/leaderboards.ts) and the web page
 * (web/online/src/leaderboard-page.ts). No DOM and no Node API.
 *
 * A run is played solo in the browser from the game's direct start (web/src/web_match.c "leaderboard runs"):
 *   race      single race, 6 cars (the player and 5 drones), the game's default laps; on track 1-6, forward, mirrored or
 *             backward. It posts to two boards of its track and direction: the race time and the best lap. A TIME TRIAL run
 *             (setup.drones false) is the same race with the player's car alone: no drones (its ghost is drawn, not raced).
 *   stunt     the player's car alone in stunt arena 1-4 until the game's time limit. It posts its score.
 *   practice  the game's PRACTICE (one car, no drones). The game keeps no lap or race time in practice (game/race/race.c:
 *             game mode 1 counts no laps), so a practice run posts nothing; it is there to race a ghost alone.
 * Boards rank lower stored scores first: a time in ms as it is, a stunt score negated.
 */

export type RunMode = 'race' | 'practice' | 'stunt';
export type Direction = 'forward' | 'mirror' | 'backward';
export type BoardMetric = 'time' | 'lap' | 'stunt';

export const RACE_TRACKS = 6;
export const STUNT_ARENAS = 4;
export const DIRECTIONS: readonly Direction[] = ['forward', 'mirror', 'backward'];
/** The game's car list (0-12) and the three paints of a car (-1: the car's own). */
export const CAR_COUNT = 13;

export interface BoardKey {
  metric: BoardMetric;
  /** Track 0-5 (race), arena 0-3 (stunt). */
  track: number;
  /** Race boards only. */
  direction?: Direction;
}

export interface BoardInfo extends BoardKey {
  id: string;
  title: string;
  /** Whether a higher game value is better (stunt score); the stored score is then negated. */
  higherIsBetter: boolean;
}

/** `race-time.t1.forward`, `race-lap.t3.mirror`, `stunt.a2` (tracks and arenas numbered from 1, as the game shows them). */
export function boardId(k: BoardKey): string {
  if (k.metric === 'stunt') return `stunt.a${k.track + 1}`;
  return `race-${k.metric}.t${k.track + 1}.${k.direction ?? 'forward'}`;
}

const BOARD_ID_RE = /^(?:race-(time|lap)\.t([1-6])\.(forward|mirror|backward)|stunt\.a([1-4]))$/;

export function parseBoardId(id: string): BoardInfo | null {
  const m = BOARD_ID_RE.exec(id);
  if (!m) return null;
  if (m[4]) return boardInfo({ metric: 'stunt', track: Number(m[4]) - 1 });
  return boardInfo({ metric: m[1] as 'time' | 'lap', track: Number(m[2]) - 1, direction: m[3] as Direction });
}

export function boardInfo(k: BoardKey): BoardInfo {
  const id = boardId(k);
  if (k.metric === 'stunt') return { ...k, id, title: `STUNT ${k.track + 1}`, higherIsBetter: true };
  const dir = k.direction ?? 'forward';
  const what = k.metric === 'time' ? 'RACE TIME' : 'BEST LAP';
  return {
    ...k,
    direction: dir,
    id,
    title: `TRACK ${k.track + 1} ${dir.toUpperCase()} ${what}`,
    higherIsBetter: false,
  };
}

export function allBoards(): BoardInfo[] {
  const out: BoardInfo[] = [];
  for (let t = 0; t < RACE_TRACKS; t++)
    for (const direction of DIRECTIONS)
      for (const metric of ['time', 'lap'] as const) out.push(boardInfo({ metric, track: t, direction }));
  for (let a = 0; a < STUNT_ARENAS; a++) out.push(boardInfo({ metric: 'stunt', track: a }));
  return out;
}

/** The run that posts to a board, as the browser starts it. */
export interface RunSetup {
  mode: RunMode;
  track: number;
  direction: Direction;
  car: number;
  /** -1: the car's own paint; 0-2 one of the car's three paints. */
  paint: number;
  /** The game's generator at the race load (MatchRequest.seed's role). */
  seed: number;
  /**
   * race only: false runs the player's car alone, without the 5 drones (TIME TRIAL on a race track: the player and the ghost). Absent
   * (every run before it, RACE GHOST, the leaderboard page): the drones race.
   */
  drones?: boolean;
}

/** What the game reports at a run's end (web_solo_result), the values the boards rank. */
export interface RunResult {
  /** The first tick after which the run was over (gcb_match_over), or null. */
  overTick: number | null;
  /** Race time in ms (-1: the car did not finish). */
  timeMs: number;
  /** Best lap in ms (-1: no lap done). */
  bestLapMs: number;
  laps: number;
  stuntScore: number;
}

/** The boards a run posts to and the game value it posts to each. */
export function boardsOfRun(setup: RunSetup, result: RunResult): { board: BoardInfo; value: number }[] {
  if (setup.mode === 'race') {
    const out: { board: BoardInfo; value: number }[] = [];
    if (result.timeMs >= 0)
      out.push({
        board: boardInfo({ metric: 'time', track: setup.track, direction: setup.direction }),
        value: result.timeMs,
      });
    if (result.bestLapMs >= 0)
      out.push({
        board: boardInfo({ metric: 'lap', track: setup.track, direction: setup.direction }),
        value: result.bestLapMs,
      });
    return out;
  }
  if (setup.mode === 'stunt')
    return [{ board: boardInfo({ metric: 'stunt', track: setup.track }), value: result.stuntScore }];
  return [];
}

/** The mode number of web_match_begin_solo (SOLO_RACE, SOLO_PRACTICE, SOLO_STUNT) and its direction number. */
export const SOLO_MODE: Record<RunMode, number> = { race: 0, practice: 1, stunt: 2 };
/** web_match_begin_solo's SOLO_RACE_ALONE: a race of the player's car alone (RunSetup.drones false). */
export const SOLO_RACE_ALONE = 3;

/** The mode number web_match_begin_solo starts a run's setup with. */
export function soloModeOf(setup: RunSetup): number {
  return setup.mode === 'race' && setup.drones === false ? SOLO_RACE_ALONE : SOLO_MODE[setup.mode];
}
export const SOLO_DIRECTION: Record<Direction, number> = { forward: 0, mirror: 1, backward: 2 };

/** The longest run the lobby verifies: 15 minutes of fields (a race left running; a stunt ends at its 5-minute limit). */
export const MAX_RUN_TICKS = 15 * 60 * 60;

/** A board's stored score for a game value (lower ranks first) and back. */
export function storedScore(board: BoardInfo, value: number): number {
  return board.higherIsBetter ? -value : value;
}
export function gameValue(board: BoardInfo, stored: number): number {
  return board.higherIsBetter ? -stored : stored;
}

/** "1:23.456" for a time in ms; the score as it is for a stunt board. */
export function formatValue(board: BoardInfo, value: number): string {
  if (board.metric === 'stunt') return String(value);
  const m = Math.floor(value / 60000);
  const s = Math.floor((value % 60000) / 1000);
  const ms = value % 1000;
  return `${m}:${String(s).padStart(2, '0')}.${String(ms).padStart(3, '0')}`;
}
