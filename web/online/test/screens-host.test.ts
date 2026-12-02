import { afterAll, beforeAll, describe, expect, it } from 'vitest';
import { LobbyError } from '../src/lobby-client.js';
import { LobbyScreensHost, MemoryScreensPort, statusOf } from '../src/screens-host.js';
import {
  OnlineActionKind,
  OnlineConnection,
  OnlineMode,
  OnlinePhase,
  OnlineRegion,
  OnlineSeatKind,
  defaultSettings,
  emptyAction,
  type OnlineAction,
} from '../src/online-types.js';
import { clientFor, startLobby, type LocalLobby } from './lobby.js';

let lobby: LocalLobby;
let ip = 0;
beforeAll(async () => {
  lobby = await startLobby();
});
afterAll(() => lobby.close());

async function player(name: string, browserSecret?: string) {
  const port = new MemoryScreensPort();
  let clock = 0;
  const host = new LobbyScreensHost(clientFor(lobby, ++ip, true, browserSecret), port, {
    pollMs: 1000,
    now: () => clock,
    region: OnlineRegion.EUROPE,
  });
  await host.connect(name);
  const act = async (kind: OnlineActionKind, fill: (a: OnlineAction) => void = () => undefined) => {
    const a = emptyAction(kind);
    fill(a);
    port.post(a);
    await host.pump();
    return port.latest;
  };
  const poll = async () => {
    clock += 1000;
    await host.pump();
    return port.latest;
  };
  return { port, host, act, poll };
}

