import { describe, expect, it } from 'vitest';
import { FakeGame, fakePad, replay } from '../../../online/test/sim/fake-game.js';
import type { TickInputs } from '../../../online/lib/protocol/timeline.js';
import { NetMatch, type GameTimeline } from '../src/net-match.js';

/** The protocol tests' fake game behind the GameTimeline boundary; its pad follows the fake clock's tick. */
class TimelineGame implements GameTimeline {
  readonly game = new FakeGame();
  padTick = 0;
  constructor(readonly seat: number) {}
  readLocalPad(): number {
    return fakePad(this.seat, this.padTick);
  }
  get simulatedTick(): number {
    return this.game.tick;
  }
  advance(inputs: TickInputs): void {
    this.game.step(inputs);
  }
  rollbackTo(tick: number): void {
    this.game.restore(tick);
  }
  hasStateHash(tick: number): boolean {
    return this.game.tick >= tick;
  }
  stateHash(tick: number): bigint {
    return this.game.hashAfter(tick);
  }
  resetToStart(): void {
    this.game.reset();
  }
}

/** A game that keeps only every 4th tick's state: a rollback goes back to the newest kept tick before it (LinearMemorySnapshots). */
class SparseTimelineGame extends TimelineGame {
  override rollbackTo(tick: number): void {
    const kept = tick <= 0 ? -1 : Math.floor((tick - 1) / 4) * 4;
    this.game.restore(kept + 1);
  }
}

/** A game that keeps the state of the newest hash tick every peer agreed on, and goes back there on a desync (the browser's agreed image). */
class RewindTimelineGame extends TimelineGame {
  agreed: number | null = null;
  rewinds = 0;
  hashAgreed(tick: number): void {
    if (this.agreed === null || tick > this.agreed) this.agreed = tick;
  }
  rewindToAgreed(): number | null {
    if (this.agreed === null) return null;
    this.rewinds++;
    this.game.restore(this.agreed + 1);
    return this.agreed;
  }
  describeDesync(): string[] {
    return ['the fake state word'];
  }
}

function runPeers(opts: {
  game: (seat: number) => TimelineGame;
  allowDesync?: boolean;
  maxTicksPerStep?: number;
  frameMs?: number;
  frames?: number;
  delayMs?: number;
  /** Seat 0's tab is hidden for these frames: no display frame steps it, only the page's heartbeat pumps it (every 3rd frame, 50 ms). */
  hostHidden?: { from: number; to: number };
}) {
  const seats = [0, 1, 2];
  const request = {
    matchId: 'm-test',
    seatCount: 4,
    seats: [
      { seat: 0, kind: 'human' as const },
      { seat: 1, kind: 'human' as const },
      { seat: 2, kind: 'human' as const },
      { seat: 3, kind: 'ai' as const },
    ],
    hostSeat: 0,
    migrationOrder: [0, 1, 2],
    aiTakeover: true,
    startAt: 500,
    startTick: 0,
    inputDelay: 2,
  };
  let now = 0;
  const wire: { at: number; from: number; to: number; bytes: Uint8Array }[] = [];
  const games = seats.map((s) => opts.game(s));
  const matches = seats.map(
    (s) =>
      new NetMatch({
        request,
        seat: s,
        game: games[s],
        now,
        maxTicksPerStep: opts.maxTicksPerStep,
        transport: {
          send: (to, bytes) => void wire.push({ at: now + (opts.delayMs ?? 40), from: s, to, bytes }),
        },
      }),
  );
  let rollbacks = 0;
  let maxSimulated = 0;
  for (let frame = 0; frame < (opts.frames ?? 900); frame++) {
    now += opts.frameMs ?? 1000 / 60;
    for (let i = 0; i < wire.length;) {
      const p = wire[i];
      if (p.at <= now) {
        wire.splice(i, 1);
        matches[p.to].receive(p.from, p.bytes, now);
      } else i++;
    }
    for (const s of seats) {
      if (s === 0 && opts.hostHidden && frame >= opts.hostHidden.from && frame < opts.hostHidden.to) {
        if (frame % 3 === 0) matches[0].pump(now);
        continue;
      }
      games[s].padTick = Math.max(0, matches[s].session.currentTick(now));
      const r = matches[s].step(now);
      if (r.rollback !== null) rollbacks++;
      maxSimulated = Math.max(maxSimulated, r.simulated);
      if (!opts.allowDesync) expect(r.notices.filter((n) => n.type === 'desync')).toEqual([]);
    }
  }
  return { matches, games, rollbacks, maxSimulated };
}

