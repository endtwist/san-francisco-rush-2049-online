import { beforeEach, describe, expect, it } from 'vitest';
import { makeContext, type Ctx } from '../lib/server/context.js';
import { HttpError } from '../lib/server/http.js';
import { PROTOCOL_HEADER, PROTOCOL_VERSION } from '../lib/protocol/types.js';
import { MemoryStore } from '../lib/server/memory-store.js';
import { cleanName, isBlocked } from '../lib/server/names.js';
import {
  DEFAULT_SETTINGS,
  mergeSettings,
  newestOfNameFirst,
  normaliseCode,
  parseListFilter,
} from '../lib/server/rooms.js';
import { UpstashStore } from '../lib/server/upstash-store.js';
import { Player, inProcess, testInvite } from './helpers/client.js';

/** fetch's url argument as a string (string, URL or Request) */
const urlOf = (u: string | URL | Request): string =>
  typeof u === 'string' ? u : u instanceof URL ? u.href : u.url;

let clock: { t: number };
let ctx: Ctx;
let n = 0;
/** One invite per test's context; every player opens its link before making a session. */
let invite: Promise<string> | null = null;

function setup(env: Record<string, string> = {}, fetchFn?: typeof fetch) {
  clock = { t: 1_800_000_000_000 };
  const now = () => clock.t;
  ctx = makeContext({
    env,
    now,
    store: new MemoryStore(now),
    fetch: fetchFn,
    sleep: async (ms) => {
      clock.t += ms;
    },
    configOverrides: { listCacheMs: 0 },
  });
  invite = null;
}
const player = async (name: string, extra?: Record<string, unknown>) =>
  new Player(name, 'http://test', inProcess(ctx), `10.0.0.${++n}`).login(
    extra,
    await (invite ??= testInvite(ctx)),
  );

beforeEach(() => setup());

describe('names', () => {
  it('accepts the game character set and upper-cases', () => {
    expect(cleanName('turbo tina', 12)).toBe('TURBO TINA');
    expect(cleanName('R-2049!?', 12)).toBe('R-2049!?');
  });
  it('rejects other characters, bad spacing, length and blocked words', () => {
    for (const bad of [
      '',
      'ÉCLAIR',
      'A_B',
      '<script>',
      ' LEAD',
      'TWO  SP',
      'X'.repeat(13),
      '...',
      'F U C K',
      'SH1T',
      'N4ZI',
      'A\0B', // NUL
      'A\nB',
      'A\tB',
      'A\u0007B', // control character
      'A\u200bB', // zero-width space
      'A\u00a0B', // no-break space
      'RACER😀',
      'straße', // 'ß'.toUpperCase() is 'SS': would pass the ASCII check after upper-casing
      'ıce', // dotless i upper-cases to 'I'
      'ﬀ', // ligature upper-cases to 'FF'
      'ＲＡＣＥＲ', // full-width letters
      'Х' + 'ELLO', // Cyrillic Kha, looks like X
    ]) {
      expect(() => cleanName(bad, 12), bad).toThrow(HttpError);
    }
    expect(() => cleanName('X'.repeat(20), 20, 'room_name')).not.toThrow();
    expect(() => cleanName('X'.repeat(21), 20, 'room_name')).toThrow(HttpError);
    expect(() => cleanName(42, 12)).toThrow(HttpError);
    expect(() => cleanName(['RACER'], 12)).toThrow(HttpError);
    expect(isBlocked('GRAPE')).toBe(false);
    expect(isBlocked('COCKPIT')).toBe(false);
  });
});

describe('sessions', () => {
  it('creates, reads and renames a session; rejects missing tokens', async () => {
    const p = await player('RACER');
    expect(p.playerId).toMatch(/^p[a-z2-9]{11}$/);
    expect((await p.ok('GET', '/api/session')).name).toBe('RACER');
    expect((await p.ok('PUT', '/api/session', { name: 'APEX' })).name).toBe('APEX');
    const anon = new Player('X', 'http://test', inProcess(ctx), '1.1.1.1');
    expect((await anon.call('GET', '/api/session')).status).toBe(401);
    // online play is public: a browser with no invite gets a session
    expect((await anon.call('POST', '/api/session', { name: 'RACER' })).status).toBe(201);
    expect((await anon.call('POST', '/api/session', { name: 'bad_name' })).body.error).toBe('name_charset');
  });
  it('validates build and ROM hashes (hashes only)', async () => {
    const anon = new Player('X', 'http://test', inProcess(ctx), '1.1.1.2');
    await anon.openInvite(await (invite ??= testInvite(ctx)));
    expect((await anon.call('POST', '/api/session', { name: 'X', buildHash: 'zz' })).body.error).toBe(
      'bad_build_hash',
    );
    expect(
      (await anon.call('POST', '/api/session', { name: 'X', buildHash: 'abcdef12', romHash: '1'.repeat(40) }))
        .status,
    ).toBe(201);
  });
});

