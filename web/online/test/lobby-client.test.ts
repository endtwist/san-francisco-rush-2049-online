import { afterAll, beforeAll, describe, expect, it } from 'vitest';
import { LobbyClient, LobbyError, NETWORK_ERROR } from '../src/lobby-client.js';
import { clientFor, startLobby, type LocalLobby } from './lobby.js';
import { statusOf } from '../src/screens-host.js';

let lobby: LocalLobby;
beforeAll(async () => {
  lobby = await startLobby();
});
afterAll(() => lobby.close());

describe('LobbyClient', () => {
  it('covers a room from creation to rematch', async () => {
    const host = clientFor(lobby, 1);
    const guest = clientFor(lobby, 2);
    expect((await host.health()).ok).toBe(true);
    await host.createSession('ALPHA');
    await guest.createSession('BRAVO');
    expect((await host.rename('ALPHA TWO')).name).toBe('ALPHA TWO');
    expect((await host.getSession()).roomId).toBeNull();

    const room = await host.createRoom({
      name: 'TEST ROOM',
      settings: { mode: 'battle', teams: true, points: 9, minutes: 4 },
    });
    expect(room.settings).toMatchObject({
      mode: 'battle',
      teams: true,
      points: 9,
      minutes: 4,
      aiFill: false,
    });
    expect((await guest.listRooms({ mode: 'battle' })).map((r) => r.id)).toContain(room.id);
    expect(await guest.listRooms({ mode: 'stunt' })).toEqual([]);

    const joined = await guest.joinRoom(room.id);
    expect(joined.members.map((m) => m.name)).toEqual(['ALPHA TWO', 'BRAVO']);
    // a settings change resets the ready flags, so it comes first
    await host.settings(room.id, { minutes: 5 });
    await guest.ready(room.id, { ready: true, car: 7, colour: 3 });
    const started = await host.start(room.id);
    expect(started.phase).toBe('racing');
    const m1 = await host.getMatch(room.id);
    const m2 = await guest.getMatch(room.id);
    expect(m1).toEqual(m2);
    expect(m1.match!.seats[1]).toMatchObject({ kind: 'human', name: 'BRAVO', car: 7, colour: 3 });
    expect(await guest.heartbeat(room.id)).toEqual({ ok: true });
    await host.finish(room.id);
    await host.rematch(room.id);
    const again = await guest.rematch(room.id);
    expect(again.raceNo).toBe(2);
    await host.transferHost(room.id, guest.playerId!);
    await guest.kick(room.id, host.playerId!);
    await expect(host.joinRoom(room.id)).rejects.toMatchObject({ code: 'kicked', status: 403 });
    expect(await guest.leave(room.id)).toEqual({ closed: true });
  });

  it('joins by code and quick match', async () => {
    const a = clientFor(lobby, 3);
    const b = clientFor(lobby, 4);
    await a.createSession('CHARLIE');
    await b.createSession('DELTA');
    const priv = await a.createRoom({ visibility: 'private' });
    await expect(b.joinRoom(priv.id)).rejects.toMatchObject({ code: 'private_room' });
    expect((await b.joinByCode(priv.code.toLowerCase())).id).toBe(priv.id);
    await b.leave(priv.id);
    const q = await b.quickMatch({ mode: 'stunt' });
    expect(q.created).toBe(true);
    expect(q.room.settings.mode).toBe('stunt');
    expect((await b.getRoom(q.room.id)).id).toBe(q.room.id);
  });

  it('sends and long-polls signals', async () => {
    const a = clientFor(lobby, 5);
    const b = clientFor(lobby, 6);
    await a.createSession('ECHO');
    await b.createSession('FOXTROT');
    const room = await a.createRoom({});
    await b.joinRoom(room.id);
    const waiting = b.pollSignals(room.id, 2000);
    await a.sendSignal({ roomId: room.id, to: b.playerId!, kind: 'offer', data: 'sdp' });
    const msgs = await waiting;
    expect(msgs).toHaveLength(1);
    expect(msgs[0]).toMatchObject({ from: a.playerId, fromSeat: 0, kind: 'offer', data: 'sdp' });
  });

  it('needs no invite for a session: online play is public', async () => {
    const outsider = clientFor(lobby, 8, false);
    await outsider.createSession('HOTEL');
    expect(outsider.playerId).toBeTruthy();
    const room = await outsider.createRoom({});
    expect(room.members).toHaveLength(1);
    expect(await outsider.health()).toMatchObject({ ok: true, onlinePublic: true, invitesRequired: false });
  });

  it('turns error bodies and dead servers into LobbyError', async () => {
    const c = clientFor(lobby, 7);
    await expect(c.getSession()).rejects.toMatchObject({ status: 401, code: 'unauthorized' });
    await c.createSession('GOLF');
    const err = await c.turn().catch((e: unknown) => e);
    expect(err).toBeInstanceOf(LobbyError);
    expect((err as LobbyError).code).toBe('turn_not_configured');
    expect((err as LobbyError).body.iceServers).toBeTruthy();
    const dead = new LobbyClient('http://127.0.0.1:9', {
      fetch: () => Promise.reject(new Error('ECONNREFUSED')),
    });
    await expect(dead.health()).rejects.toMatchObject({ status: 0, code: NETWORK_ERROR });
  });
});