describe('NetMatch', () => {
  it('three peers over a 40 ms link agree on every canonical tick', () => {
    const { matches, games, rollbacks } = runPeers({ game: (s) => new TimelineGame(s) });
    const last = Math.min(...matches.map((m) => m.session.log.last));
    expect(last).toBeGreaterThan(700);
    const hostLog = matches[0].session.log;
    for (const m of matches.slice(1))
      for (let t = 0; t <= last; t++) expect(m.session.log.get(t)!.inputs).toEqual(hostLog.get(t)!.inputs);
    const truth = replay(hostLog, last);
    for (const g of games) {
      expect(g.simulatedTick).toBeGreaterThanOrEqual(last);
      expect(g.stateHash(last)).toBe(truth);
    }
    // the peers' own pads reached the timeline (not just neutral input)
    expect(
      hostLog
        .get(last)!
        .inputs.slice(0, 3)
        .every((p) => p !== 0),
    ).toBe(true);
    expect(rollbacks).toBeGreaterThan(0); // predicted remote pads changed every 20 ticks
  });

  it('spreads a rollback deeper than maxTicksPerStep over several frames, from states kept every 4th tick, and still agrees', () => {
    const { matches, games, rollbacks, maxSimulated } = runPeers({
      game: (s) => new SparseTimelineGame(s),
      maxTicksPerStep: 3,
      delayMs: 70,
    });
    expect(rollbacks).toBeGreaterThan(0);
    expect(maxSimulated).toBeLessThanOrEqual(3);
    expect(Math.max(...matches.map((m) => m.session.stats.maxRollbackDepth))).toBeGreaterThan(3);
    const hostLog = matches[0].session.log;
    const last = Math.min(...matches.map((m) => m.session.log.last));
    expect(last).toBeGreaterThan(700);
    const truth = replay(hostLog, last);
    for (const g of games) if (g.simulatedTick >= last) expect(g.stateHash(last)).toBe(truth);
    for (const m of matches) expect(m.session.stats.desyncsSelf).toBe(0);
  });

  it('a peer whose state goes wrong goes back to the newest tick every peer agreed on, not to the start, and agrees again', () => {
    const { matches, games } = runPeers({
      game: (s) => {
        const g = new RewindTimelineGame(s);
        if (s === 2) g.game.corruptAt = 400;
        return g;
      },
      allowDesync: true,
      frames: 1200,
    });
    const g = games[2] as RewindTimelineGame;
    expect(g.game.corrupted).toBe(true);
    expect(g.game.resyncs).toBe(0); // never back to the start
    expect(g.rewinds).toBe(1);
    const d = matches[2].desyncs;
    expect(d).toHaveLength(1);
    expect(d[0].how).toBe('agreed');
    expect(d[0].tick).toBe(420); // the first hash tick after the flip
    expect(d[0].from).toBeLessThan(420);
    expect(d[0].from).toBeGreaterThanOrEqual(360);
    expect(d[0].recovered).toBe(true);
    expect(d[0].resimulatedHash).toBe(d[0].majorityHash);
    expect(d[0].ownHash).not.toBe(d[0].majorityHash);
    expect(d[0].recoveryMs).not.toBeNull();
    expect(d[0].differences).toEqual(['the fake state word']);
    for (const m of matches.slice(0, 2)) expect(m.desyncs).toEqual([]);
    const last = Math.min(...matches.map((m) => m.session.log.last));
    const truth = replay(matches[0].session.log, last);
    for (const x of games) expect(x.stateHash(last)).toBe(truth);
  });

  it('with no agreed tick yet, a desync goes back to the start', () => {
    const { matches, games } = runPeers({
      game: (s) => {
        const g = new TimelineGame(s);
        if (s === 1) g.game.corruptAt = 100;
        return g;
      },
      allowDesync: true,
    });
    expect(games[1].game.resyncs).toBe(1);
    expect(matches[1].desyncs.map((d) => d.how)).toEqual(['start']);
    expect(matches[1].desyncs[0].recovered).toBe(true);
  });

  it('a re-sync from the start that leaves the peer outside the majority is not run again at every hash tick', () => {
    // a state that goes wrong again every time the start is run from (the late start's rollback did that to the browser's game)
    class AlwaysWrong extends TimelineGame {
      override resetToStart(): void {
        super.resetToStart();
        this.game.corrupted = false;
      }
    }
    const { matches, games } = runPeers({
      game: (s) => {
        const g = s === 1 ? new AlwaysWrong(s) : new TimelineGame(s);
        if (s === 1) g.game.corruptAt = 100;
        return g;
      },
      allowDesync: true,
      frames: 1500,   // 25 s
    });
    // the first from the start, then one 15 s later: not one every 30 ticks (about 40 in 25 s)
    expect(games[1].game.resyncs).toBe(2);
    expect(matches[1].desyncs.every((d) => d.how === 'start' && d.recovered === false)).toBe(true);
    expect(matches[1].desyncsDeferred).toBeGreaterThan(10);
  });

  it('at 20 host frames a second the ticks per step grow with the frame interval (up to 3 times), so the game keeps up', () => {
    const { matches, games, maxSimulated } = runPeers({
      game: (s) => new TimelineGame(s),
      maxTicksPerStep: 2,
      frameMs: 50,
      frames: 300,
    });
    expect(maxSimulated).toBeGreaterThan(2);
    expect(maxSimulated).toBeLessThanOrEqual(6);
    for (const [i, g] of games.entries())
      expect(g.simulatedTick).toBeGreaterThan(matches[i].session.currentTick(300 * 50) - 20);
  });

  it('a host whose tab is hidden for 5 s (no display frames, the heartbeat pumps it) keeps the host role and the peers their ticks', () => {
    const hidden = { from: 120, to: 420 };
    const { matches, games } = runPeers({
      game: (s) => new TimelineGame(s),
      hostHidden: hidden,
      frames: 700,
    });
    for (const m of matches) {
      expect(m.session.hostSeat).toBe(0);
      expect(m.session.stats.hostChanges).toBe(0);
      expect(m.session.stats.migrations).toBe(0);
    }
    expect(matches[0].session.role).toBe('host');
    const last = Math.min(...matches.map((m) => m.session.log.last));
    expect(last).toBeGreaterThan(500);
    const truth = replay(matches[0].session.log, last);
    for (const g of games) expect(g.stateHash(last)).toBe(truth);
  });
});

describe('a peer that starts late', () => {
  it('simulates nothing before the host\'s first canonical tick (no prediction of the race\'s first ticks)', () => {
    const request = {
      matchId: 'm-late', seatCount: 2, seats: [{ seat: 0, kind: 'human' as const }, { seat: 1, kind: 'human' as const }],
      hostSeat: 0, migrationOrder: [0, 1], aiTakeover: true, startAt: 0, startTick: 0, inputDelay: 2,
    };
    const game = new TimelineGame(1);
    const sent: Uint8Array[] = [];
    // a second after tick 0, no canonical tick yet
    const peer = new NetMatch({ request, seat: 1, game, now: 1000, transport: { send: (_to, b) => void sent.push(b) } });
    for (let t = 1000; t < 1200; t += 16) expect(peer.step(t).simulated).toBe(0);
    expect(game.simulatedTick).toBe(-1);
    expect(sent.length).toBeGreaterThan(0); // its inputs and pings still go out
  });
});