describe('rooms', () => {
  it('limits room creation per IP as well as per player (quick match included)', async () => {
    ctx.config.limits = { ...ctx.config.limits, create: [100, 60], createIp: [3, 600], session: [100, 60] };
    const ps = await Promise.all(
      [0, 1, 2, 3].map((i) => new Player(`R${i}`, 'http://test', inProcess(ctx), '6.6.6.6').login()),
    );
    const got = [];
    for (const [i, p] of ps.entries())
      got.push(
        (await p.call('POST', i === 3 ? '/api/rooms/quick' : '/api/rooms', i === 3 ? { mode: 'stunt' } : {}))
          .status,
      );
    expect(got).toEqual([201, 201, 201, 429]);
    const other = await new Player('S', 'http://test', inProcess(ctx), '6.6.6.7').login();
    expect((await other.call('POST', '/api/rooms', {})).status).toBe(201);
  });
  it('creates a public room that the browser lists, with filters and CDN caching (without invites)', async () => {
    setup({ ONLINE_INVITES: 'off' });
    const h = await player('HOST');
    const { room } = await h.ok('POST', '/api/rooms', {
      name: 'FRIDAY NIGHT',
      settings: { mode: 'battle', track: 5 },
      region: 'europe',
    });
    expect(room.code).toMatch(/^[A-Z2-9]{6}$/);
    expect(room.settings).toMatchObject({ mode: 'battle', track: 5, aiFill: false, maxSeats: 8 });
    const list = await h.call('GET', '/api/rooms');
    expect(list.headers.get('cache-control')).toContain('s-maxage');
    expect(list.body.rooms.map((r: any) => r.name)).toEqual(['FRIDAY NIGHT']);
    expect((await h.ok('GET', '/api/rooms?mode=race')).rooms).toEqual([]);
    expect((await h.ok('GET', '/api/rooms?mode=battle&region=europe&freeSeats=1')).rooms).toHaveLength(1);
    expect((await h.ok('GET', '/api/rooms?track=4')).rooms).toHaveLength(0);
    expect((await h.call('GET', '/api/rooms?mode=nope')).status).toBe(400);
  });

  it('keeps private rooms out of the list and requires the code', async () => {
    const h = await player('HOST');
    const g = await player('GUEST');
    const { room } = await h.ok('POST', '/api/rooms', { visibility: 'private' });
    expect((await g.ok('GET', '/api/rooms')).rooms).toEqual([]);
    expect((await g.call('GET', `/api/rooms/${room.id}`)).status).toBe(404);
    expect((await g.call('POST', `/api/rooms/${room.id}/join`)).body.error).toBe('private_room');
    expect((await g.call('POST', '/api/rooms/join', { code: 'ZZZZZZ' })).status).toBe(404);
    const joined = await g.ok('POST', '/api/rooms/join', { code: room.code.toLowerCase() });
    expect(joined.room.members.map((m: any) => m.name)).toEqual(['HOST', 'GUEST']);
  });

  it('enforces seats, kicks for good, hands over host and validates settings', async () => {
    const h = await player('HOST');
    const { room } = await h.ok('POST', '/api/rooms', { settings: { maxSeats: 2 } });
    const a = await player('A');
    const b = await player('B');
    await a.ok('POST', `/api/rooms/${room.id}/join`);
    expect((await b.call('POST', `/api/rooms/${room.id}/join`)).body.error).toBe('room_full');
    expect((await a.call('POST', `/api/rooms/${room.id}/kick`, { playerId: h.playerId })).body.error).toBe(
      'not_host',
    );
    await h.ok('POST', `/api/rooms/${room.id}/kick`, { playerId: a.playerId });
    expect((await a.call('POST', `/api/rooms/${room.id}/join`)).body.error).toBe('kicked');
    await b.ok('POST', `/api/rooms/${room.id}/join`);
    expect((await h.call('POST', `/api/rooms/${room.id}/settings`, { maxSeats: 1 })).status).toBe(400);
    expect((await h.call('POST', `/api/rooms/${room.id}/settings`, { laps: 99 })).body.error).toBe(
      'bad_laps',
    );
    expect((await h.call('POST', `/api/rooms/${room.id}/settings`, { warp: 1 })).body.error).toBe(
      'unknown_setting',
    );
    const r2 = await h.ok('POST', `/api/rooms/${room.id}/settings`, {
      mode: 'stunt',
      maxSeats: 8,
      name: 'wings up',
    });
    expect(r2.room.settings).toMatchObject({ mode: 'stunt', aiFill: false, maxSeats: 8, track: 2 });
    expect(r2.room.name).toBe('WINGS UP');
    const r3 = await h.ok('POST', `/api/rooms/${room.id}/host`, { playerId: b.playerId });
    expect(r3.room.hostId).toBe(b.playerId);
    expect((await h.call('POST', `/api/rooms/${room.id}/settings`, { laps: 2 })).body.error).toBe('not_host');
  });

  it("keeps each player's battle team pick and puts it in the match seats", async () => {
    const h = await player('HOST');
    const { room } = await h.ok('POST', '/api/rooms', {
      settings: { mode: 'battle', teams: true, maxSeats: 4 },
    });
    expect(room.members[0].team).toBe(-1); // no pick yet
    const g = await player('GUEST');
    await g.ok('POST', `/api/rooms/${room.id}/join`);
    await h.ok('POST', `/api/rooms/${room.id}/ready`, { ready: false, car: 2, colour: 0, team: 3 });
    const { room: r1 } = await g.ok('POST', `/api/rooms/${room.id}/ready`, { ready: true, car: 4, team: 1 });
    expect(r1.members.map((m: any) => m.team)).toEqual([3, 1]);
    // the pick stays when a later call leaves it out (READY alone)
    await g.ok('POST', `/api/rooms/${room.id}/ready`, { ready: true });
    for (const bad of [4, -2, 1.5, 'red']) {
      expect(
        (await g.call('POST', `/api/rooms/${room.id}/ready`, { ready: true, team: bad })).body.error,
        String(bad),
      ).toBe('bad_team');
    }
    const { room: r } = await h.ok('POST', `/api/rooms/${room.id}/start`);
    expect(r.match.teams).toBe(true);
    expect(r.match.seats.map((s: any) => s.team)).toEqual([3, 1, undefined, undefined]);
  });

  it('keeps CATCH UP at its default where no drones race (battle, stunt)', async () => {
    expect(mergeSettings(DEFAULT_SETTINGS, { mode: 'battle', catchUp: false }).catchUp).toBe(
      DEFAULT_SETTINGS.catchUp,
    );
    expect(mergeSettings(DEFAULT_SETTINGS, { mode: 'stunt', catchUp: false }).catchUp).toBe(
      DEFAULT_SETTINGS.catchUp,
    );
    expect(mergeSettings(DEFAULT_SETTINGS, { mode: 'race', catchUp: false }).catchUp).toBe(false);
    expect(mergeSettings(DEFAULT_SETTINGS, { mode: 'circuit', catchUp: false }).catchUp).toBe(false);
  });

  it('starts a race when everyone is ready and builds the match request', async () => {
    const h = await player('HOST');
    const { room } = await h.ok('POST', '/api/rooms', {
      settings: { mode: 'race', maxSeats: 6, aiFill: true, laps: 4 },
    });
    const g = await player('GUEST');
    await g.ok('POST', `/api/rooms/${room.id}/join`);
    expect((await h.call('POST', `/api/rooms/${room.id}/start`)).body.error).toBe('not_ready');
    await g.ok('POST', `/api/rooms/${room.id}/ready`, { ready: true, car: 7, colour: 3 });
    const { room: r } = await h.ok('POST', `/api/rooms/${room.id}/start`);
    expect(r.phase).toBe('racing');
    const m = r.match;
    expect(m.seats.map((s: any) => s.kind)).toEqual(['human', 'human', 'ai', 'ai', 'ai', 'ai']);
    expect(m.seats[1]).toMatchObject({ playerId: g.playerId, car: 7, colour: 3 });
    expect(m).toMatchObject({
      seatCount: 6,
      hostSeat: 0,
      migrationOrder: [0, 1],
      aiTakeover: true,
      laps: 4,
      startTick: 0,
      raceNo: 1,
    });
    expect(m.startAt).toBe(clock.t + ctx.config.startDelayMs);
    expect((await g.ok('GET', `/api/rooms/${room.id}/match`)).match.matchId).toBe(m.matchId);
    expect((await h.call('POST', `/api/rooms/${room.id}/settings`, { laps: 2 })).body.error).toBe(
      'race_in_progress',
    );
    await h.ok('POST', `/api/rooms/${room.id}/finish`);
    // rematch: when everyone votes, the next race starts with the same settings
    const v1 = await g.ok('POST', `/api/rooms/${room.id}/rematch`);
    expect(v1.room.phase).toBe('lobby');
    const v2 = await h.ok('POST', `/api/rooms/${room.id}/rematch`);
    expect(v2.room.phase).toBe('racing');
    expect(v2.room.match.raceNo).toBe(2);
    expect(v2.room.match.matchId).not.toBe(m.matchId);
  });

  it('ends a stunt race whose scores run into the thousands', async () => {
    const h = await player('HOST');
    const { room } = await h.ok('POST', '/api/rooms', { settings: { mode: 'stunt', track: 1, maxSeats: 2 } });
    const g = await player('GUEST');
    await g.ok('POST', `/api/rooms/${room.id}/join`);
    await g.ok('POST', `/api/rooms/${room.id}/ready`);
    const { room: r } = await h.ok('POST', `/api/rooms/${room.id}/start`);
    const { room: end } = await h.ok('POST', `/api/rooms/${room.id}/finish`, {
      results: {
        raceNo: r.match.raceNo,
        places: [
          { seat: 0, timeMs: -1, score: 48250 },
          { seat: 1, timeMs: -1, score: 12900 },
        ],
      },
    });
    expect(end.phase).toBe('lobby');
  });

  it('runs a circuit series: one match per race, the standings carried from race to race', async () => {
    const h = await player('HOST');
    const { room } = await h.ok('POST', '/api/rooms', {
      settings: { mode: 'circuit', track: 1, maxSeats: 3, aiFill: true },
    });
    const g = await player('GUEST');
    await g.ok('POST', `/api/rooms/${room.id}/join`);
    await g.ok('POST', `/api/rooms/${room.id}/ready`);
    const { room: r1 } = await h.ok('POST', `/api/rooms/${room.id}/start`);
    expect(r1.match).toMatchObject({ mode: 'circuit', circuitRace: 0, standings: [0, 0, 0], raceNo: 1 });
    const seed = r1.match.seed;
    const report = (raceNo: number, scores: number[], circuitRaces = 3) => ({
      results: {
        raceNo,
        circuitRaces,
        places: scores.map((score, seat) => ({ seat, timeMs: 60000 + seat, score })),
      },
    });
    // the guest cannot report, nor a report of another race count
    expect((await g.call('POST', `/api/rooms/${room.id}/finish`, report(1, [10, 6, 4]))).body.error).toBe(
      'not_host',
    );
    expect((await h.call('POST', `/api/rooms/${room.id}/finish`, report(7, [10, 6, 4]))).body.error).toBe(
      'stale_results',
    );
    expect(
      (
        await h.call('POST', `/api/rooms/${room.id}/finish`, {
          results: { raceNo: 1, places: [{ seat: 9, score: 1 }] },
        })
      ).body.error,
    ).toBe('bad_results');
    // race 1 done: race 2 starts at once, same seed (the circuit's schedule), the points so far
    const { room: r2 } = await h.ok('POST', `/api/rooms/${room.id}/finish`, report(1, [10, 6, 4]));
    expect(r2.phase).toBe('racing');
    expect(r2.match).toMatchObject({ circuitRace: 1, standings: [10, 6, 4], raceNo: 2, seed });
    expect(r2.match.matchId).not.toBe(r1.match.matchId);
    const { room: r3 } = await h.ok('POST', `/api/rooms/${room.id}/finish`, report(2, [4, 10, 6]));
    expect(r3.match).toMatchObject({ circuitRace: 2, standings: [14, 16, 10], raceNo: 3, seed });
    // the last race: back to the lobby with the series' final standings
    const { room: end } = await h.ok('POST', `/api/rooms/${room.id}/finish`, report(3, [6, 4, 10]));
    expect(end.phase).toBe('lobby');
    expect(end.series).toMatchObject({ circuitRace: 3, races: 3, standings: [20, 20, 20], over: true });
    expect(end.series.history).toEqual([
      [10, 6, 4],
      [4, 10, 6],
      [6, 4, 10],
    ]);
    // the next start is a new series
    await g.ok('POST', `/api/rooms/${room.id}/ready`);
    const { room: again } = await h.ok('POST', `/api/rooms/${room.id}/start`);
    expect(again.match).toMatchObject({ circuitRace: 0, standings: [0, 0, 0] });
    // a finish without results ends the series
    const { room: stopped } = await h.ok('POST', `/api/rooms/${room.id}/finish`);
    expect(stopped.phase).toBe('lobby');
    expect(stopped.series.over).toBe(true);
  });

  it('battle never fills seats with AI and needs two players', async () => {
    const h = await player('HOST');
    const { room } = await h.ok('POST', '/api/rooms', {
      settings: { mode: 'battle', maxSeats: 4, aiFill: true },
    });
    expect((await h.call('POST', `/api/rooms/${room.id}/start`)).body.error).toBe('not_enough_players');
    const g = await player('G');
    await g.ok('POST', `/api/rooms/${room.id}/join`);
    await g.ok('POST', `/api/rooms/${room.id}/ready`);
    const { room: r } = await h.ok('POST', `/api/rooms/${room.id}/start`);
    expect(r.match.seats.map((s: any) => s.kind)).toEqual(['human', 'human', 'empty', 'empty']);
    expect(r.match.aiTakeover).toBe(false);
  });

  it('passes host to the next seat when the host leaves, and closes the room when the last player leaves', async () => {
    const h = await player('HOST');
    const { room } = await h.ok('POST', '/api/rooms', {});
    const ps = [await player('ONE'), await player('TWO'), await player('THREE')];
    for (const p of ps) await p.ok('POST', `/api/rooms/${room.id}/join`);
    await ps[0].ok('POST', `/api/rooms/${room.id}/leave`); // seat 1 empties
    await h.ok('POST', `/api/rooms/${room.id}/leave`);
    const { room: r } = await ps[1].ok('GET', `/api/rooms/${room.id}`);
    expect(r.hostId).toBe(ps[1].playerId); // seat 2 is next after seat 0
    await ps[1].ok('POST', `/api/rooms/${room.id}/leave`);
    expect((await ps[2].ok('POST', `/api/rooms/${room.id}/leave`)).closed).toBe(true);
    expect((await ps[2].call('GET', `/api/rooms/${room.id}`)).status).toBe(404);
    expect((await ps[2].call('POST', '/api/rooms/join', { code: room.code })).status).toBe(404);
  });

  it('drops silent members after the presence TTL and lets abandoned rooms expire', async () => {
    const h = await player('HOST');
    const { room } = await h.ok('POST', '/api/rooms', {});
    const g = await player('GHOST');
    await g.ok('POST', `/api/rooms/${room.id}/join`);
    clock.t += 30_000;
    await h.ok('POST', `/api/rooms/${room.id}/heartbeat`);
    clock.t += 30_000; // ghost's presence (45 s) is gone, host's is not
    const { room: r } = await h.ok('GET', `/api/rooms/${room.id}`);
    expect(r.members.map((m: any) => m.name)).toEqual(['HOST']);
    clock.t += 2 * 60_000; // no heartbeats: off the browser list
    expect((await h.ok('GET', '/api/rooms')).rooms).toEqual([]);
    clock.t += 31 * 60_000; // and the room itself expires
    expect((await h.call('GET', `/api/rooms/${room.id}`)).status).toBe(404);
    // only sessions / index / counters remain, and the invite (its record, code, use count and index) with its two browser sessions
    expect((ctx.store as MemoryStore).size()).toBeLessThan(16);
  });

  it('closes rooms whose match ended or whose players left; a room found by name is the newest', async () => {
    // match 1: a race run to its end, then every tab closes (no leave call, no more reads or heartbeats)
    const h1 = await player('HOST');
    const { room: old } = await h1.ok('POST', '/api/rooms', { name: 'TEST ROOM' });
    const g1 = await player('GUEST');
    await g1.ok('POST', `/api/rooms/${old.id}/join`);
    await g1.ok('POST', `/api/rooms/${old.id}/ready`, { ready: true });
    await h1.ok('POST', `/api/rooms/${old.id}/start`);
    await h1.ok('POST', `/api/rooms/${old.id}/finish`);
    // match 2 opens a room of the same name while match 1's members were seen moments ago: the newest is listed first
    clock.t += 5_000;
    const h2 = await player('HOST');
    const { room: fresh } = await h2.ok('POST', '/api/rooms', { name: 'TEST ROOM' });
    const joiner = await player('JOINER');
    const listed = (await joiner.ok('GET', '/api/rooms')).rooms;
    expect(listed.map((r: any) => r.id)).toEqual([fresh.id, old.id]); // the old room has more players; the new one is first all the same
    const byName = listed.find((r: any) => r.name === 'TEST ROOM');
    expect((await joiner.ok('POST', `/api/rooms/${byName.id}/join`)).room.id).toBe(fresh.id);
    // match 1's members not seen for liveSeenSec: off the list and out of quick match (match 2's members keep reading their room)
    clock.t += ctx.config.liveSeenSec * 1000;
    await h2.ok('GET', `/api/rooms/${fresh.id}`);
    await joiner.ok('GET', `/api/rooms/${fresh.id}`);
    expect((await joiner.ok('GET', '/api/rooms')).rooms.map((r: any) => r.id)).toEqual([fresh.id]);
    const quick = await player('QUICK');
    expect((await quick.ok('POST', '/api/rooms/quick', {})).room.id).toBe(fresh.id);
    // their presence expired: the list closes the room, and its code is free
    clock.t += ctx.config.presenceTtlSec * 1000;
    for (const p of [h2, joiner, quick]) await p.ok('GET', `/api/rooms/${fresh.id}`);
    await joiner.ok('GET', '/api/rooms');
    expect((await joiner.call('GET', `/api/rooms/${old.id}`)).status).toBe(404);
    expect((await joiner.call('POST', '/api/rooms/join', { code: old.code })).status).toBe(404);
    // a room whose players left in the middle of a race closes the same way
    const h3 = await player('RACER');
    const { room: racing } = await h3.ok('POST', '/api/rooms', { name: 'MID RACE' });
    const g3 = await player('RIVAL');
    await g3.ok('POST', `/api/rooms/${racing.id}/join`);
    await g3.ok('POST', `/api/rooms/${racing.id}/ready`, { ready: true });
    expect((await h3.ok('POST', `/api/rooms/${racing.id}/start`)).room.phase).toBe('racing');
    clock.t += (ctx.config.presenceTtlSec + 1) * 1000;
    for (const p of [h2, joiner, quick]) await p.ok('GET', `/api/rooms/${fresh.id}`);
    expect((await h2.ok('GET', '/api/rooms')).rooms.map((r: any) => r.name)).toEqual(['TEST ROOM']);
    expect((await h2.call('GET', `/api/rooms/${racing.id}`)).status).toBe(404);
  });

  it('lists the newest of each name first and keeps the places of the others', () => {
    const r = (name: string, createdAt: number) => ({ name, createdAt });
    expect(newestOfNameFirst([r('A', 1), r('B', 5), r('A', 3), r('C', 2), r('A', 2)])).toEqual([
      r('A', 3),
      r('B', 5),
      r('A', 2),
      r('C', 2),
      r('A', 1),
    ]);
  });

  it('quick match fills the fullest open room, else creates one', async () => {
    const a = await player('A');
    const created = await a.ok('POST', '/api/rooms/quick', { mode: 'race' });
    expect(created.created).toBe(true);
    const b = await player('B');
    const joined = await b.ok('POST', '/api/rooms/quick', { mode: 'race' });
    expect(joined.created).toBe(false);
    expect(joined.room.id).toBe(created.room.id);
    const c = await player('C');
    expect((await c.ok('POST', '/api/rooms/quick', { mode: 'stunt' })).created).toBe(true);
  });

  it('keeps rooms to one build: a different build cannot join', async () => {
    const h = await player('HOST', { buildHash: 'aaaaaaaa' });
    const { room } = await h.ok('POST', '/api/rooms', {});
    const g = await player('G', { buildHash: 'bbbbbbbb' });
    expect((await g.call('POST', `/api/rooms/${room.id}/join`)).body.error).toBe('build_mismatch');
  });

  it('rate-limits room creation per player', async () => {
    const h = await player('HOST');
    const codes: number[] = [];
    for (let i = 0; i < 8; i++) codes.push((await h.call('POST', '/api/rooms', {})).status);
    expect(codes.slice(0, 6).every((c) => c === 201)).toBe(true);
    const r = await h.call('POST', '/api/rooms', {});
    expect(r.status).toBe(429);
    expect(r.headers.get('retry-after')).toBeTruthy();
  });

  it('rejects garbage bodies and unknown routes', async () => {
    const h = await player('HOST');
    const res = await inProcess(ctx)(
      new Request('http://test/api/rooms', {
        method: 'POST',
        headers: {
          authorization: `Bearer ${h.token}`,
          'content-type': 'application/json',
          [PROTOCOL_HEADER]: String(PROTOCOL_VERSION),
        },
        body: '{nope',
      }),
    );
    expect(res.status).toBe(400);
    expect((await h.call('GET', '/api/nothing')).status).toBe(404);
    expect((await h.call('GET', '/api/rooms/../../etc')).status).toBe(404);
  });

  it('accepts the rewritten /api/rooms?_id=&_action= form', async () => {
    const h = await player('HOST');
    const { room } = await h.ok('POST', '/api/rooms', {});
    expect((await h.ok('POST', `/api/rooms?_id=${room.id}&_action=heartbeat`)).ok).toBe(true);
    expect((await h.ok('GET', `/api/rooms?_id=${room.id}`)).room.id).toBe(room.id);
  });
});

