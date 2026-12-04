/**
 * The host-lost arbiter and a host the lobby still sees (lib/protocol/host-term.ts, lib/server/rooms.ts reportHostLost): a peer's
 * silent link is not proof that the host is gone. While the host's page touches the lobby (a signal poll, a room read), reports need
 * every other human (two at least), and the answer says hostLive. A host that went quiet at the lobby too is reported as before.
 * A racing match's seats stay room members while the match runs, so a deposed host can still learn its term.
 */
import { beforeEach, describe, expect, it } from 'vitest';
import { makeContext, type Ctx } from '../lib/server/context.js';
import { MemoryStore } from '../lib/server/memory-store.js';
import { Player, inProcess, testInvite } from './helpers/client.js';

let clock: { t: number };
let ctx: Ctx;
let n = 0;
let invite: Promise<string> | null = null;

beforeEach(() => {
  clock = { t: 1_800_000_000_000 };
  const now = () => clock.t;
  ctx = makeContext({
    env: {},
    now,
    store: new MemoryStore(now),
    sleep: async (ms) => {
      clock.t += ms;
    },
    configOverrides: { listCacheMs: 0 },
  });
  invite = null;
});

const player = async (name: string) =>
  new Player(name, 'http://test', inProcess(ctx), `10.1.0.${++n}`).login(
    {},
    await (invite ??= testInvite(ctx)),
  );

/** A room of `count` players, racing; seat i is players[i]. */
async function racingRoom(count: number) {
  const ps: Player[] = [];
  for (let i = 0; i < count; i++) ps.push(await player(`P${i}`));
  const { room } = await ps[0].ok('POST', '/api/rooms', {
    name: 'LIVE',
    settings: { mode: 'race', track: 1, laps: 1, maxSeats: 8, aiFill: true },
  });
  for (const p of ps.slice(1)) {
    await p.ok('POST', `/api/rooms/${room.id}/join`);
    await p.ok('POST', `/api/rooms/${room.id}/ready`, { ready: true });
  }
  const { room: racing } = await ps[0].ok('POST', `/api/rooms/${room.id}/start`);
  const humans = ps.map((_, i) => i);
  const report = (p: Player, term = 0, hostSeat = 0) =>
    p.ok('POST', `/api/rooms/${room.id}/host-lost`, {
      matchId: racing.match.matchId,
      term,
      hostSeat,
      humans,
      next: 50,
    });
  const poll = (p: Player) => p.ok('GET', `/api/signal?roomId=${room.id}&wait=0`);
  return { ps, id: room.id as string, matchId: racing.match.matchId as string, report, poll };
}

describe('a host the lobby still sees', () => {
  it('two players: a peer that lost its link does not depose a live host; a host gone quiet is deposed', async () => {
    const { ps, id, matchId, report, poll } = await racingRoom(2);
    const [host, peer] = ps;
    clock.t += 3000;
    await poll(host); // the host's page polls its signals: the lobby sees it
    clock.t += 1000;
    for (let i = 0; i < 5; i++) {
      expect(await report(peer)).toEqual({ matchId, term: 0, hostSeat: 0, resumeAt: 0, hostLive: true });
      clock.t += 1200;
      await poll(host);
    }
    // the host's page goes quiet (a closed or frozen tab): reports move the term once hostLiveMs has passed
    clock.t += 3000;
    expect(await report(peer)).toEqual({ matchId, term: 0, hostSeat: 0, resumeAt: 0, hostLive: true });
    clock.t += 1500;
    expect(await report(peer)).toEqual({ matchId, term: 1, hostSeat: 1, resumeAt: 50 });
    // the old host is still a member of the racing room and learns the term from its mailbox and from the match
    const { messages } = await poll(host);
    const term = messages.filter((m: any) => m.kind === 'host').map((m: any) => JSON.parse(m.data));
    expect(term).toEqual([{ matchId, term: 1, hostSeat: 1, from: 0, resumeAt: 50 }]);
    expect((await host.ok('GET', `/api/rooms/${id}/match`)).hostTerm).toEqual({
      matchId,
      term: 1,
      hostSeat: 1,
      resumeAt: 50,
    });
  });

  it('three players: one report against a live host is not enough, every other human is', async () => {
    const { ps, matchId, report, poll } = await racingRoom(3);
    const [host, a, b] = ps;
    await poll(host);
    expect(await report(b)).toEqual({ matchId, term: 0, hostSeat: 0, resumeAt: 0, hostLive: true });
    await poll(host);
    // both other humans have lost it while it still talks to the lobby: the host is the common factor
    expect(await report(a)).toEqual({ matchId, term: 1, hostSeat: 1, resumeAt: 50 });
  });

  it("a racing match's seats stay members while their presence lapses, and leave once the race is over", async () => {
    const { ps, id, matchId, report, poll } = await racingRoom(2);
    const [host, peer] = ps;
    // the host's page is starved for longer than the presence TTL; the peer keeps polling
    for (let s = 0; s < 60; s += 2) {
      clock.t += 2000;
      await poll(peer);
    }
    const { room } = await peer.ok('GET', `/api/rooms/${id}`);
    expect(room.members.map((m: any) => m.playerId)).toContain(host.playerId);
    expect(await report(peer)).toEqual({ matchId, term: 1, hostSeat: 1, resumeAt: 50 });
    // back: its signal poll and its match read still work, and they say the term moved
    expect((await poll(host)).messages.some((m: any) => m.kind === 'host')).toBe(true);
    expect((await host.ok('GET', `/api/rooms/${id}/match`)).hostTerm.hostSeat).toBe(1);
    // the new host finishes; with the race over, a member whose presence lapsed leaves as before
    await peer.ok('POST', `/api/rooms/${id}/finish`);
    for (let s = 0; s < 60; s += 2) {
      clock.t += 2000;
      await poll(peer);
    }
    const { room: after } = await peer.ok('GET', `/api/rooms/${id}`);
    expect(after.members.map((m: any) => m.playerId)).toEqual([peer.playerId]);
  });
});
