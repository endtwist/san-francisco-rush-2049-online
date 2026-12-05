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
    expect(car.room.seats[1].team).toBe(-1); // no TEAM pick sent: none
    // the battle car select's TEAM pick: in the room, on every page's seat list (the lobby's team swatch)
    const team = await b.act(OnlineActionKind.CHANGE_CAR, (x) => ((x.value = 9), (x.value2 = 4), (x.team = 2)));
    expect(team.room.seats[1]).toMatchObject({ car: 9, team: 2, ready: 1 });
    expect((await a.poll()).room.seats[1].team).toBe(2);
    expect((await c.poll()).room.seats[1].team).toBe(2);
    // CATCH UP is only a race's and a circuit's: a battle or stunt room keeps the default
    expect(st.room.settings.catch_up).toBe(1);

    // settings between races
    const set = await a.act(OnlineActionKind.SETTINGS, (x) => {
      x.settings = { ...defaultSettings(), mode: OnlineMode.STUNT, track: 1, max_seats: 4, minutes: 2, catch_up: 0 };
      x.text = 'STUNT NIGHT';
      x.is_private = 1;
    });
    expect(set.room).toMatchObject({ name: 'STUNT NIGHT' });
    expect(set.room.settings).toMatchObject({ mode: OnlineMode.STUNT, track: 1, minutes: 2, teams: 0, catch_up: 1 });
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

  it('a player who joins a racing room waits for the next race: no seat in it, START / READY ignored, CHANGE CAR runs', async () => {
    const a = await player('EVA');
    const b = await player('FINN');
    const c = await player('GUS');
    const created = await a.act(OnlineActionKind.CREATE, (x) => (x.settings = defaultSettings()));
    await b.act(OnlineActionKind.JOIN, (x) => (x.room_id = created.room.id));
    await b.act(OnlineActionKind.READY, (x) => (x.value = 1));
    expect((await a.act(OnlineActionKind.START)).match.valid).toBe(1);
    for (let k = 0; k < 30 && a.host.matchCountingDown(); k++) await a.poll();
    expect(a.host.matchCountingDown()).toBe(false);
    const joined = await c.act(OnlineActionKind.JOIN, (x) => (x.room_id = created.room.id));
    expect(joined.room.phase).toBe(OnlinePhase.RACING);
    expect(joined.match.valid).toBe(0);   // the running race is not this player's
    expect(joined.status).toBe('');       // the screens say it (game/boot/boot_online.c race_running)
    const mine = joined.room.your_seat;
    expect((joined.room.race_seats >> mine) & 1).toBe(0);
    const racing = joined.room.seats.map((s, k) => (s.kind === OnlineSeatKind.HUMAN && k !== mine ? 1 << k : 0)).reduce((x, y) => x | y, 0);
    expect(joined.room.race_seats).toBe(racing);
    expect(joined.room.race_ms).toBeGreaterThanOrEqual(0);
    // the next race's actions do nothing while the room races
    await c.act(OnlineActionKind.READY, (x) => (x.value = 1));
    await a.act(OnlineActionKind.START);
    await a.act(OnlineActionKind.SETTINGS, (x) => (x.settings = { ...defaultSettings(), mode: OnlineMode.BATTLE }));
    const seen = await a.poll();
    expect(seen.room.seats[mine].ready).toBe(0);
    expect(seen.room.settings.mode).toBe(OnlineMode.RACE);
    expect(seen.match.valid).toBe(1);
    // CHANGE CAR is for the next race: it runs
    const car = await c.act(OnlineActionKind.CHANGE_CAR, (x) => ((x.value = 5), (x.value2 = 0)));
    expect(car.room.seats[mine].car).toBe(5);
    // the race ends: the room is back in its lobby and the waiting player readies for the next race
    const done = await a.act(OnlineActionKind.MATCH_DONE);
    expect(done.room.phase).toBe(OnlinePhase.LOBBY);
    expect(done.room.race_seats).toBe(0);
    expect(done.room.race_ms).toBe(-1);
    await c.poll();
    expect((await c.act(OnlineActionKind.READY, (x) => (x.value = 1))).room.seats[mine].ready).toBe(1);
  });

  it('WATCH RACE: a late joiner asks to watch the running race; a racer cannot; the race watched ends on ONLINE RESULTS', async () => {
    const a = await player('HANK');
    const b = await player('IVY');
    const created = await a.act(OnlineActionKind.CREATE, (x) => (x.settings = defaultSettings()));
    expect(b.host.takeWatchRequest()).toBe(null);
    await b.act(OnlineActionKind.WATCH);   // no race yet
    expect(b.host.takeWatchRequest()).toBe(null);
    expect(b.port.latest.status).toBe('NO RACE TO WATCH');
    expect((await a.act(OnlineActionKind.START)).match.valid).toBe(1);
    for (let k = 0; k < 30 && a.host.matchCountingDown(); k++) await a.poll();
    // the host races: WATCH asks nothing of it
    await a.act(OnlineActionKind.WATCH);
    expect(a.host.takeWatchRequest()).toBe(null);
    expect(a.port.latest.status).toBe('NO RACE TO WATCH');
    // the late joiner: the running match, once
    await b.act(OnlineActionKind.JOIN, (x) => (x.room_id = created.room.id));
    const watched = await b.act(OnlineActionKind.WATCH);
    expect(watched.status).toBe('');
    const request = b.host.takeWatchRequest();
    expect(request?.matchId).toBe(a.host.matchRequest?.matchId);
    expect(b.host.takeWatchRequest()).toBe(null);
    // its results come from its own game: ONLINE RESULTS as a racer's; the lobby hears nothing from it
    const results = { ...b.port.latest.results, valid: 1, race_no: request!.raceNo, count: 1 };
    b.host.watchFinished(results);
    expect(b.port.latest.results.valid).toBe(1);
    expect(b.port.latest.results.race_no).toBe(request!.raceNo);
    expect((await b.poll()).room.phase).toBe(OnlinePhase.RACING);
    b.host.watchLeft('THE RACE IS OVER');
    expect(b.port.latest.status).toBe('THE RACE IS OVER');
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

  it('a room link joins the room, then opens the screens on its lobby; a bad or closed one opens them with the reason', async () => {
    const a = await player('ANNA');
    const room = await a.act(OnlineActionKind.CREATE, (x) => {
      x.text = 'LINK ROOM';
      x.is_private = 1;
      x.settings = defaultSettings();
    });
    const friend = await player('FRED');
    await friend.host.joinFromLink(room.room.code.toLowerCase());
    expect(friend.port.opened).toHaveLength(1);
    expect(friend.port.opened[0].room).toMatchObject({ in_room: 1, code: room.room.code, your_seat: 1 });
    expect(friend.port.opened[0].status).toBe('');

    const lost = await player('LOST');
    await lost.host.joinFromLink('ZZZZZZ');
    expect(lost.port.opened).toHaveLength(1);
    expect(lost.port.opened[0]).toMatchObject({ status: 'NO ROOM WITH THAT CODE', room: { in_room: 0 } });

    // the room closes when its last member leaves: its code goes with it
    await friend.act(OnlineActionKind.LEAVE);
    await a.act(OnlineActionKind.LEAVE);
    const late = await player('LATE');
    await late.host.joinFromLink(room.room.code);
    expect(late.port.opened[0]).toMatchObject({ status: 'NO ROOM WITH THAT CODE', room: { in_room: 0 } });
  });

  it('a page with no invite connects (online play is public) and follows a room link', async () => {
    const port = new MemoryScreensPort();
    const host = new LobbyScreensHost(clientFor(lobby, ++ip, false), port, { pollMs: 1000, now: () => 0 });
    await host.connect('OPEN');
    expect(port.latest.connection).not.toBe(OnlineConnection.ERROR);
    await host.joinFromLink('ABCDEF');
    expect(port.opened).toHaveLength(1);
    expect(port.opened[0]).toMatchObject({ status: 'NO ROOM WITH THAT CODE', room: { in_room: 0 } });
  });
});