describe('signalling', () => {
  it('delivers offer / answer / ICE between room members only', async () => {
    const h = await player('HOST');
    const g = await player('GUEST');
    const x = await player('OUTSIDER');
    const { room } = await h.ok('POST', '/api/rooms', {});
    await g.ok('POST', `/api/rooms/${room.id}/join`);
    await g.ok('POST', '/api/signal', { roomId: room.id, to: h.playerId, kind: 'offer', data: 'v=0 sdp' });
    await g.ok('POST', '/api/signal', {
      roomId: room.id,
      to: h.playerId,
      kind: 'ice',
      data: '{"candidate":"x"}',
    });
    const got = await h.ok('GET', `/api/signal?roomId=${room.id}`);
    expect(got.messages.map((m: any) => [m.kind, m.from, m.fromSeat])).toEqual([
      ['offer', g.playerId, 1],
      ['ice', g.playerId, 1],
    ]);
    expect((await h.ok('GET', `/api/signal?roomId=${room.id}`)).messages).toEqual([]);
    expect(
      (await x.call('POST', '/api/signal', { roomId: room.id, to: h.playerId, kind: 'offer', data: 'x' }))
        .status,
    ).toBe(403);
    expect((await x.call('GET', `/api/signal?roomId=${room.id}`)).status).toBe(403);
    expect(
      (await g.call('POST', '/api/signal', { roomId: room.id, to: h.playerId, kind: 'chat', data: 'hi' }))
        .body.error,
    ).toBe('bad_kind');
    expect(
      (
        await g.call('POST', '/api/signal', {
          roomId: room.id,
          to: h.playerId,
          kind: 'ice',
          data: 'x'.repeat(3000),
        })
      ).body.error,
    ).toBe('data_too_large');
  });

  it('long-polls until the wait runs out', async () => {
    const h = await player('HOST');
    const { room } = await h.ok('POST', '/api/rooms', {});
    const t0 = clock.t;
    expect((await h.ok('GET', `/api/signal?roomId=${room.id}&wait=60000`)).messages).toEqual([]);
    expect(clock.t - t0).toBe(ctx.config.signalMaxWaitMs); // capped
  });
});