describe('LobbyScreensHost', () => {
  it('creates a battle room with teams, points and minutes, and runs the host controls', async () => {
    const a = await player('ANNA');
    const b = await player('BEN');
    const c = await player('CARL');
    expect(a.port.latest).toMatchObject({
      connection: OnlineConnection.CONNECTED,
      player_name: 'ANNA',
      region_name: 'EUROPE',
    });

    const st = await a.act(OnlineActionKind.CREATE, (x) => {
      x.text = 'ARENA NIGHT';
      x.is_private = 1;
      x.region = OnlineRegion.EUROPE;
      x.settings = {
        ...defaultSettings(),
        mode: OnlineMode.BATTLE,
        track: 6,
        max_seats: 4,
        teams: 1,
        points: 12,
        minutes: 7,
      };
    });
    expect(st.room).toMatchObject({
      in_room: 1,
      name: 'ARENA NIGHT',
      is_private: 1,
      region: OnlineRegion.EUROPE,
      you_are_host: 1,
    });
    expect(st.room.settings).toMatchObject({
      mode: OnlineMode.BATTLE,
      track: 6,
      teams: 1,
      points: 12,
      minutes: 7,
      ai_fill: 0,
    });
    expect(st.room.seats[1].kind).toBe(OnlineSeatKind.OPEN); // battle: no AI fill
    expect(st.room.seats[4].kind).toBe(OnlineSeatKind.CLOSED);

    // private: listed for nobody, joined by its code
    expect((await b.act(OnlineActionKind.BROWSE)).rooms.find((r) => r.id === st.room.id)).toBeUndefined();
    expect((await b.act(OnlineActionKind.JOIN_CODE, (x) => (x.text = 'ZZZZZZ'))).status).toBe(
      'NO ROOM WITH THAT CODE',
    );
    expect((await b.act(OnlineActionKind.JOIN_CODE, (x) => (x.text = st.room.code))).room.your_seat).toBe(1);
    expect((await c.act(OnlineActionKind.JOIN_CODE, (x) => (x.text = st.room.code))).room.your_seat).toBe(2);

    // change car keeps the ready flag
    await b.act(OnlineActionKind.READY, (x) => (x.value = 1));
    const car = await b.act(OnlineActionKind.CHANGE_CAR, (x) => {
      x.value = 9;
      x.value2 = 4;
    });
    expect(car.room.seats[1]).toMatchObject({ car: 9, colour: 4, ready: 1, is_you: 1 });

    // settings between races
    const set = await a.act(OnlineActionKind.SETTINGS, (x) => {
      x.settings = { ...defaultSettings(), mode: OnlineMode.STUNT, track: 1, max_seats: 4, minutes: 2 };
      x.text = 'STUNT NIGHT';
      x.is_private = 1;
    });
    expect(set.room).toMatchObject({ name: 'STUNT NIGHT' });
    expect(set.room.settings).toMatchObject({ mode: OnlineMode.STUNT, track: 1, minutes: 2, teams: 0 });
    expect((await b.act(OnlineActionKind.SETTINGS, (x) => (x.settings = defaultSettings()))).status).toBe(
      'ONLY THE HOST CAN DO THAT',
    );

    // kick seat 2, then hand host to seat 1
    const kicked = await a.act(OnlineActionKind.KICK, (x) => (x.value = 2));
    expect(kicked.room.humans).toBe(2);
    const gone = await c.poll();
    expect(gone.room.in_room).toBe(0);
    expect(gone.status).toBe('YOU ARE NO LONGER IN THE ROOM');
    const handed = await a.act(OnlineActionKind.HAND_HOST, (x) => (x.value = 1));
    expect(handed.room).toMatchObject({ you_are_host: 0 });
    expect(handed.room.seats[1].is_host).toBe(1);
    expect((await b.poll()).room.you_are_host).toBe(1);

    // the new host starts: race, match, then MATCH_DONE back to the lobby
    await a.act(OnlineActionKind.READY, (x) => (x.value = 1));
    const started = await b.act(OnlineActionKind.START);
    expect(started.room.phase).toBe(OnlinePhase.RACING);
    expect(started.match).toMatchObject({ valid: 1, mode: OnlineMode.STUNT, your_seat: 1, host_seat: 1 });
    const done = await b.act(OnlineActionKind.MATCH_DONE);
    expect(done.match.valid).toBe(0);
    expect(done.room.phase).toBe(OnlinePhase.LOBBY);
    expect((await a.act(OnlineActionKind.MATCH_DONE)).match.valid).toBe(0);
    expect((await a.poll()).match.valid).toBe(0); // the finished match does not come back

    // rename, leave, quick match
    expect((await a.act(OnlineActionKind.SET_NAME, (x) => (x.text = 'ANNA B'))).player_name).toBe('ANNA B');
    expect((await a.act(OnlineActionKind.LEAVE)).room.in_room).toBe(0);
    const quick = await a.act(OnlineActionKind.QUICK, (x) => (x.filter_mode = OnlineMode.CIRCUIT));
    expect(quick.room.settings.mode).toBe(OnlineMode.CIRCUIT);
    expect(quick.room.seats[1].kind).toBe(OnlineSeatKind.AI);
  });

  it('ignores the room lobby actions while a started race counts down', async () => {
    const a = await player('CARA');
    const b = await player('DREW');
    const created = await a.act(OnlineActionKind.CREATE, (x) => (x.settings = defaultSettings()));
    await b.act(OnlineActionKind.JOIN, (x) => (x.room_id = created.room.id));
    await b.act(OnlineActionKind.READY, (x) => (x.value = 1));
    const started = await a.act(OnlineActionKind.START);
    expect(started.match.valid).toBe(1);
    await b.poll();
    expect(b.host.matchCountingDown()).toBe(true);
    for (const [who, kind] of [
      [b, OnlineActionKind.LEAVE],
      [b, OnlineActionKind.READY],
      [b, OnlineActionKind.CHANGE_CAR],
      [a, OnlineActionKind.SETTINGS],
      [a, OnlineActionKind.KICK],
      [a, OnlineActionKind.START],
    ] as const) {
      const after = await who.act(kind, (x) => (x.settings = defaultSettings()));
      expect(after.room.in_room).toBe(1);
      expect(after.status).toBe('');
    }
    expect((await a.poll()).room.humans).toBe(2);
    // once the start is behind, the actions run again (here: a leave)
    await b.poll();
    for (let k = 0; k < 30 && b.host.matchCountingDown(); k++) await b.poll();
    expect(b.host.matchCountingDown()).toBe(false);
    expect((await b.act(OnlineActionKind.LEAVE)).room.in_room).toBe(0);
  });

  it('reports an unreachable lobby', async () => {
    const port = new MemoryScreensPort();
    const { LobbyClient } = await import('../src/lobby-client.js');
    const host = new LobbyScreensHost(
      new LobbyClient('http://127.0.0.1:9', { fetch: () => Promise.reject(new Error('refused')) }),
      port,
    );
    await host.connect('NOBODY');
    expect(port.latest).toMatchObject({ connection: OnlineConnection.ERROR, status: 'LOBBY UNREACHABLE' });
    port.post(emptyAction(OnlineActionKind.QUICK));
    await host.pump();
    expect(port.latest.status).toBe('NOT CONNECTED');
  });

  it('turns error codes into status lines', () => {
    expect(statusOf(new LobbyError(409, 'room_full', ''))).toBe('ROOM IS FULL');
    expect(statusOf(new LobbyError(400, 'room_name_charset', ''))).toBe('ROOM NAME NOT ALLOWED');
    expect(statusOf(new LobbyError(400, 'name_blocked', ''))).toBe('NAME NOT ALLOWED');
    expect(statusOf(new LobbyError(400, 'some_new_thing', ''))).toBe('SOME NEW THING');
  });

  it("a second tab of the same browser takes the seat; the first says so and sends no leave", async () => {
    const secret = 's'.repeat(43);
    const a = await player('ANNA');
    const room = await a.act(OnlineActionKind.CREATE, (x) => {
      x.text = 'TWO TABS';
      x.settings = defaultSettings();
    });
    expect(room.status).toBe('');
    const first = await player('TUNA', secret);
    const joined = await first.act(OnlineActionKind.JOIN_CODE, (x) => (x.text = room.room.code));
    expect(joined.status).toBe('');
    expect(joined.room.your_seat).toBe(1);
    const second = await player('TUNA', secret);
    expect((await second.act(OnlineActionKind.JOIN_CODE, (x) => (x.text = room.room.code))).room.your_seat).toBe(1);
    const lost = await first.poll();
    expect(lost.connection).toBe(OnlineConnection.ERROR);
    expect(lost.status).toBe('CONNECTION LOST: OPENED IN ANOTHER TAB');
    expect(lost.room.in_room).toBe(0);
    expect(first.host.leaveOnUnload(() => true)).toBe(false);
    expect((await a.poll()).room.humans).toBe(2);
    expect((await second.poll()).room).toMatchObject({ in_room: 1, humans: 2, your_seat: 1 });
  });
});
