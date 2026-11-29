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
  stateHash(tick: number): bigint {
    return this.game.hashAfter(tick);
  }
  resetToStart(): void {
    this.game.reset();
  }
}

describe('NetMatch', () => {
  it('three peers over a 40 ms link agree on every canonical tick', () => {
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
    const games = seats.map((s) => new TimelineGame(s));
    const matches = seats.map(
      (s) =>
        new NetMatch({
          request,
          seat: s,
          game: games[s],
          now,
          transport: { send: (to, bytes) => void wire.push({ at: now + 40, from: s, to, bytes }) },
        }),
    );
    let rollbacks = 0;
    for (let frame = 0; frame < 900; frame++) {
      now += 1000 / 60;
      for (let i = 0; i < wire.length;) {
        const p = wire[i];
        if (p.at <= now) {
          wire.splice(i, 1);
          matches[p.to].receive(p.from, p.bytes, now);
        } else i++;
      }
      for (const s of seats) {
        games[s].padTick = Math.max(0, matches[s].session.currentTick(now));
        const r = matches[s].step(now);
        if (r.rollback !== null) rollbacks++;
        expect(r.notices.filter((n) => n.type === 'desync')).toEqual([]);
      }
    }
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
});