describe('TURN credentials', () => {
  it('explains the missing configuration and offers STUN only', async () => {
    const h = await player('HOST');
    const r = await h.call('POST', '/api/turn');
    expect(r.status).toBe(503);
    expect(r.body.error).toBe('turn_not_configured');
    expect(r.body.message).toContain('CLOUDFLARE_TURN_KEY_ID');
    expect(r.body.iceServers[0].urls[0]).toMatch(/^stun:/);
  });

  it('mints short-lived credentials through the Cloudflare API', async () => {
    const calls: { url: string; init: RequestInit }[] = [];
    const fake: typeof fetch = async (url, init) => {
      calls.push({ url: urlOf(url), init: init! });
      return new Response(
        JSON.stringify({
          iceServers: [
            { urls: ['stun:stun.cloudflare.com:3478', 'stun:stun.cloudflare.com:53'] },
            {
              urls: [
                'turn:turn.cloudflare.com:3478?transport=udp',
                'turn:turn.cloudflare.com:53?transport=udp',
                'turns:turn.cloudflare.com:443?transport=tcp',
              ],
              username: 'u',
              credential: 'c',
            },
          ],
        }),
        { status: 201 },
      );
    };
    setup({ CLOUDFLARE_TURN_KEY_ID: 'key123', CLOUDFLARE_TURN_KEY_API_TOKEN: 'secret' }, fake);
    const h = await player('HOST');
    const r = await h.ok('POST', '/api/turn');
    expect(calls[0].url).toBe(
      'https://rtc.live.cloudflare.com/v1/turn/keys/key123/credentials/generate-ice-servers',
    );
    expect((calls[0].init.headers as Record<string, string>).Authorization).toBe('Bearer secret');
    expect(JSON.parse(calls[0].init.body as string)).toEqual({ ttl: ctx.config.turnTtlSec });
    expect(r.iceServers).toEqual([
      { urls: ['stun:stun.cloudflare.com:3478'] },
      {
        urls: ['turn:turn.cloudflare.com:3478?transport=udp', 'turns:turn.cloudflare.com:443?transport=tcp'],
        username: 'u',
        credential: 'c',
      },
    ]);
    expect(JSON.stringify(r)).not.toContain('secret');
    expect((await h.ok('GET', '/api/health')).turnConfigured).toBe(true);
  });

  it('needs a session', async () => {
    const anon = new Player('X', 'http://test', inProcess(ctx), '9.9.9.9');
    expect((await anon.call('POST', '/api/turn')).status).toBe(401);
  });

  it('limits credentials per IP and for the whole lobby (online play is public: new sessions cost nothing)', async () => {
    const fake: typeof fetch = async () =>
      new Response(
        JSON.stringify({ iceServers: [{ urls: ['turn:t:3478'], username: 'u', credential: 'c' }] }),
      );
    setup({ CLOUDFLARE_TURN_KEY_ID: 'k', CLOUDFLARE_TURN_KEY_API_TOKEN: 't' }, fake);
    ctx.config.limits = {
      ...ctx.config.limits,
      turn: [100, 60],
      turnIp: [3, 600],
      turnAll: [5, 3600],
      session: [100, 60],
    };
    const sameIp = await Promise.all(
      [0, 1, 2, 3].map((i) => new Player(`P${i}`, 'http://test', inProcess(ctx), '7.7.7.7').login()),
    );
    const got = [];
    for (const p of sameIp) got.push((await p.call('POST', '/api/turn')).status);
    expect(got).toEqual([200, 200, 200, 429]);
    const others = await Promise.all(
      [1, 2, 3].map((i) => new Player(`Q${i}`, 'http://test', inProcess(ctx), `7.7.8.${i}`).login()),
    );
    const more = [];
    for (const p of others) more.push((await p.call('POST', '/api/turn')).status);
    expect(more).toEqual([200, 200, 429]); // the lobby's cap: 5 an hour here
  });
});

