/**
 * A spectator's link (watch-link.ts) to the timeline host's StarTransport, through the local lobby's signalling and the fake WebRTC: the
 * host answers a room member's watch offer for its match as a spectator link (id SPECTATOR_LINK_BASE and up, the reliable "watch" channel),
 * ignores one for another match, and when the star moves to another host the spectator offers that one.
 */
import { afterAll, beforeAll, describe, expect, it } from 'vitest';
import type { LobbyClient } from '../src/lobby-client.js';
import { SignalChannel } from '../src/signalling.js';
import { StarTransport, WATCH_CHANNEL_LABEL, type SeatPlayer } from '../src/star-transport.js';
import { WatchLink } from '../src/watch-link.js';
import { SPECTATOR_LINK_BASE, isSpectatorLink } from '../../../online/lib/protocol/spectate.js';
import { FakePeerConnection, fakePeerConnection } from './fake-rtc.js';
import { clientFor, startLobby, type LocalLobby } from './lobby.js';

let lobby: LocalLobby;
beforeAll(async () => {
  lobby = await startLobby();
});
afterAll(() => lobby.close());

async function until(cond: () => boolean, ms = 5000) {
  const end = Date.now() + ms;
  while (!cond()) {
    if (Date.now() > end) throw new Error('timed out');
    await new Promise((r) => setTimeout(r, 10));
  }
}

async function roomOf(n: number, base: number) {
  const clients: LobbyClient[] = [];
  for (let i = 0; i < n; i++) {
    const c = clientFor(lobby, base + i);
    await c.createSession(`WATCH ${base + i}`);
    clients.push(c);
  }
  const room = await clients[0].createRoom({ name: `WATCH ROOM ${base}` });
  for (const c of clients.slice(1)) await c.joinRoom(room.id);
  const members = (await clients[0].getRoom(room.id)).members;
  return { clients, room, members };
}

describe('a spectator link to the timeline host', () => {
  it('is answered as a spectator link, carries both ways, and follows the star to a new host', async () => {
    const { clients, room, members } = await roomOf(3, 500);
    const seatOf = (c: LobbyClient) => members.find((m) => m.playerId === c.playerId)!.seat;
    // the match: clients 0 and 1 race; client 2 joined during the race and watches
    const players: SeatPlayer[] = clients.slice(0, 2).map((c) => ({ seat: seatOf(c), playerId: c.playerId! }));
    const hostSeat = seatOf(clients[0]);
    const atHost: { from: number; text: string }[][] = [[], []];
    const linkStates: string[] = [];
    const transports = clients.slice(0, 2).map(
      (c, i) =>
        new StarTransport({
          signal: new SignalChannel(c, room.id, { waitMs: 300 }),
          selfSeat: seatOf(c),
          hostSeat,
          players,
          iceServers: [],
          matchId: 'match-1',
          peerConnection: fakePeerConnection,
          onMessage: (from, bytes) => atHost[i].push({ from, text: new TextDecoder().decode(bytes) }),
          onLinkState: (s, state) => isSpectatorLink(s) && linkStates.push(`${i}:${s - SPECTATOR_LINK_BASE}:${state}`),
        }),
    );
    for (const t of transports) await t.start();
    await until(() => transports[0].linkState(seatOf(clients[1])) === 'open');

    const got: string[] = [];
    let opens = 0;
    const watch = new WatchLink({
      signal: new SignalChannel(clients[2], room.id, { waitMs: 300 }),
      matchId: 'match-1',
      hostPlayerId: clients[0].playerId!,
      iceServers: [],
      peerConnection: fakePeerConnection,
      onOpen: () => opens++,
      onMessage: (bytes) => got.push(new TextDecoder().decode(bytes)),
    });
    watch.start();
    await until(() => opens === 1 && transports[0].watcherLinks().length === 1);
    const link = transports[0].watcherLinks()[0];
    expect(isSpectatorLink(link)).toBe(true);
    expect(transports[0].remoteSeats()).toEqual([seatOf(clients[1])]);   // a spectator is no seat of the star
    expect(watch.send(new TextEncoder().encode('WATCH'))).toBe(true);
    await until(() => atHost[0].length === 1);
    expect(atHost[0][0]).toEqual({ from: link, text: 'WATCH' });
    expect(transports[0].send(link, new TextEncoder().encode('SNAPSHOT'))).toBe(true);
    await until(() => got.length === 1);
    expect(got).toEqual(['SNAPSHOT']);

    // the host leaves: the star moves to seat 1, the spectator link goes with the others, the spectator offers the new host
    for (const t of transports) t.setHost(seatOf(clients[1]));
    await until(() => linkStates.includes(`0:${link - SPECTATOR_LINK_BASE}:closed`));
    watch.setHost(clients[1].playerId!);
    await until(() => opens === 2 && transports[1].watcherLinks().length === 1);
    const link2 = transports[1].watcherLinks()[0];
    expect(transports[1].send(link2, new TextEncoder().encode('TICKS'))).toBe(true);
    await until(() => got.length === 2);
    expect(got[1]).toBe('TICKS');
    expect(watch.offers).toBe(2);
    await watch.close();
    for (const t of transports) await t.close();
  });

  it('a watch offer for another match is not answered, nor one to a peer that is not the host', async () => {
    const { clients, room, members } = await roomOf(3, 600);
    const seatOf = (c: LobbyClient) => members.find((m) => m.playerId === c.playerId)!.seat;
    const players: SeatPlayer[] = clients.slice(0, 2).map((c) => ({ seat: seatOf(c), playerId: c.playerId! }));
    const transports = clients.slice(0, 2).map(
      (c) =>
        new StarTransport({
          signal: new SignalChannel(c, room.id, { waitMs: 300 }),
          selfSeat: seatOf(c),
          hostSeat: seatOf(clients[0]),
          players,
          iceServers: [],
          matchId: 'match-2',
          peerConnection: fakePeerConnection,
          onMessage: () => undefined,
        }),
    );
    for (const t of transports) await t.start();
    const links = [0, 1].map(
      (i) =>
        new WatchLink({
          signal: new SignalChannel(clients[2], room.id, { waitMs: 300 }),
          matchId: i === 0 ? 'another-match' : 'match-2',
          hostPlayerId: clients[i].playerId!,   // the second one offers the peer, not the host
          iceServers: [],
          peerConnection: fakePeerConnection,
          onOpen: () => undefined,
          onMessage: () => undefined,
        }),
    );
    links[0].start();
    await new Promise((r) => setTimeout(r, 800));
    await links[0].close();
    links[1].start();
    await new Promise((r) => setTimeout(r, 800));
    expect(transports[0].watcherLinks()).toEqual([]);
    expect(transports[1].watcherLinks()).toEqual([]);
    expect(links[1].state).toBe('connecting');
    await links[1].close();
    for (const t of transports) await t.close();
  });

  it('uses the reliable, ordered "watch" channel', async () => {
    const pc = fakePeerConnection({ iceServers: [] }) as FakePeerConnection;
    const link = new WatchLink({
      signal: { send: () => Promise.resolve(), start: () => undefined, stop: () => Promise.resolve() },
      matchId: 'm',
      hostPlayerId: 'p',
      iceServers: [],
      peerConnection: () => pc,
      onOpen: () => undefined,
      onMessage: () => undefined,
    });
    link.start();
    expect(pc.channel?.label).toBe(WATCH_CHANNEL_LABEL);
    expect(pc.channel?.init).toEqual({ ordered: true });
    await link.close();
  });
});
