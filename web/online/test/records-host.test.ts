/**
 * RecordsHost (src/records-host.ts): the host of the game's records screens, with a stand-in port (what the screens see) and a
 * stand-in lobby client.
 */
import { describe, expect, it } from 'vitest';
import { LeaderboardError, type BoardView } from '../src/leaderboard-client.js';
import { RecordsHost, boardKeyOf, recordsKeyOf, screenText, type BoardsClient, type RecordsPort } from '../src/records-host.js';
import {
  RecordsActionKind,
  RecordsBoardStatus,
  RecordsMetric,
  RecordsPostState,
  type RecordsAction,
  type RecordsState,
} from '../src/records-layout.js';

class Screens implements RecordsPort {
  published: RecordsState[] = [];
  queue: RecordsAction[] = [];
  publish(s: RecordsState) {
    this.published.push(structuredClone(s));
  }
  takeActions() {
    return this.queue.splice(0);
  }
  get last() {
    return this.published[this.published.length - 1];
  }
}

const row = (rank: number, name: string, buildId: string, validBuilds?: string[]) => ({
  rank,
  playerId: `lp${String(rank).padStart(20, '0')}`,
  name,
  value: 180000 + rank,
  runId: `run${String(rank).padStart(16, '0')}`,
  car: rank % 13,
  paint: -1,
  buildId,
  validBuilds,
  at: 0,
});

class Lobby implements BoardsClient {
  playerId: string | null = null;
  asked: string[] = [];
  pending = new Map<string, (v: BoardView) => void>();
  names: string[] = [];
  async board(id: string): Promise<BoardView> {
    this.asked.push(id);
    if (id === 'race-time.t6.backward') throw new LeaderboardError(404, 'no_board', 'no', {});
    return new Promise((resolve) => this.pending.set(id, resolve));
  }
  answer(id: string, entries = [row(1, 'ace', 'B1'), row(2, 'Blur', 'B0', ['B0', 'B1']), row(3, 'old', 'B0')]) {
    this.pending.get(id)!({
      board: { id, metric: 'time', track: 0, title: '', higherIsBetter: false },
      total: 17,
      entries,
      you: { ...row(9, 'me', 'B1') },
      buildId: 'B1',
    });
  }
  async setName(name: string) {
    if (name === 'TAKEN') throw new LeaderboardError(409, 'name_taken', 'taken', {});
    this.names.push(name);
    return { playerId: 'lp1', name };
  }
}

const tick = () => new Promise((r) => setTimeout(r, 0));