describe('health', () => {
  it('reports store kind and TURN configuration', async () => {
    const h = await player('HOST');
    expect(await h.ok('GET', '/api/health')).toMatchObject({
      ok: true,
      onlinePublic: true,
      invitesRequired: false,
      store: 'memory',
      turnConfigured: false,
      protocolVersion: PROTOCOL_VERSION,
    });
  });
});

describe('protocol version', () => {
  it('turns a page of another protocol version away from the rooms and the signalling: reload', async () => {
    const h = await player('HOST');
    const r = await h.call('POST', '/api/rooms', { name: 'OLD', settings: {} });
    expect(r.status).toBe(201);
    h.protocol = PROTOCOL_VERSION - 1;
    for (const [method, path] of [
      ['GET', '/api/rooms'],
      ['GET', `/api/rooms/${r.body.room.id}`],
      ['GET', '/api/signal?roomId=x'],
    ] as const) {
      const old = await h.call(method, path);
      expect(old.status).toBe(426);
      expect(old.body.error).toBe('outdated_client');
    }
    h.protocol = PROTOCOL_VERSION;
    expect((await h.call('GET', '/api/rooms')).status).toBe(200);
  });
});

describe('Upstash REST store', () => {
  it('speaks the REST protocol: commands, pipelines and Lua for atomic ops', async () => {
    const seen: { url: string; body: unknown }[] = [];
    const fake: typeof fetch = async (url, init) => {
      const body = JSON.parse(init!.body as string);
      seen.push({ url: urlOf(url), body });
      if (urlOf(url).endsWith('/pipeline'))
        return new Response(JSON.stringify((body as unknown[]).map(() => ({ result: 'OK' }))));
      const cmd = (body as string[])[0];
      const result =
        cmd === 'GET'
          ? 'v'
          : cmd === 'EVAL'
            ? 1
            : cmd === 'LPOP'
              ? ['a', 'b']
              : cmd === 'PING'
                ? 'PONG'
                : 'OK';
      return new Response(JSON.stringify({ result }));
    };
    const s = new UpstashStore('https://example.upstash.io/', 'tok', fake);
    expect(await s.ping()).toBe(true);
    expect(await s.get('k')).toBe('v');
    expect(await s.cas('k', null, 'x', 60)).toBe(true);
    expect(await s.incr('rl', 61)).toBe(1);
    expect(await s.drain('q', 10)).toEqual(['a', 'b']);
    await s.push('q', ['m'], 120, 256);
    await s.batch([
      { op: 'zadd', key: 'z', score: 5, member: 'r' },
      { op: 'expire', key: 'k', ttlSec: 9 },
    ]);
    expect(seen[0]).toEqual({ url: 'https://example.upstash.io', body: ['PING'] });
    expect((seen[2].body as string[]).slice(0, 4)).toEqual([
      'EVAL',
      expect.stringContaining("redis.call('GET'"),
      '1',
      'k',
    ]);
    expect(seen[5]).toEqual({
      url: 'https://example.upstash.io/pipeline',
      body: [
        ['RPUSH', 'q', 'm'],
        ['LTRIM', 'q', '-256', '-1'],
        ['EXPIRE', 'q', '120'],
      ],
    });
    expect(seen[6].body).toEqual([
      ['ZADD', 'z', '5', 'r'],
      ['EXPIRE', 'k', '9'],
    ]);
  });

  it('is chosen automatically when the env vars are set', async () => {
    const c1 = makeContext({
      env: { UPSTASH_REDIS_REST_URL: 'https://x.upstash.io', UPSTASH_REDIS_REST_TOKEN: 't' },
    });
    expect(c1.store.kind).toBe('upstash');
    const c2 = makeContext({ env: { KV_REST_API_URL: 'https://x.upstash.io', KV_REST_API_TOKEN: 't' } });
    expect(c2.store.kind).toBe('upstash');
    expect(makeContext({ env: {} }).store.kind).toBe('memory');
  });
});

