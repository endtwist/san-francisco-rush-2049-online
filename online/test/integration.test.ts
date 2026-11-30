/**
 * Integration harness: the API runs in a local HTTP server (dev/server.ts, the same router the Vercel
 * functions use, in-memory store) and 16 simulated players drive it over real HTTP:
 * browse / create / join / ready / start (+ WebRTC signalling to the host), a private room by code,
 * quick match, kick and host transfer, rematch, leaving. The race room's match request then seeds a
 * protocol simulation of the race itself.
 */
import type { Server } from 'node:http';
import { afterAll, beforeAll, describe, expect, it } from 'vitest';
import { startDevServer } from '../dev/server.js';
import { hex64, matchInfoFromRequest } from '../lib/protocol/index.js';
import { makeContext } from '../lib/server/context.js';
import { Player, overHttp, testInvite } from './helpers/client.js';
import { MatchSim } from './sim/match-sim.js';

const NAMES = [
  'SKYLINE',
  'RACER',
  'TURBO TINA',
  'NITRO NED',
  'ZIPPY',
  'APEX',
  'VORTEX',
  'BLAZE',
  'ROSA',
  'DUSTY',
  'QUICKSAND',
  'MAVERICK',
  'PIXEL',
  'JETSTREAM',
  'COMET',
  'GRIDLOCK',
];

let server: Server;
let base = '';
let P: Player[] = [];

beforeAll(async () => {
  // listCacheMs 0: the harness checks the browser list right after changes (production caches ~1.5 s)
  const started = await startDevServer(
    0,
    makeContext({ env: {}, configOverrides: { listCacheMs: 0, signalPollMs: 20 } }),
  );
  server = started.server;
  base = started.url;
  // every player opens the same invite link over HTTP first (its cookie then rides on every call)
  const invite = await testInvite(started.ctx, 'integration');
  P = await Promise.all(
    NAMES.map((n, i) =>
      new Player(n, base, overHttp(), `198.51.100.${i + 1}`).login({ buildHash: 'deadbeef' }, invite),
    ),
  );
});

afterAll(() => new Promise<void>((r) => server.close(() => r())));

