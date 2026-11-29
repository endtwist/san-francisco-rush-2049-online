import { describe, expect, it } from 'vitest';
import { fakePad } from '../../../online/test/sim/fake-game.js';
import type { TickInputs } from '../../../online/lib/protocol/timeline.js';
import { EV_AI_TAKEOVER, EV_HUMAN_RETURN } from '../../../online/lib/protocol/types.js';
import { NetMatch } from '../src/net-match.js';
import { LinearMemorySnapshots, WasmGameTimeline } from '../src/wasm-game-timeline.js';
import { MockMatchModule, VIEW_COUNTER } from './mock-match-module.js';

function setup(seed = 0x2049) {
  const module = new MockMatchModule();
  const snapshots = new LinearMemorySnapshots(module);
  module.link(snapshots.imports());
  let pad = 0;
  const game = new WasmGameTimeline(module, () => pad);
  game.begin({ venue: 2, car: 3, players: 2, seed });
  return { module, snapshots, game, setPad: (p: number) => (pad = p) };
}

const ticks = (tick: number, extra: Partial<TickInputs> = {}): TickInputs => ({
  tick,
  canonical: true,
  inputs: [fakePad(0, tick), fakePad(1, tick), fakePad(2, tick), 0],
  events: [],
  ...extra,
});

function run(game: WasmGameTimeline, to: number, events: Record<number, TickInputs['events']> = {}) {
  for (let t = game.simulatedTick + 1; t <= to; t++) game.advance(ticks(t, { events: events[t] ?? [] }));
}

describe('WasmGameTimeline over the online match exports', () => {
  it('starts at tick -1 and steps one tick per advance; a wrong tick is refused', () => {
    const { game } = setup();
    expect(game.simulatedTick).toBe(-1);
    run(game, 9);
    expect(game.simulatedTick).toBe(9);
    expect(() => game.advance(ticks(11))).toThrow(/not 10/);
  });

  it('a rollback and the same inputs again give the same hashes; the view side is not rolled back', () => {
    const events = {
      40: [{ type: EV_AI_TAKEOVER, seat: 1 }],
      70: [{ type: EV_HUMAN_RETURN, seat: 1 }],
    } as Record<number, TickInputs['events']>;
    const { module, game } = setup();
    run(game, 95, events);
    const h60 = game.stateHash(60);
    const h90 = game.stateHash(90);
    const drawn = new DataView(module.memory.buffer).getUint32(VIEW_COUNTER, true);
    game.rollbackTo(55);
    expect(game.simulatedTick).toBe(54);
    expect(() => game.stateHash(60)).toThrow(/no hash/);
    run(game, 95, events);
    expect(game.stateHash(60)).toBe(h60);
    expect(game.stateHash(90)).toBe(h90);
    expect(module.resimulated).toBe(41);
    expect(new DataView(module.memory.buffer).getUint32(VIEW_COUNTER, true)).toBe(drawn);
  });

  it('different inputs after the rollback point change the hash', () => {
    const { game } = setup();
    run(game, 60);
    const h60 = game.stateHash(60);
    game.rollbackTo(50);
    for (let t = 50; t <= 60; t++) game.advance(ticks(t, { inputs: [1, 2, 3, 4] }));
    expect(game.stateHash(60)).not.toBe(h60);
  });

  it('a restore zeroes the sim zone the rolled-back ticks had grown', () => {
    const { module, game } = setup();
    run(game, 105);
    const grownTop = module.zoneTop();
    const grownAt = grownTop - 16;
    expect(new Uint8Array(module.memory.buffer, grownAt, 16).some((b) => b !== 0)).toBe(true);
    game.rollbackTo(98);
    expect(module.zoneTop()).toBe(grownAt);
    expect(new Uint8Array(module.memory.buffer, grownAt, 16).every((b) => b === 0)).toBe(true);
    const h90 = game.stateHash(90);
    run(game, 120);
    expect(module.zoneTop()).toBe(grownTop);
    game.resetToStart();
    expect(game.simulatedTick).toBe(-1);
    run(game, 120);
    expect(game.stateHash(90)).toBe(h90);
  });

  it('a rollback past the snapshot ring is refused', () => {
    const { game } = setup();
    run(game, 200);
    expect(() => game.rollbackTo(100)).toThrow(/not kept/);
  });

  it('three NetMatch peers over a 40 ms link on the module agree on every hash', () => {
    const seats = [0, 1, 2];
    const request = {
      matchId: 'm-wasm',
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
    const peers = seats.map(() => setup(0x2049));
    const padTick = seats.map(() => 0);
    const games = seats.map((s) => new WasmGameTimeline(peers[s].module, () => fakePad(s, padTick[s])));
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
    for (let frame = 0; frame < 600; frame++) {
      now += 1000 / 60;
      for (let i = 0; i < wire.length;) {
        const p = wire[i];
        if (p.at <= now) {
          wire.splice(i, 1);
          matches[p.to].receive(p.from, p.bytes, now);
        } else i++;
      }
      for (const s of seats) {
        padTick[s] = Math.max(0, matches[s].session.currentTick(now));
        const r = matches[s].step(now);
        if (r.rollback !== null) rollbacks++;
        expect(r.notices.filter((n) => n.type === 'desync')).toEqual([]);
      }
    }
    expect(rollbacks).toBeGreaterThan(0);
    const last = Math.min(...matches.map((m) => m.session.log.last));
    expect(last).toBeGreaterThan(400);
    const hashTick = Math.floor(last / 30) * 30;
    const hashes = games.map((g) => g.stateHash(hashTick));
    expect(new Set(hashes).size).toBe(1);
    expect(peers.every((p) => p.module.resimulated > 0 || p.snapshots.restores === 0)).toBe(true);
  });
});
