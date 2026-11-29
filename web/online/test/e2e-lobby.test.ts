/**
 * End to end: N simulated players, each the web host's ONLINE screens host with its own lobby client, against
 * one local lobby. Player 0 creates a room, the others find it in the browser and join, everyone else readies,
 * the host starts. Every player must end up with the same match request.
 */
import { afterEach, describe, expect, it } from 'vitest';
import { LobbyScreensHost, MemoryScreensPort } from '../src/screens-host.js';
import {
  OnlineActionKind,
  OnlineConnection,
  OnlineSeatKind,
  defaultSettings,
  emptyAction,
} from '../src/online-types.js';
import { clientFor, startLobby, type LocalLobby } from './lobby.js';

const POLL_MS = 2500;
let lobby: LocalLobby | null = null;
afterEach(async () => {
  await lobby?.close();
  lobby = null;
});

describe.each([2, 4, 8, 16])('%i players', (n) => {
  it('create, browse, join, ready and start give every player the same match', async () => {
    lobby = await startLobby();
    let clock = 1_000_000;
    const now = () => clock;
    const ports = Array.from({ length: n }, () => new MemoryScreensPort());
    const hosts = ports.map(
      (p, i) => new LobbyScreensHost(clientFor(lobby!, i), p, { pollMs: POLL_MS, now }),
    );
    await Promise.all(hosts.map((h, i) => h.connect(`PLAYER ${i + 1}`)));
    for (const p of ports) expect(p.latest.connection).toBe(OnlineConnection.CONNECTED);
    const pumpAll = () => Promise.all(hosts.map((h) => h.pump()));

    // player 0 creates a public room
    const create = emptyAction(OnlineActionKind.CREATE);
    create.text = `E2E ROOM ${n}`;
    create.settings = { ...defaultSettings(), max_seats: 16, laps: 2 };
    ports[0].post(create);
    await hosts[0].pump();
    const created = ports[0].latest.room;
    expect(created.in_room).toBe(1);
    expect(created.you_are_host).toBe(1);
    expect(created.your_seat).toBe(0);

    // the others browse, find it, join it
    for (let i = 1; i < n; i++) {
      const browse = emptyAction(OnlineActionKind.BROWSE);
      ports[i].post(browse);
    }
    await pumpAll();
    for (let i = 1; i < n; i++) {
      const listed = ports[i].latest.rooms.find((r) => r.name === `E2E ROOM ${n}`);
      expect(listed, `player ${i} sees the room`).toBeTruthy();
      expect(listed!.host_name).toBe('PLAYER 1');
      const join = emptyAction(OnlineActionKind.JOIN);
      join.room_id = listed!.id;
      ports[i].post(join);
    }
    // joins one after another: each takes the next free seat
    for (let i = 1; i < n; i++) await hosts[i].pump();
    for (let i = 1; i < n; i++) expect(ports[i].latest.room.id).toBe(created.id);

    // everyone but the host readies; the host sees it on its next poll
    for (let i = 1; i < n; i++) {
      const ready = emptyAction(OnlineActionKind.READY);
      ready.value = 1;
      ports[i].post(ready);
    }
    await pumpAll();
    clock += POLL_MS;
    await hosts[0].pump();
    const lobbyView = ports[0].latest.room;
    expect(lobbyView.humans).toBe(n);
    for (let s = 1; s < n; s++)
      expect(lobbyView.seats[s]).toMatchObject({ kind: OnlineSeatKind.HUMAN, ready: 1, is_host: 0 });
    expect(lobbyView.seats[n % 16].kind).toBe(n === 16 ? OnlineSeatKind.HUMAN : OnlineSeatKind.AI);

    // the host starts; the others see the match on their next poll
    ports[0].post(emptyAction(OnlineActionKind.START));
    await hosts[0].pump();
    clock += POLL_MS;
    await pumpAll();

    const matches = ports.map((p) => p.latest.match);
    const seatsTaken = new Set<number>();
    for (let i = 0; i < n; i++) {
      const m = matches[i];
      expect(m.valid).toBe(1);
      expect(m.match_id).toBe(matches[0].match_id);
      expect(m.seed).toBe(matches[0].seed);
      expect(m.host_seat).toBe(0);
      expect(m.seat_count).toBe(16);
      expect(m.laps).toBe(2);
      expect(m.seats.map((s) => ({ ...s, is_you: 0 }))).toEqual(
        matches[0].seats.map((s) => ({ ...s, is_you: 0 })),
      );
      expect(m.your_seat).toBe(ports[i].latest.room.your_seat);
      expect(m.seats[m.your_seat]).toMatchObject({ is_you: 1, name: `PLAYER ${i + 1}` });
      expect(m.start_in_ms).toBeGreaterThan(0);
      seatsTaken.add(m.your_seat);
    }
    expect(seatsTaken.size).toBe(n);
    expect(matches[0].seats.filter((s) => s.kind === OnlineSeatKind.HUMAN)).toHaveLength(n);
    expect(matches[0].seats.filter((s) => s.kind === OnlineSeatKind.AI)).toHaveLength(16 - n);

    // the raw match requests, read by every player, are identical
    const raw = await Promise.all(hosts.map((h) => h.client.getMatch(created.id)));
    for (const r of raw) expect(r).toEqual(raw[0]);
    expect(hosts.every((h) => h.matchRequest?.matchId === raw[0].match!.matchId)).toBe(true);
  });
});