describe('lobby flow with 16 players over HTTP', () => {
  let raceRoom = '';
  let firstMatch: any;

  it('health', async () => {
    expect(await P[0].ok('GET', '/api/health')).toMatchObject({ ok: true, store: 'memory' });
  });

  it('browse, create, join, ready, start, and signal to the host', async () => {
    const [host, ...rest] = P.slice(0, 8);
    const { room } = await host.ok('POST', '/api/rooms', {
      name: 'MIDNIGHT 2049',
      visibility: 'public',
      region: 'us-east',
      settings: { mode: 'race', track: 5, laps: 3, maxSeats: 16, aiFill: true, aiLevel: 1 },
    });
    raceRoom = room.id;

    // seven players find it in the browser (filtered) and join at the same time: optimistic writes must
    // give everyone a distinct seat
    const found = await Promise.all(
      rest.map((p) => p.ok('GET', '/api/rooms?mode=race&region=us-east&freeSeats=1&compat=deadbeef:-')),
    );
    for (const f of found) expect(f.rooms.map((r: any) => r.id)).toContain(raceRoom);
    await Promise.all(rest.map((p) => p.ok('POST', `/api/rooms/${raceRoom}/join`)));
    const { room: full } = await host.ok('GET', `/api/rooms/${raceRoom}`);
    expect(full.members).toHaveLength(8);
    expect(new Set(full.members.map((m: any) => m.seat))).toEqual(new Set([0, 1, 2, 3, 4, 5, 6, 7]));

    // everyone heartbeats concurrently
    await Promise.all(P.slice(0, 8).map((p) => p.ok('POST', `/api/rooms/${raceRoom}/heartbeat`)));

    // ready-up with car choices; the host starts
    await Promise.all(
      rest.map((p, i) =>
        p.ok('POST', `/api/rooms/${raceRoom}/ready`, { ready: true, car: i, colour: i % 4 }),
      ),
    );
    const { room: racing } = await host.ok('POST', `/api/rooms/${raceRoom}/start`);
    firstMatch = racing.match;
    expect(racing.phase).toBe('racing');
    expect(firstMatch.seats.filter((s: any) => s.kind === 'human')).toHaveLength(8);
    expect(firstMatch.seats.filter((s: any) => s.kind === 'ai')).toHaveLength(8);
    expect(firstMatch.migrationOrder).toEqual([0, 1, 2, 3, 4, 5, 6, 7]);
    const views = await Promise.all(P.slice(0, 8).map((p) => p.ok('GET', `/api/rooms/${raceRoom}/match`)));
    for (const v of views) expect(v.match).toEqual(firstMatch);

    // WebRTC signalling in a star around the host: every peer sends an offer + ICE to the host, the host
    // answers each one, every peer gets exactly its answer
    await Promise.all(
      rest.map(async (p) => {
        await p.ok('POST', '/api/signal', {
          roomId: raceRoom,
          to: host.playerId,
          kind: 'offer',
          data: `v=0 offer-from-${p.playerId}`,
        });
        await p.ok('POST', '/api/signal', {
          roomId: raceRoom,
          to: host.playerId,
          kind: 'ice',
          data: JSON.stringify({ candidate: `c-${p.playerId}` }),
        });
      }),
    );
    const inbox: any[] = [];
    while (inbox.length < 14)
      inbox.push(...(await host.ok('GET', `/api/signal?roomId=${raceRoom}&wait=2000`)).messages);
    const offers = inbox.filter((m) => m.kind === 'offer');
    expect(new Set(offers.map((m) => m.from))).toEqual(new Set(rest.map((p) => p.playerId)));
    await Promise.all(
      offers.map((o) =>
        host.ok('POST', '/api/signal', {
          roomId: raceRoom,
          to: o.from,
          kind: 'answer',
          data: `answer-to-${o.from}`,
        }),
      ),
    );
    const answers = await Promise.all(
      rest.map((p) => p.ok('GET', `/api/signal?roomId=${raceRoom}&wait=2000`)),
    );
    answers.forEach((a, i) =>
      expect(a.messages.map((m: any) => m.data)).toEqual([`answer-to-${rest[i].playerId}`]),
    );

    // TURN is not configured locally: a clear 503 with STUN-only servers
    const turn = await P[1].call('POST', '/api/turn');
    expect(turn.status).toBe(503);
    expect(turn.body.error).toBe('turn_not_configured');
  });

  it('a private room by code', async () => {
    const [host, a, b, c, d] = P.slice(8, 13);
    const { room } = await host.ok('POST', '/api/rooms', {
      name: 'FRIENDS ONLY',
      visibility: 'private',
      settings: { mode: 'battle', maxSeats: 4 },
    });
    expect((await a.ok('GET', '/api/rooms')).rooms.map((r: any) => r.id)).not.toContain(room.id);
    for (const p of [a, b, c]) await p.ok('POST', '/api/rooms/join', { code: room.code });
    expect((await d.call('POST', '/api/rooms/join', { code: room.code })).body.error).toBe('room_full');
    expect((await d.call('POST', `/api/rooms/${room.id}/join`)).body.error).toBe('private_room');
    for (const p of [a, b, c]) await p.ok('POST', `/api/rooms/${room.id}/ready`);
    const { room: r } = await host.ok('POST', `/api/rooms/${room.id}/start`);
    expect(r.match.seats.map((s: any) => s.kind)).toEqual(['human', 'human', 'human', 'human']);
    expect(r.match.aiTakeover).toBe(false);
  });

  it('quick match fills one room', async () => {
    const qs = P.slice(12, 16);
    const first = await qs[0].ok('POST', '/api/rooms/quick', { mode: 'stunt', region: 'europe' });
    expect(first.created).toBe(true);
    for (const p of qs.slice(1)) {
      const r = await p.ok('POST', '/api/rooms/quick', { mode: 'stunt', region: 'europe' });
      expect(r.created).toBe(false);
      expect(r.room.id).toBe(first.room.id);
    }
    const { room } = await qs[0].ok('GET', `/api/rooms/${first.room.id}`);
    expect(room.members.map((m: any) => m.name)).toEqual(['PIXEL', 'JETSTREAM', 'COMET', 'GRIDLOCK']);
  });

  it('kick and host transfer between races', async () => {
    const host = P[0];
    expect((await host.call('POST', `/api/rooms/${raceRoom}/settings`, { laps: 5 })).body.error).toBe(
      'race_in_progress',
    );
    await host.ok('POST', `/api/rooms/${raceRoom}/finish`);
    await host.ok('POST', `/api/rooms/${raceRoom}/kick`, { playerId: P[7].playerId });
    expect((await P[7].call('POST', `/api/rooms/${raceRoom}/join`)).body.error).toBe('kicked');
    expect((await P[7].call('GET', `/api/signal?roomId=${raceRoom}`)).status).toBe(403);
    const { room } = await host.ok('POST', `/api/rooms/${raceRoom}/host`, { playerId: P[1].playerId });
    expect(room.hostId).toBe(P[1].playerId);
    expect((await host.call('POST', `/api/rooms/${raceRoom}/settings`, { laps: 5 })).body.error).toBe(
      'not_host',
    );
    const { room: r2 } = await P[1].ok('POST', `/api/rooms/${raceRoom}/settings`, { laps: 5, track: 1 });
    expect(r2.settings).toMatchObject({ laps: 5, track: 1 });
    expect(r2.members).toHaveLength(7);
  });

  it('rematch: when all seven vote, the next race starts with the new host and settings', async () => {
    const members = P.slice(0, 7);
    for (const p of members.slice(0, 6)) {
      const { room } = await p.ok('POST', `/api/rooms/${raceRoom}/rematch`);
      expect(room.phase).toBe('lobby');
    }
    const { room } = await members[6].ok('POST', `/api/rooms/${raceRoom}/rematch`);
    expect(room.phase).toBe('racing');
    expect(room.match.raceNo).toBe(2);
    expect(room.match.matchId).not.toBe(firstMatch.matchId);
    expect(room.match).toMatchObject({ hostSeat: 1, laps: 5, track: 1, seatCount: 16 });
    expect(room.match.migrationOrder).toEqual([1, 2, 3, 4, 5, 6, 0]);
    expect(room.match.seats[7].kind).toBe('ai'); // the kicked player's seat is a drone now

    // The race itself: the match request drives a protocol simulation (host drop included).
    const info = matchInfoFromRequest(room.match, 0);
    const sim = new MatchSim({ seats: info.seatCount, seed: 5, match: { ...info, startMs: 1500 } });
    sim.at(sim.tickTime(300), () => sim.kill(1));
    sim.run(sim.tickTime(700));
    const live = sim.livePeers();
    expect(live.map((p) => p.seat)).toEqual([0, 2, 3, 4, 5, 6]);
    const common = Math.min(...live.map((p) => p.session.log.last));
    expect(new Set(live.map((p) => hex64(p.session.log.digest(common)))).size).toBe(1);
    for (const p of live) expect(p.session.hostSeat).toBe(2); // next seat after 1 in the fixed order
  });

  it('players leave; the last one out closes the room', async () => {
    for (const p of P.slice(0, 7)) await p.ok('POST', `/api/rooms/${raceRoom}/leave`);
    expect((await P[0].call('GET', `/api/rooms/${raceRoom}`)).status).toBe(404);
    expect((await P[0].ok('GET', '/api/rooms')).rooms.map((r: any) => r.id)).not.toContain(raceRoom);
  });
});