describe('input validation', () => {
  it('rejects inherited property names as a mode (settings and browse filter)', () => {
    for (const m of ['toString', '__proto__', 'constructor', 'hasOwnProperty']) {
      expect(() => mergeSettings(DEFAULT_SETTINGS, { mode: m }), m).toThrow(HttpError);
      expect(() => parseListFilter(new URLSearchParams({ mode: m })), m).toThrow(HttpError);
    }
    expect(mergeSettings(DEFAULT_SETTINGS, { mode: 'circuit' }).mode).toBe('circuit');
  });
  it('rejects unknown settings keys, including __proto__ from JSON', () => {
    expect(() => mergeSettings(DEFAULT_SETTINGS, JSON.parse('{"__proto__": {"laps": 9}}'))).toThrow(
      HttpError,
    );
    expect(() => mergeSettings(DEFAULT_SETTINGS, { colourScheme: 1 })).toThrow(HttpError);
  });
  it('accepts room codes in ASCII only, before upper-casing', () => {
    expect(normaliseCode(' abc234 ')).toBe('ABC234');
    for (const c of ['ﬀﬀﬀ', 'ABC\u0000EF', 'ＡＢＣ１２３', 'abcd ef', 'ABC12']) {
      expect(() => normaliseCode(c), c).toThrow(HttpError);
    }
  });
});