describe('RecordsHost', () => {
  it('maps the screens keys to the lobby boards and back', () => {
    expect(boardKeyOf({ metric: RecordsMetric.Lap, track: 2, direction: 1 })).toEqual({ metric: 'lap', track: 2, direction: 'mirror' });
    expect(boardKeyOf({ metric: RecordsMetric.Stunt, track: 3, direction: 0 })).toEqual({ metric: 'stunt', track: 3 });
    expect(recordsKeyOf('race-time.t6.backward')).toEqual({ metric: 0, track: 5, direction: 2 });
    expect(recordsKeyOf('stunt.a1')).toEqual({ metric: 2, track: 0, direction: 0 });
    expect(recordsKeyOf('nope')).toBeNull();
    expect(screenText('Tina_2049é')).toBe('TINA 2049 ');
  });

  it('answers SHOW_BOARD with LOADING, then the board; ghosts only for entries valid on this build', async () => {
    const screens = new Screens();
    const lobby = new Lobby();
    const host = new RecordsHost([screens], lobby, { buildId: 'B1', playerName: 'tina', raceGhost: () => {} });
    host.publish();
    expect(screens.last.connection).toBe(1);
    expect(screens.last.player_name).toBe('TINA');
    screens.queue.push({ kind: RecordsActionKind.ShowBoard, key: { metric: 0, track: 0, direction: 0 }, value: 0, run_id: '', paint: -1 });
    host.pump();
    expect(screens.last.status).toBe(RecordsBoardStatus.Loading);
    expect(lobby.asked).toEqual(['race-time.t1.forward']);
    lobby.answer('race-time.t1.forward');
    await tick();
    const s = screens.last;
    expect(s.status).toBe(RecordsBoardStatus.Ready);
    expect(s.entries.map((e) => [e.rank, e.name, e.ghost])).toEqual([
      [1, 'ACE', 1],
      [2, 'BLUR', 1],
      [3, 'OLD', 0],
    ]);
    expect(s).toMatchObject({ total: 17, has_you: 1, you: { rank: 9, name: 'ME' } });
  });

  it('drops a board answered after a newer request, and shows a board the lobby cannot give as an error', async () => {
    const screens = new Screens();
    const lobby = new Lobby();
    const host = new RecordsHost([screens], lobby, { buildId: 'B1', playerName: 'x', raceGhost: () => {} });
    void host.showBoard({ metric: 0, track: 0, direction: 0 });
    void host.showBoard({ metric: 1, track: 0, direction: 0 });
    lobby.answer('race-lap.t1.forward', [row(1, 'lap', 'B1')]);
    await tick();
    lobby.answer('race-time.t1.forward');
    await tick();
    expect(screens.last.key.metric).toBe(1);
    expect(screens.last.entries.map((e) => e.name)).toEqual(['LAP']);
    await host.showBoard({ metric: 0, track: 5, direction: 2 });
    expect(screens.last).toMatchObject({ status: RecordsBoardStatus.Error, message: 'BOARD NOT AVAILABLE: NO BOARD' });
  });

  it('hands RACE_GHOST of a valid entry to the page; refuses one whose ghost does not replay here', async () => {
    const screens = new Screens();
    const lobby = new Lobby();
    const asked: unknown[] = [];
    const host = new RecordsHost([screens], lobby, { buildId: 'B1', playerName: 'x', raceGhost: (r) => asked.push(r) });
    void host.showBoard({ metric: 0, track: 0, direction: 0 });
    lobby.answer('race-time.t1.forward');
    await tick();
    const key = { metric: 0, track: 0, direction: 0 };
    screens.queue.push({ kind: RecordsActionKind.RaceGhost, key, value: 2, run_id: 'run0000000000000002', paint: -1 });
    screens.queue.push({ kind: RecordsActionKind.RaceGhost, key, value: 3, run_id: 'run0000000000000003', paint: -1 });
    screens.queue.push({ kind: RecordsActionKind.RaceGhost, key, value: 3, run_id: 'not-a-run', paint: -1 });
    host.pump();
    expect(asked).toEqual([{ key, boardId: 'race-time.t1.forward', runId: 'run0000000000000002', car: 2 }]);
  });

  it('TIME TRIAL: offered only with a trial handler; hands the board, car, paint and ghost (or none) to the page', async () => {
    const off = new Screens();
    new RecordsHost([off], new Lobby(), { buildId: 'B1', playerName: 'x', raceGhost: () => {} }).publish();
    expect(off.last.trials).toBe(0);
    const screens = new Screens();
    const lobby = new Lobby();
    const trials: unknown[] = [];
    const host = new RecordsHost([screens], lobby, { buildId: 'B1', playerName: 'x', raceGhost: () => {}, trial: (r) => trials.push(r) });
    host.publish();
    expect(screens.last.trials).toBe(1);
    const key = { metric: RecordsMetric.Time, track: 0, direction: 0 };
    void host.showBoard(key);
    lobby.answer('race-time.t1.forward');
    await tick();
    screens.queue.push({ kind: RecordsActionKind.Trial, key, value: 5, run_id: 'run0000000000000001', paint: 1 }); // #1
    screens.queue.push({ kind: RecordsActionKind.Trial, key, value: 5, run_id: 'run0000000000000009', paint: 9 }); // your best
    screens.queue.push({ kind: RecordsActionKind.Trial, key: { metric: RecordsMetric.Stunt, track: 2, direction: 0 }, value: 40, run_id: '', paint: -1 });
    screens.queue.push({ kind: RecordsActionKind.Trial, key, value: 5, run_id: 'run0000000000000003', paint: -1 }); // not valid on B1
    screens.queue.push({ kind: RecordsActionKind.Trial, key: { metric: RecordsMetric.Lap, track: 0, direction: 0 }, value: 5, run_id: '', paint: -1 });
    host.pump();
    expect(trials).toEqual([
      { key, boardId: 'race-time.t1.forward', runId: 'run0000000000000001', ghost: { name: 'ACE', value: 180001 }, car: 5, paint: 1 },
      { key, boardId: 'race-time.t1.forward', runId: 'run0000000000000009', ghost: { name: 'ME', value: 180009 }, car: 5, paint: -1 },
      { key: { metric: 2, track: 2, direction: 0 }, boardId: 'stunt.a3', runId: null, ghost: null, car: 2, paint: -1 },
    ]);
  });

  it('a board run: board_run on, the posting shown, the rank counted from 1', () => {
    const screens = new Screens();
    const host = new RecordsHost([screens], new Lobby(), { buildId: 'B1', playerName: 'x', raceGhost: () => {} });
    const key = { metric: RecordsMetric.Time, track: 1, direction: 0 };
    host.setBoardRun(key);
    expect(screens.last.board_run).toBe(1);
    host.setPost({ state: RecordsPostState.Posting, key, value: 181000 });
    expect(screens.last.post).toMatchObject({ state: 1, value: 181000 });
    const post = RecordsHost.postOf(key, 'race-time.t2.forward', [
      { board: 'race-time.t2.forward', value: 181000, rank: 2, improved: true, best: 181000 },
      { board: 'race-lap.t2.forward', value: 60000, rank: 0, improved: true, best: 60000 },
    ]);
    host.setPost(post);
    expect(screens.last.post).toMatchObject({ state: RecordsPostState.Posted, rank: 3, improved: 1, key: { metric: 0, track: 1 } });
    host.setPost({ state: RecordsPostState.Failed, message: 'result_mismatch' });
    expect(screens.last.post.message).toBe('RESULT MISMATCH');
    host.setBoardRun(null);
    expect(screens.last.board_run).toBe(0);
  });

  it('renames the player on the boards; a name another player holds is reported', async () => {
    const screens = new Screens();
    const lobby = new Lobby();
    const host = new RecordsHost([screens], lobby, { buildId: 'B1', playerName: 'x', raceGhost: () => {} });
    expect(await host.setPlayerName('ZOOM')).toBe(true);
    expect(screens.last.player_name).toBe('ZOOM');
    expect(await host.setPlayerName('TAKEN')).toBe(false);
    expect(screens.last.message).toBe('THE NAME TAKEN IS TAKEN ON THE BOARDS');
  });
});
