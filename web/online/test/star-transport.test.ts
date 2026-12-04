import { afterAll, beforeAll, describe, expect, it, vi } from 'vitest';
import type { LobbyClient } from '../src/lobby-client.js';
import { SignalChannel } from '../src/signalling.js';
import { CHANNEL_INIT, RESTART_CONNECTING_MS, RESTART_MIN_MS, SIGNAL_STEP_MS, StarTransport, type DataChannelLike, type SeatPlayer } from '../src/star-transport.js';
import { iceServers } from '../src/turn.js';
import { FakeDataChannel, FakePeerConnection, fakePeerConnection } from './fake-rtc.js';
import { clientFor, startLobby, type LocalLobby } from './lobby.js';

let lobby: LocalLobby;
beforeAll(async () => {
  // hostLiveMs 0: a host whose signalling stopped counts as gone at once (the lobby's liveness window is the server tests')
  lobby = await startLobby({ hostLiveMs: 0 });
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
  it('hands a link\'s channel to its owner when asked (adoptChannel), and takes its state from it by link id', async () => {
    const clients: LobbyClient[] = [];
    for (let i = 0; i < 2; i++) {
      const c = clientFor(lobby, 300 + i);
      await c.createSession(`ADOPT ${i}`);
      clients.push(c);
    }
    const room = await clients[0].createRoom({ name: 'ADOPT ROOM' });
    await clients[1].joinRoom(room.id);
    const members = (await clients[0].getRoom(room.id)).members;
    const players: SeatPlayer[] = members.map((m) => ({ seat: m.seat, playerId: m.playerId }));
    const ice = await iceServers(clients[0]);
    const adopted: { seat: number; linkId: number; channel: DataChannelLike }[] = [];
    const onMessage = vi.fn();
    const transports = clients.map((c, i) => {
      const seat = members.find((m) => m.playerId === c.playerId)!.seat;
      return new StarTransport({
        signal: new SignalChannel(c, room.id, { waitMs: 500 }),
        selfSeat: seat,
        hostSeat: 0,
        players,
        iceServers: ice.iceServers,
        peerConnection: fakePeerConnection,
        onMessage,
        // the host gives its channel away; the peer keeps its own
        adoptChannel: i === 0 ? (s, channel, linkId) => (adopted.push({ seat: s, linkId, channel }), true) : undefined,
      });
    });
    await transports[1].start();
    await transports[0].start();
    const host = transports[0];
    await until(() => adopted.length === 1 && transports[1].linkState(0) === 'open');
    expect(host.linkState(1)).toBe('connecting');           // its state now comes from the owner
    host.channelState(1, adopted[0].linkId + 1, 'open');     // another link's news: ignored
    expect(host.linkState(1)).toBe('connecting');
    host.channelState(1, adopted[0].linkId, 'open');
    expect(host.linkState(1)).toBe('open');
    expect(host.send(1, new Uint8Array([1]))).toBe(false);  // the owner sends on it, not the transport
    await until(() => {
      adopted[0].channel.send(new TextEncoder().encode('from the owner'));
      return onMessage.mock.calls.length > 0;
    });
    expect(new TextDecoder().decode(onMessage.mock.calls[0][1] as Uint8Array)).toBe('from the owner');
    for (const t of transports) await t.close();
  });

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

  it('moves to the new host when the lobby moves the host term', async () => {
    const n = 5;
    const clients: LobbyClient[] = [];
    for (let i = 0; i < n; i++) {
      const c = clientFor(lobby, 120 + i);
      await c.createSession(`MOVE ${i}`);
      clients.push(c);
    }
    const room = await clients[0].createRoom({ name: 'MOVE ROOM', settings: { mode: 'race', aiFill: true } });
    for (const c of clients.slice(1)) {
      await c.joinRoom(room.id);
      await c.ready(room.id, { ready: true });
    }
    const racing = await clients[0].start(room.id);
    const match = racing.match!;
    const players: SeatPlayer[] = racing.members.map((m) => ({ seat: m.seat, playerId: m.playerId }));
    const terms: { at: number; term: number; hostSeat: number }[] = [];
    const received: { at: number; from: number }[] = [];
    const transports = clients.map((c, i) => {
      const seat = racing.members.find((m) => m.playerId === c.playerId)!.seat;
      return new StarTransport({
        signal: new SignalChannel(c, room.id, { waitMs: 500 }),
        selfSeat: seat,
        hostSeat: match.hostSeat,
        players,
        iceServers: [],
        peerConnection: fakePeerConnection,
        matchId: match.matchId,
        onMessage: (from) => received.push({ at: i, from }),
        onHostTerm: (t) => terms.push({ at: i, term: t.term, hostSeat: t.hostSeat }),
      });
    });
    for (const t of transports.slice(1)) await t.start();
    await transports[0].start();
    await until(() => [1, 2, 3, 4].every((s) => transports[s].linkState(0) === 'open'));

    // the host's tab is gone (no bye); three of the four others report it: the term moves to seat 1
    const gone = transports[0] as unknown as { opts: { signal: SignalChannel } };
    await gone.opts.signal.stop();
    const report = (i: number) =>
      clients[i].reportHostLost(room.id, { matchId: match.matchId, term: 0, hostSeat: 0, humans: [0, 1, 2, 3, 4], next: 10 * i });
    expect(await report(3)).toMatchObject({ term: 0, hostSeat: 0 });
    expect(await report(2)).toMatchObject({ term: 0, hostSeat: 0 });
    expect(await report(1)).toMatchObject({ term: 1, hostSeat: 1, resumeAt: 30 });

    await until(() => terms.length === 4);
    expect(terms.map((t) => t.at).sort()).toEqual([1, 2, 3, 4]);
    for (const t of terms) expect(t).toMatchObject({ term: 1, hostSeat: 1 });
    const newHost = transports[1];
    expect(newHost.isHost).toBe(true);
    expect(newHost.remoteSeats()).toEqual([0, 2, 3, 4]);
    await until(() => [2, 3, 4].every((s) => newHost.linkState(s) === 'open' && transports[s].linkState(1) === 'open'));
    expect(newHost.linkState(0)).toBe('connecting'); // the old host never answers
    for (const s of [2, 3, 4]) {
      expect(transports[s].remoteSeats()).toEqual([1]);
      expect(transports[s].send(0, new Uint8Array([1]))).toBe(false);
      expect(transports[s].send(1, new Uint8Array([s]))).toBe(true);
      expect(newHost.send(s, new Uint8Array([1]))).toBe(true);
    }
    await until(() => received.filter((r) => r.at === 1).length === 3 && received.filter((r) => r.from === 1).length === 3);
    expect(transports.slice(1).flatMap((t) => t.errors)).toEqual([]);
    await Promise.all(transports.slice(1).map((t) => t.close()));
  });
  it("offers a new link when a peer with no working link asks ('restart'), unless the link is younger than RESTART_MIN_MS", async () => {
    const clients: LobbyClient[] = [];
    for (let i = 0; i < 2; i++) {
      const c = clientFor(lobby, 320 + i);
      await c.createSession(`RESTART ${i}`);
      clients.push(c);
    }
    const room = await clients[0].createRoom({ name: 'RESTART ROOM' });
    await clients[1].joinRoom(room.id);
    const members = (await clients[0].getRoom(room.id)).members;
    const players: SeatPlayer[] = members.map((m) => ({ seat: m.seat, playerId: m.playerId }));
    const states: string[] = [];
    const transports = clients.map((c, i) => {
      const seat = members.find((m) => m.playerId === c.playerId)!.seat;
      return new StarTransport({
        signal: new SignalChannel(c, room.id, { waitMs: 500 }),
        selfSeat: seat,
        hostSeat: 0,
        players,
        iceServers: [],
        peerConnection: fakePeerConnection,
        onMessage: () => undefined,
        onLinkState: (s, state, reason) => states.push(`${i}->${s} ${state}${reason ? ` (${reason})` : ''}`),
      });
    });
    await transports[1].start();
    await transports[0].start();
    const [host, peer] = transports;
    await until(() => host.linkState(1) === 'open' && peer.linkState(0) === 'open');
    // a peer whose link is open does not ask (the host's datagrams may only be late)
    peer.askForLink();
    await new Promise((r) => setTimeout(r, 300));
    expect(host.relinks).toBe(0);
    // the peer's link has been connecting for longer than RESTART_CONNECTING_MS (as the peer sees it): it asks, but the host's link is young
    const peerLink = (peer as unknown as { links: Map<number, { madeAt: number; state: string }> }).links.get(0)!;
    peerLink.state = 'connecting';
    peerLink.madeAt -= RESTART_CONNECTING_MS;
    peer.askForLink();
    await new Promise((r) => setTimeout(r, 300));
    expect(host.relinks).toBe(0);
    // an older one is replaced: make the host's link look old, and the peer's last ask too
    const hostLink = (host as unknown as { links: Map<number, { madeAt: number }> }).links.get(1)!;
    hostLink.madeAt -= RESTART_MIN_MS;
    (peer as unknown as { lastLinkAsk: number }).lastLinkAsk -= RESTART_MIN_MS;
    peer.askForLink();
    await until(() => host.relinks === 1);
    expect(states).toContain('0->1 closed (the peer asked for a new link)');
    await until(() => host.linkState(1) === 'open' && peer.linkState(0) === 'open');
    expect(transports.flatMap((t) => t.errors)).toEqual([]);
    await Promise.all(transports.map((t) => t.close()));
  });
  it('a signal whose connection operation never settles does not hold the signals after it', async () => {
    const clients: LobbyClient[] = [];
    for (let i = 0; i < 2; i++) {
      const c = clientFor(lobby, 340 + i);
      await c.createSession(`JAM ${i}`);
      clients.push(c);
    }
    const room = await clients[0].createRoom({ name: 'JAM ROOM' });
    await clients[1].joinRoom(room.id);
    const members = (await clients[0].getRoom(room.id)).members;
    const players: SeatPlayer[] = members.map((m) => ({ seat: m.seat, playerId: m.playerId }));
    const transports = clients.map((c, i) => {
      const seat = members.find((m) => m.playerId === c.playerId)!.seat;
      return new StarTransport({
        signal: new SignalChannel(c, room.id, { waitMs: 300 }),
        selfSeat: seat,
        hostSeat: 0,
        players,
        iceServers: [],
        peerConnection: fakePeerConnection,
        onMessage: () => undefined,
      });
    });
    await transports[1].start();
    await transports[0].start();
    const [host, peer] = transports;
    await until(() => host.linkState(1) === 'open' && peer.linkState(0) === 'open');
    // the peer's connection takes a candidate and never answers (a closed RTCPeerConnection's queued operation)
    const peerLink = (peer as unknown as { links: Map<number, { pc: { addIceCandidate: () => Promise<void> } }> }).links.get(0)!;
    peerLink.pc.addIceCandidate = () => new Promise<void>(() => undefined);
    await clients[0].sendSignal({ roomId: room.id, to: clients[1].playerId!, kind: 'ice', data: JSON.stringify({ candidate: 'x', sdpMid: '0' }) });
    await new Promise((r) => setTimeout(r, 500));
    expect(peer.describe()).toContain('handling ice from 0');
    // the host offers a new link: the peer takes it once the stuck candidate's time is up
    const hostLink = (host as unknown as { links: Map<number, { madeAt: number }> }).links.get(1)!;
    hostLink.madeAt -= RESTART_MIN_MS;
    (host as unknown as { relinkOnRequest(seat: number): void }).relinkOnRequest(1);
    await until(() => host.linkState(1) === 'open' && peer.linkState(0) === 'open', SIGNAL_STEP_MS + 3000);
    expect(peer.errors.some((e) => e.includes(`not done in ${SIGNAL_STEP_MS} ms`))).toBe(true);
    await Promise.all(transports.map((t) => t.close()));
  }, SIGNAL_STEP_MS + 8000);
  it('offers a dead link again: a peer whose connection died gets a new one, and datagrams flow again', async () => {
    const clients: LobbyClient[] = [];
    for (let i = 0; i < 2; i++) {
      const c = clientFor(lobby, 300 + i);
      await c.createSession(`RELINK ${i}`);
      clients.push(c);
    }
    const room = await clients[0].createRoom({ name: 'RELINK ROOM' });
    await clients[1].joinRoom(room.id);
    const members = (await clients[0].getRoom(room.id)).members;
    const players: SeatPlayer[] = members.map((m) => ({ seat: m.seat, playerId: m.playerId }));
    const received: string[] = [];
    const states: string[] = [];
    const transports = clients.map((c, i) => {
      const seat = members.find((m) => m.playerId === c.playerId)!.seat;
      return new StarTransport({
        signal: new SignalChannel(c, room.id, { waitMs: 500 }),
        selfSeat: seat,
        hostSeat: 0,
        players,
        iceServers: [],
        peerConnection: fakePeerConnection,
        onMessage: (_from, bytes) => received.push(`${i}:${new TextDecoder().decode(bytes)}`),
        onLinkState: (s, state, reason) => states.push(`${i}->${s} ${state}${reason ? ` (${reason})` : ''}`),
      });
    });
    await transports[1].start();
    await transports[0].start();
    const [host, peer] = transports;
    await until(() => host.linkState(1) === 'open' && peer.linkState(0) === 'open');
    // the peer's connection dies (no bye: a crashed renderer, an ICE failure)
    const peerLink = (peer as unknown as { links: Map<number, { pc: FakePeerConnection }> }).links.get(0)!;
    peerLink.pc.close();
    await until(() => host.linkState(1) === 'closed');
    expect(states).toContain('0->1 closed (data channel closed)');
    await until(() => host.linkState(1) === 'open' && peer.linkState(0) === 'open', 8000);
    expect(host.relinks).toBe(1);
    expect(host.send(1, new TextEncoder().encode('again'))).toBe(true);
    expect(peer.send(0, new TextEncoder().encode('back'))).toBe(true);
    await until(() => received.includes('1:again') && received.includes('0:back'));
    // a close on purpose is no loss: no new offer after the end
    await Promise.all(transports.map((t) => t.close()));
    await new Promise((r) => setTimeout(r, 1500));
    expect(host.relinks).toBe(1);
  }, 20000);
});