describe('a browser holds one seat (its identity secret)', () => {
  const secretA = 'a'.repeat(43);
  const secretB = 'b'.repeat(43);
  const hostSecret = 'h'.repeat(43);
  const seatsOf = async (p: Player, id: string) =>
    ((await p.ok('GET', `/api/rooms/${id}`)).room.members as { playerId: string; seat: number }[]).map(
      (m) => `${m.playerId}@${m.seat}`,
    );

  it('the same identity joining twice has one seat; different identities two', async () => {
    const host = await player('HOST', { secret: hostSecret });
    const id = (await host.ok('POST', '/api/rooms', {})).room.id;
    const first = await player('TUNA', { secret: secretA });
    await first.ok('POST', `/api/rooms/${id}/join`, {});
    // the page reloads: a new session from the same browser is the same player and takes its seat back
    const reloaded = await player('TUNA', { secret: secretA });
    expect(reloaded.playerId).toBe(first.playerId);
    await reloaded.ok('POST', `/api/rooms/${id}/join`, {});
    expect(await seatsOf(host, id)).toEqual([`${host.playerId}@0`, `${first.playerId}@1`]);
    // the tab left behind no longer acts for the player
    const stale = await first.call('GET', `/api/rooms/${id}`);
    expect(stale.status).toBe(409);
    expect(stale.body.error).toBe('superseded');
    // another browser is another player and another seat
    const other = await player('EEL', { secret: secretB });
    expect(other.playerId).not.toBe(first.playerId);
    await other.ok('POST', `/api/rooms/${id}/join`, {});
    expect(await seatsOf(host, id)).toHaveLength(3);
  });

  it('a reloading host keeps its seat and the host', async () => {
    const host = await player('HOST', { secret: hostSecret });
    const id = (await host.ok('POST', '/api/rooms', {})).room.id;
    const guest = await player('TUNA', { secret: secretA });
    await guest.ok('POST', `/api/rooms/${id}/join`, {});
    const back = await player('HOST', { secret: hostSecret });
    const room = (await back.ok('POST', `/api/rooms/${id}/join`, {})).room;
    expect(room.hostId).toBe(host.playerId);
    expect(room.members).toHaveLength(2);
  });

  it("a closing page's beacon leaves (token in the body); a superseded tab's beacon cannot", async () => {
    const host = await player('HOST', { secret: hostSecret });
    const id = (await host.ok('POST', '/api/rooms', {})).room.id;
    const first = await player('TUNA', { secret: secretA });
    await first.ok('POST', `/api/rooms/${id}/join`, {});
    const second = await player('TUNA', { secret: secretA });
    await second.ok('POST', `/api/rooms/${id}/join`, {});
    const beacon = (token: string) =>
      inProcess(ctx)(
        new Request(`http://test/api/rooms/${id}/leave`, {
          method: 'POST',
          headers: { 'content-type': 'text/plain', 'x-forwarded-for': '10.9.9.9' },
          body: JSON.stringify({ token }),
        }),
      );
    expect((await beacon(first.token)).status).toBe(409);
    expect(await seatsOf(host, id)).toHaveLength(2);
    expect((await beacon(second.token)).status).toBe(200);
    expect(await seatsOf(host, id)).toEqual([`${host.playerId}@0`]);
  });

  it('a session without a secret still gets a random player id', async () => {
    const a = await player('ANON');
    const b = await player('ANON');
    expect(a.playerId).not.toBe(b.playerId);
    expect(a.playerId).toMatch(/^p[a-z2-9]{11}$/);
  });
});
