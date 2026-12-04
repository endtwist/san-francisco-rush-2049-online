/**
 * The lobby as the host arbiter of a running match (POST /api/rooms/:id/host-lost, lib/protocol/host-term.ts) over
 * HTTP: reports from a majority of the other humans move the term to the first reporter after the old host in the
 * migration order, the room's host follows, and every member's signal mailbox gets the new term. (hostLiveMs 0: the host counts
 * as gone; test/host-live.test.ts has the host the lobby still sees.)
 */
import type { Server } from 'node:http';
import { afterAll, beforeAll, describe, expect, it } from 'vitest';
import { startDevServer } from '../dev/server.js';
import { makeContext } from '../lib/server/context.js';
import { Player, overHttp, testInvite } from './helpers/client.js';

let server: Server;
let P: Player[] = [];

beforeAll(async () => {
  const started = await startDevServer(
    0,
    makeContext({ env: {}, configOverrides: { signalPollMs: 20, hostLiveMs: 0 } }),
  );
  server = started.server;
  const invite = await testInvite(started.ctx, 'host-lost');
  P = await Promise.all(
    ['ALPHA', 'BRAVO', 'CHARLIE', 'DELTA', 'ECHO'].map((n, i) =>
      new Player(n, started.url, overHttp(), `198.51.100.${40 + i}`).login({}, invite),
    ),
  );
});

afterAll(() => new Promise<void>((r) => server.close(() => r())));

describe('host lost during a race', () => {
  it('a majority of reports moves the term; stale reports get the current term', async () => {
    const [host, ...rest] = P;
    const { room } = await host.ok('POST', '/api/rooms', {
      name: 'TERM',
      settings: { mode: 'race', track: 1, laps: 1, maxSeats: 8, aiFill: true },
    });
    const id = room.id;
    for (const p of rest) await p.ok('POST', `/api/rooms/${id}/join`);
    for (const p of rest) await p.ok('POST', `/api/rooms/${id}/ready`, { ready: true });
    const { room: racing } = await host.ok('POST', `/api/rooms/${id}/start`);
    const matchId = racing.match.matchId;
    const humans = [0, 1, 2, 3, 4];
    expect((await rest[0].ok('GET', `/api/rooms/${id}/match`)).hostTerm).toEqual({
      matchId,
      term: 0,
      hostSeat: 0,
      resumeAt: 0,
    });

    const report = (p: Player, term = 0, hostSeat = 0) =>
      p.ok('POST', `/api/rooms/${id}/host-lost`, { matchId, term, hostSeat, humans, next: 100 });
    // 4 others: the quorum is 3. Seats 4 and 2 report first: not yet
    expect(await report(rest[3])).toEqual({ matchId, term: 0, hostSeat: 0, resumeAt: 0 });
    expect(await report(rest[1])).toEqual({ matchId, term: 0, hostSeat: 0, resumeAt: 0 });
    // the host cannot vote itself out, and a report on another term counts for nothing
    expect(await report(host)).toEqual({ matchId, term: 0, hostSeat: 0, resumeAt: 0 });
    expect(await report(rest[2], 3)).toEqual({ matchId, term: 0, hostSeat: 0, resumeAt: 0 });
    // seat 3 makes it three: the first reporter after seat 0 in the order (seat 1 never reported) is seat 2
    expect(await report(rest[2])).toEqual({ matchId, term: 1, hostSeat: 2, resumeAt: 100 });
    // a late report against the old host learns the new term
    expect(await report(rest[0])).toEqual({ matchId, term: 1, hostSeat: 2, resumeAt: 100 });

    const { room: after } = await host.ok('GET', `/api/rooms/${id}`);
    expect(after.hostId).toBe(rest[1].playerId);
    for (const p of P) {
      const { messages } = await p.ok('GET', `/api/signal?roomId=${id}&wait=500`);
      const hostMsgs = messages.filter((m: any) => m.kind === 'host');
      expect(hostMsgs).toHaveLength(1);
      expect(hostMsgs[0].from).toBe('lobby');
      expect(JSON.parse(hostMsgs[0].data)).toEqual({ matchId, term: 1, hostSeat: 2, from: 0, resumeAt: 100 });
    }
    // a member cannot send the lobby's own kind
    const forged = await rest[0].call('POST', '/api/signal', {
      roomId: id,
      to: host.playerId,
      kind: 'host',
      data: '{}',
    });
    expect(forged.status).toBe(400);
    // the new host finishes the race; the term is gone with it
    await rest[1].ok('POST', `/api/rooms/${id}/finish`);
    expect((await host.ok('GET', `/api/rooms/${id}/match`)).hostTerm).toBe(null);
    const late = await rest[0].call('POST', `/api/rooms/${id}/host-lost`, {
      matchId,
      term: 1,
      hostSeat: 2,
      humans,
    });
    expect(late.status).toBe(409);
  });
});
