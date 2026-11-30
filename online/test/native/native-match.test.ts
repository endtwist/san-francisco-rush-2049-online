/**
 * The native end to end of an online race (npm run test:native; needs tools/rollback/build.sh): the lobby (dev/server.ts, in-memory
 * store) seats two players over HTTP and starts the race; its match request becomes the match start of two native game processes
 * (tools/rollback/net_game: the canonical start, fiber mode, machine snapshots); two NetSessions race them over a lossy, jittery
 * simulated network with prediction and rollback, each player a bot reading its own peer's state; the host reports the finish.
 *
 * Each peer watches its own seat (net_game --view-seat): its cameras, HUD and listener follow its own car.
 * Checks: the race ends on both peers with the same results; no desync verdict; every hash both peers reported is the same; and the
 * same hashes come out of a third game process that steps the host's canonical log once, with every input on time (it watches the
 * game's own view, seat 0's).
 *
 * NET_GAME (default /tmp/online-rollback/bin/net_game) and RUSH_RESOURCES (default ../Rush2049-Mac/Resources) say where things are.
 */
import type { Server } from 'node:http';
import { mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';
import { afterAll, beforeAll, describe, expect, it } from 'vitest';
import { startDevServer } from '../../dev/server.js';
import { hex64, matchInfoFromRequest } from '../../lib/protocol/index.js';
import { makeContext } from '../../lib/server/context.js';
import { Player, overHttp } from '../helpers/client.js';
import { MatchSim } from '../sim/match-sim.js';
import { NativeGame } from './native-game.js';

const BIN = process.env.NET_GAME ?? '/tmp/online-rollback/bin/net_game';
const RESOURCES = process.env.RUSH_RESOURCES ?? resolve(__dirname, '../../../Rush2049-Mac/Resources');
// 2.5 minutes of race: a lap of TRACK 1 by the drone pilot takes about 70 s; a circuit's race is three laps (its own rule, up to about
// 5 minutes on the circuit's longer tracks, and its last race took 39682 ticks with a drone-piloted human seat on 2026-11-29); a battle to
// three kills takes the bots about 3000 to 30000 ticks
const TICK_LIMIT = Number(
  process.env.NATIVE_MATCH_TICKS ??
    ({ circuit: 60000, battle: 36000 } as Record<string, number>)[process.env.NATIVE_MATCH_MODE ?? ''] ??
    9000,
);
// the mode (NATIVE_MATCH_MODE race | circuit | battle | stunt): a race and a circuit run to the finish, a stunt to its time limit, a battle
// to its points (the battle bots, net_game "pilot": gcb_battle_pilot, pick up weapons and shoot at each other)
const MODE = process.env.NATIVE_MATCH_MODE ?? 'race';
const SETTINGS: Record<string, any> = {
  race: { mode: 'race', track: 0, laps: 1 },
  circuit: { mode: 'circuit', track: 0, laps: 1 },
  battle: { mode: 'battle', track: 0, points: 3, minutes: 1 },
  stunt: { mode: 'stunt', track: 0, minutes: 1 },
};
const RUNS_TO_END = true;
// the test's time limit (a circuit series is several races: NATIVE_MATCH_TIMEOUT_MS, default 20 minutes a race)
const TIMEOUT_MS = Number(
  process.env.NATIVE_MATCH_TIMEOUT_MS ?? (MODE === 'circuit' ? 8 : MODE === 'battle' ? 3 : 1) * 1_200_000,
);
// NATIVE_MATCH_FRAMES=DIR: each peer's frame at tick NATIVE_MATCH_FRAME_TICK into DIR/<mode>_seat<S>.bin (default 900; a battle's 300: both
// cars still in the open, before the bots' chase takes them into the arena's corners)
const FRAMES = process.env.NATIVE_MATCH_FRAMES;
const FRAME_TICK = Number(process.env.NATIVE_MATCH_FRAME_TICK ?? (MODE === 'battle' ? 300 : 900));

let server: Server;
let base = '';
let dir = '';
const games: NativeGame[] = [];

beforeAll(async () => {
  const started = await startDevServer(
    0,
    makeContext({ env: {}, configOverrides: { listCacheMs: 0, signalPollMs: 20 } }),
  );
  server = started.server;
  base = started.url;
  dir = mkdtempSync(join(tmpdir(), 'native-match-'));
});

afterAll(async () => {
  for (const g of games) g.close();
  rmSync(dir, { recursive: true, force: true });
  await new Promise<void>((r) => server.close(() => r()));
});

/** net_game's options for a lobby match request */
function matchArgs(m: any): string[] {
  const seats = m.seats.map(
    (s: any) =>
      `${s.kind === 'human' ? 'human' : s.kind === 'ai' ? 'ai' : 'open'}:${s.car ?? 0}:${(s.name ?? 'SEAT').replace(/[^A-Z0-9]/g, '') || 'SEAT'}`,
  );
  return [
    '--mode',
    m.mode,
    '--track',
    String(m.track),
    '--laps',
    String(m.laps),
    '--seed',
    String(m.seed >>> 0),
    '--race-no',
    String(m.raceNo),
    '--teams',
    m.teams ? '1' : '0',
    '--points',
    String(m.points ?? 0),
    '--minutes',
    String(m.minutes ?? 0),
    '--seats',
    seats.join(','),
    '--circuit-race',
    String(m.circuitRace ?? 0),
    '--standings',
    (m.standings ?? []).join(',') || '0',
  ];
}

type Results = ReturnType<NativeGame['results']>;

/**
 * One match of the room (one race; in a circuit, one race of the series) played by two native peers over a lossy network, each on its
 * own seat and view; checked: no desync, the same hashes on both peers and in a run of the host's canonical log, the same results.
 * The host reports the finish with the results. Returns the results and the room after the report.
 */
async function playMatch(
  host: Player,
  guest: Player,
  roomId: string,
  match: any,
): Promise<{ results: Results; after: any }> {
  const args = matchArgs(match);
  const info = matchInfoFromRequest(match, 0);
  const tag = `r${match.raceNo}`;
  const own: NativeGame[] = [];
  const sim = new MatchSim<NativeGame>({
    seats: info.seatCount,
    seed: 11 + match.raceNo,
    match: { ...info, startMs: 1500 },
    net: { minLat: 20, maxLat: 90, minLoss: 0.02, maxLoss: 0.05 },
    makeGame: (seat) => {
      // each peer watches its own seat (OnlineMatch.your_seat); the simulation hashes the same whichever seat a peer watches
      // and its own player as its screens' host publishes it (--local-name): per-peer state that must stay out of the hash
      const g = new NativeGame(BIN, RESOURCES, dir, `${tag}-peer${seat}`, [
        ...args,
        '--view-seat',
        String(seat),
        '--local-name',
        seat === 0 ? 'SKYLINE' : 'RACER',
      ]);
      games.push(g);
      own.push(g);
      return g;
    },
    pad: (p) => p.game.pilot(p.seat),
  });
  const peers = sim.livePeers();
  expect(peers).toHaveLength(2);
  expect(new Set(peers.map((p) => p.game.startField)).size).toBe(1);

  // race until both peers saw the finish, then a second more for the last inputs to become canonical
  let overAt = -1;
  let framesTaken = false;
  while (sim.now < sim.tickTime(TICK_LIMIT)) {
    sim.run(sim.now + 1000);
    if (FRAMES && !framesTaken && sim.now >= sim.tickTime(FRAME_TICK)) {
      // what each peer shows: its own seat's car (tools/render rdl_dump + rhle_render turn these into pictures)
      for (const p of peers)
        p.game.frame(join(FRAMES, `${MODE}${MODE === 'circuit' ? match.circuitRace : ''}_seat${p.seat}.bin`));
      framesTaken = true;
    }
    // the players keep their lobby seats alive while they race, as the browsers' heartbeats do (each sent again once: the race
    // blocks this process's event loop, and the in-process server's kept-alive sockets close meanwhile)
    await Promise.all(
      [host, guest].map((p) => {
        const beat = () => p.ok('POST', `/api/rooms/${roomId}/heartbeat`);
        return beat().catch(beat).catch(beat);
      }),
    );
    if (overAt < 0 && peers.every((p) => p.game.results().over)) overAt = sim.now;
    if (overAt >= 0 && sim.now >= overAt + 1000) break;
  }

  // the same results everywhere; the host reports the end with them at once (the checks below take longer than the lobby's presence TTL;
  // sent again once when the kept-alive socket is gone, as the heartbeats are)
  const results = peers.map((p) => p.game.results());
  console.log(`NATIVE-RESULTS race=${match.raceNo} over=${overAt >= 0} ${JSON.stringify(results[0])}`);
  expect(results[1]).toEqual(results[0]);
  const report = {
    results: {
      raceNo: match.raceNo,
      circuitRaces: results[0].circuitRaces,
      places: results[0].places.map((pl) => ({ seat: pl.seat, timeMs: pl.timeMs, score: pl.score })),
    },
  };
  const finish = () => host.ok('POST', `/api/rooms/${roomId}/finish`, report);
  const { room: after } = await finish().catch(finish);

  for (const p of peers) expect(p.notices.filter((n) => n.type === 'desync')).toEqual([]);
  const common = Math.min(...peers.map((p) => p.session.log.last));
  expect(new Set(peers.map((p) => hex64(p.session.log.digest(common)))).size).toBe(1);

  // every hash both reported is the same
  const shared = [...peers[0].game.reported.keys()].filter((t) => peers[1].game.reported.has(t));
  expect(shared.length).toBeGreaterThan(50);
  for (const t of shared)
    expect(hex64(peers[1].game.reported.get(t)!)).toBe(hex64(peers[0].game.reported.get(t)!));

  // and so does a run with every input on time: the host's canonical log, stepped once
  const ref = new NativeGame(BIN, RESOURCES, dir, `${tag}-reference`, args);
  games.push(ref);
  own.push(ref);
  const log = peers[0].session.log;
  const differ: number[] = [];
  let checked = 0;
  for (let t = 0; t <= common; t++) {
    const r = log.get(t)!;
    ref.step({ tick: t, inputs: r.inputs, events: r.events, canonical: true });
    const want = peers[0].game.reported.get(t);
    if (want !== undefined) {
      if (ref.hashAfter(t) !== want) differ.push(t);
      checked++;
    }
  }
  if (process.env.NATIVE_MATCH_DUMP) {
    // debugging: the canonical log and the hashes, for tools/rollback replays
    const lines = [];
    for (let t = 0; t <= common; t++) {
      const r = log.get(t)!;
      lines.push(
        `${t} ${r.inputs.join(' ')} | ${r.events.map((e) => `${e.type}:${e.seat}`).join(' ')} | ${peers[0].game.reported.has(t) ? hex64(peers[0].game.reported.get(t)!) : ''}`,
      );
    }
    writeFileSync(`${process.env.NATIVE_MATCH_DUMP}.${tag}`, lines.join('\n') + '\n');
    writeFileSync(`${process.env.NATIVE_MATCH_DUMP}.${tag}.args`, args.join(' ') + '\n');
  }
  expect(differ).toEqual([]);
  if (RUNS_TO_END) expect(overAt).toBeGreaterThan(0);
  expect(checked).toBe(shared.length);

  // the race really ran with rollbacks
  if (MODE === 'race' || MODE === 'circuit')
    expect(results[0].places.filter((pl) => pl.kind === 1 && pl.timeMs > 0)).toHaveLength(2);
  else expect(results[0].places.map((pl) => pl.seat).sort()).toEqual([0, 1]); // battle / stunt: the two humans, by score
  if (MODE === 'battle') {
    // the battle ended on points: the winner has the match's points, from real kills
    expect(results[0].places[0].score).toBe(SETTINGS.battle.points);
    expect(results[0].places[0].score).toBeGreaterThan(results[0].places[1].score);
  }
  const stats = peers.map((p) => ({ net: p.session.stats, game: p.game.stats() }));
  expect(stats.reduce((n, st) => n + st.net.rollbacks, 0)).toBeGreaterThan(10);
  expect(stats.reduce((n, st) => n + st.game.resimulated, 0)).toBeGreaterThan(0);
  console.log(
    `NATIVE-MATCH race=${match.raceNo}${MODE === 'circuit' ? ` circuitRace=${match.circuitRace}` : ''} ticks=${common} hashes=${shared.length} ` +
      `results=${JSON.stringify(results[0].places)} ` +
      stats
        .map(
          (st, i) =>
            `peer${i}: rollbacks=${st.net.rollbacks} maxDepth=${st.net.maxRollbackDepth} resimulated=${st.game.resimulated} ` +
            `tick_ms=${st.game.tickMs} resim_tick_ms=${st.game.resimTickMs} restore_ms=${st.game.restoreMs}`,
        )
        .join(' '),
  );
  for (const g of own) g.close();
  return { results: results[0], after };
}

describe(`two native peers play a lobby match (${MODE}) through NetSession`, () => {
  it(
    'lobby -> match start -> rollback match -> identical hashes and results -> finish' +
      (MODE === 'circuit' ? ' -> every race of the circuit series, the standings carried' : ''),
    async () => {
      const [host, guest] = await Promise.all(
        ['SKYLINE', 'RACER'].map((n, i) =>
          new Player(n, base, overHttp(), `198.51.100.${i + 1}`).login({ buildHash: 'deadbeef' }),
        ),
      );
      const { room } = await host.ok('POST', '/api/rooms', {
        name: 'NATIVE',
        visibility: 'public',
        region: 'us-east',
        settings: { ...SETTINGS[MODE], maxSeats: 2, aiFill: false, aiLevel: 1 },
      });
      await guest.ok('POST', `/api/rooms/${room.id}/join`);
      await guest.ok('POST', `/api/rooms/${room.id}/ready`, { ready: true, car: 2, colour: 0 });
      const { room: racing } = await host.ok('POST', `/api/rooms/${room.id}/start`);
      let match = racing.match;
      expect(match.seats.filter((s: any) => s.kind === 'human')).toHaveLength(2);

      if (MODE !== 'circuit') {
        const { after } = await playMatch(host, guest, room.id, match);
        expect(after.phase).toBe('lobby');
        return;
      }

      // a circuit series: one match per race; the lobby starts the next race with the points so far until the circuit's last
      const standings = new Array<number>(match.seatCount).fill(0);
      const seed = match.seed;
      for (let race = 0; ; race++) {
        expect(match).toMatchObject({ mode: 'circuit', circuitRace: race, standings, seed });
        const { results, after } = await playMatch(host, guest, room.id, match);
        const races = results.circuitRaces;
        expect(races).toBeGreaterThan(1);
        for (const pl of results.places) if (pl.seat >= 0) standings[pl.seat] += pl.score;
        expect(results.places.reduce((n, pl) => n + pl.score, 0)).toBeGreaterThan(0); // the places score
        if (race + 1 < races) {
          expect(after.phase).toBe('racing');
          expect(after.match.matchId).not.toBe(match.matchId);
          match = after.match;
          continue;
        }
        expect(after.phase).toBe('lobby');
        expect(after.series).toMatchObject({ circuitRace: races, races, standings, over: true });
        expect(after.series.history).toHaveLength(races);
        console.log(`NATIVE-CIRCUIT races=${races} standings=${JSON.stringify(standings)}`);
        break;
      }
    },
    TIMEOUT_MS,
  );
});
