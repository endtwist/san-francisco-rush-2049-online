/**
 * WasmGameTimeline against the real game module (web/build.sh match -> web/build/rush2049_match.mjs), not the mock: the
 * canonical start, ticks, a rollback and the same inputs again give the same state hashes, and different inputs give
 * different ones.
 *
 * The module is a build product of the web lane (emsdk), so this test runs when RUSH_MATCH_MODULE names it, e.g.
 *   RUSH_MATCH_MODULE=../build/rush2049_match.mjs RUSH_RESOURCES=../../Rush2049-Mac/Resources npm test -- real-match-module
 * Without the variable the suite is reported as skipped, with the reason in its title.
 */
import path from 'node:path';
import { pathToFileURL } from 'node:url';
import { describe, expect, it } from 'vitest';
import { fakePad } from '../../../online/test/sim/fake-game.js';
import type { TickInputs } from '../../../online/lib/protocol/timeline.js';
import { LinearMemorySnapshots, WasmGameTimeline, type MatchModuleExports } from '../src/wasm-game-timeline.js';
import { MATCH_SIZE, encodeMatch } from '../src/state-layout.js';
import { OnlineMode, OnlineSeatKind, emptyMatch, emptySeat } from '../src/online-types.js';
import type { OnlineMatchModule } from '../src/online-match-run.js';

const modulePath = process.env.RUSH_MATCH_MODULE;
const resources = path.resolve(process.env.RUSH_RESOURCES ?? path.join(__dirname, '../../../Rush2049-Mac/Resources'));

async function load() {
  const factory = (await import(pathToFileURL(path.resolve(modulePath!)).href)).default;
  const module = await factory({ print: () => {}, printErr: () => {} });
  const exports = module as unknown as MatchModuleExports & { rushSnapshotImports: unknown };
  const snapshots = new LinearMemorySnapshots(exports);
  exports.rushSnapshotImports = snapshots.imports();
  let pad = 0;
  const game = new WasmGameTimeline(exports, () => pad);
  game.begin({ venue: 0, car: 2, players: 2, seed: 0x2049, resources });
  return { snapshots, game, setPad: (p: number) => (pad = p) };
}

const ticks = (tick: number, inputs?: number[]): TickInputs => ({
  tick,
  canonical: true,
  inputs: inputs ?? [fakePad(0, tick), fakePad(1, tick)],
  events: [],
});

function run(game: WasmGameTimeline, to: number, inputs?: (t: number) => number[]) {
  for (let t = game.simulatedTick + 1; t <= to; t++) game.advance(ticks(t, inputs?.(t)));
}

describe.skipIf(!modulePath)(`the real Wasm match module${modulePath ? '' : ' (set RUSH_MATCH_MODULE to run)'}`, () => {
  it('rolls back and re-simulates to identical hashes; other inputs give other hashes', async () => {
    const { game } = await load();
    expect(game.simulatedTick).toBe(-1);
    run(game, 95);
    const h60 = game.stateHash(60);
    const h90 = game.stateHash(90);
    game.rollbackTo(55);
    expect(game.simulatedTick).toBe(54);
    run(game, 95);
    expect(game.stateHash(60)).toBe(h60);
    expect(game.stateHash(90)).toBe(h90);
    game.rollbackTo(50);
    run(game, 60, (t) => [0x80000000 + t, 0x40000000]);   // A held on seat 0, B on seat 1: other inputs
    expect(game.stateHash(60)).not.toBe(h60);
  }, 600_000);

  it('two module instances with the same inputs agree on every hash', async () => {
    const a = await load();
    const b = await load();
    run(a.game, 90);
    run(b.game, 90);
    for (const t of [0, 30, 60, 90]) expect(a.game.stateHash(t)).toBe(b.game.stateHash(t));
  }, 600_000);

  /** An online battle of two players (seats 0 and 1) with these TEAM picks; each car slot's team and whether it wears that team's colour. */
  async function battleTeams(teams: number, picks: number[]) {
    const factory = (await import(pathToFileURL(path.resolve(modulePath!)).href)).default;
    const m = (await factory({ print: () => {}, printErr: () => {} })) as OnlineMatchModule & {
      _gcb_web_match_car_teams(out: number): void;
    };
    m.rushSnapshotImports = new LinearMemorySnapshots(m).imports();
    const match = emptyMatch();
    Object.assign(match, { valid: 1, match_id: 'teams', mode: OnlineMode.BATTLE, track: 0, teams, minutes: 3, seed: 0x2049, seat_count: 2, your_seat: 0, input_delay: 2 });
    picks.forEach((team, s) => (match.seats[s] = { ...emptySeat(OnlineSeatKind.HUMAN), name: `P${s}`, car: 2, team }));
    const mp = m._malloc(MATCH_SIZE);
    new Uint8Array(m.memory.buffer).set(encodeMatch(match), mp);
    const bytes = new TextEncoder().encode(resources);
    const res = m._malloc(bytes.length + 1);
    new Uint8Array(m.memory.buffer).set([...bytes, 0], res);
    expect(m._gcb_web_match_begin_online(res, mp)).toBe(0);
    const out = m._malloc(32 * 4);
    m._gcb_web_match_car_teams(out);
    const v = Array.from(new Int32Array(m.memory.buffer, out, 32));
    return picks.map((_, s) => ({ team: v[2 * s], painted: v[2 * s + 1] }));
  }

  it('a battle\'s cars take the players\' TEAM picks with TEAMS on, and wear those teams\' colours', async () => {
    expect(await battleTeams(1, [3, 1])).toEqual([{ team: 3, painted: 1 }, { team: 1, painted: 1 }]);
    expect(await battleTeams(1, [2, -1])).toEqual([{ team: 2, painted: 1 }, { team: 1, painted: 1 }]);   // no pick: the default by order
    expect(await battleTeams(1, [2, 2])).toEqual([{ team: 0, painted: 1 }, { team: 1, painted: 1 }]);    // one team for all: the default
    expect(await battleTeams(0, [3, 3])).toEqual([{ team: 0, painted: 1 }, { team: 1, painted: 1 }]);    // TEAMS off: a team each
  }, 600_000);
});
