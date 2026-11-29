import { afterAll, beforeAll, describe, expect, it } from 'vitest';
import type { LobbyClient } from '../src/lobby-client.js';
import { SignalChannel } from '../src/signalling.js';
import { CHANNEL_INIT, StarTransport, type SeatPlayer } from '../src/star-transport.js';
import { iceServers } from '../src/turn.js';
import { FakeDataChannel, FakePeerConnection, fakePeerConnection } from './fake-rtc.js';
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

describe('StarTransport over the lobby signalling', () => {
  it('connects the host to 4 peers and carries datagrams both ways', async () => {
    const n = 5;
    const clients: LobbyClient[] = [];
    for (let i = 0; i < n; i++) {
      const c = clientFor(lobby, 100 + i);
      await c.createSession(`STAR ${i}`);
      clients.push(c);
    }
    const room = await clients[0].createRoom({ name: 'STAR ROOM' });
    for (const c of clients.slice(1)) await c.joinRoom(room.id);
    const members = (await clients[0].getRoom(room.id)).members;
    const players: SeatPlayer[] = members.map((m) => ({ seat: m.seat, playerId: m.playerId }));
    const ice = await iceServers(clients[0]);

    const received: { at: number; from: number; text: string }[] = [];
    const transports = clients.map((c, i) => {
      const seat = members.find((m) => m.playerId === c.playerId)!.seat;
      return new StarTransport({
        signal: new SignalChannel(c, room.id, { waitMs: 500 }),
        selfSeat: seat,
        hostSeat: 0,
        players,
        iceServers: ice.iceServers,
        peerConnection: fakePeerConnection,
        onMessage: (from, bytes) => received.push({ at: i, from, text: new TextDecoder().decode(bytes) }),
      });
    });
    for (const t of transports.slice(1)) await t.start();
    await transports[0].start();
    const host = transports[0];
    expect(host.remoteSeats()).toEqual([1, 2, 3, 4]);
    await until(() =>
      [1, 2, 3, 4].every((s) => host.linkState(s) === 'open' && transports[s].linkState(0) === 'open'),
    );

    for (const s of [1, 2, 3, 4]) {
      expect(host.send(s, new TextEncoder().encode(`to ${s}`))).toBe(true);
      expect(transports[s].send(0, new TextEncoder().encode(`from ${s}`))).toBe(true);
      expect(transports[s].send(1 + (s % 4), new Uint8Array([1]))).toBe(false); // peers only talk to the host
    }
    await until(() => received.length === 8);
    expect(
      received
        .filter((r) => r.at === 0)
        .map((r) => `${r.from}:${r.text}`)
        .sort(),
    ).toEqual(['1:from 1', '2:from 2', '3:from 3', '4:from 4']);
    for (const s of [1, 2, 3, 4])
      expect(received.find((r) => r.at === s)).toEqual({ at: s, from: 0, text: `to ${s}` });

    // every channel is the unreliable, unordered "rush" channel
    const pcs = transports.flatMap((t) => [
      ...(t as unknown as { links: Map<number, { pc: FakePeerConnection }> }).links.values(),
    ]);
    for (const l of pcs) {
      const ch = l.pc.channel as FakeDataChannel;
      expect(ch.label).toBe('rush');
      expect(ch.init).toEqual(CHANNEL_INIT);
      expect(l.pc.candidatesFromRemote).toBeGreaterThan(0);
    }
    expect(transports.flatMap((t) => t.errors)).toEqual([]);

    await Promise.all(transports.map((t) => t.close()));
    expect(host.linkState(1)).toBe('closed');
  });
});
