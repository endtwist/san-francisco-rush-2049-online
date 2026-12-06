/**
 * LobbyScreensHost: the web host's side of the ONLINE screens (game/boot/online_link.h). It takes the actions
 * the screens posted, turns each into lobby calls, polls the room (a member's read counts as its heartbeat)
 * and the room list, and publishes one OnlineState for the screens to draw: the rooms, the player's room with
 * its 16 seats, the current match request and a status line.
 *
 * It is driven by pump(): the web host calls it from its loop (startLoop), tests call it directly with a fake
 * clock. Actions run one at a time in the order they were posted.
 */
import {
  LobbyError,
  NETWORK_ERROR,
  type LobbyClient,
  type MatchRequest,
  type RaceResults,
  type Mode,
  type Region,
  type RoomSettings,
  type RoomSummary,
  type RoomView,
} from './lobby-client.js';
import {
  MODE_IDS,
  ONLINE_MAX_ROOMS,
  ONLINE_MAX_SEATS,
  OnlineActionKind,
  OnlineConnection,
  OnlinePhase,
  OnlineSeatKind,
  REGION_IDS,
  REGION_NAMES,
  emptyAction,
  emptyMatch,
  emptyResults,
  emptyRoom,
  emptySeat,
  emptyState,
  type OnlineAction,
  type OnlineMatch,
  type OnlineResults,
  type OnlineRoomState,
  type OnlineRoomSummary,
  type OnlineSeat,
  type OnlineSettings,
  type OnlineState,
  type ScreensPort,
} from './online-types.js';

export interface LobbyScreensHostOptions {
  /** How often the room (or, while browsing, the room list) is re-read. */
  pollMs?: number;
  now?: () => number;
  /** The player's region for create and quick match. */
  region?: number;
}

/** The backend's error codes, as the screens show them (upper case, the game's character set). */
const STATUS_OF_CODE: Record<string, string> = {
  room_full: 'ROOM IS FULL',
  code_not_found: 'NO ROOM WITH THAT CODE',
  bad_code: 'ROOM CODES ARE 6 CHARACTERS',
  private_room: 'THIS ROOM NEEDS ITS CODE',
  kicked: 'THE HOST REMOVED YOU',
  build_mismatch: 'DIFFERENT GAME BUILD',
  room_not_found: 'THE ROOM HAS CLOSED',
  not_member: 'YOU ARE NOT IN THAT ROOM',
  not_host: 'ONLY THE HOST CAN DO THAT',
  not_ready: 'WAITING FOR PLAYERS TO BE READY',
  not_enough_players: 'NOT ENOUGH PLAYERS',
  race_in_progress: 'A RACE IS IN PROGRESS',
  too_many_players: 'TOO MANY PLAYERS FOR THAT',
  rate_limited: 'TOO MANY REQUESTS - WAIT A MOMENT',
  unauthorized: 'SESSION EXPIRED',
  invite_required: 'ONLINE PLAY IS CLOSED', // a lobby with the old invite gate switched back on (ONLINE_INVITES=on)
  superseded: 'CONNECTION LOST: OPENED IN ANOTHER TAB',
  outdated_client: 'NEW VERSION OUT: PLEASE RELOAD THE PAGE',
  [NETWORK_ERROR]: 'LOBBY UNREACHABLE',
};

export function statusOf(e: unknown): string {
  if (e instanceof LobbyError) {
    const known = STATUS_OF_CODE[e.code];
    if (known) return known;
    const name = /^(name|room_name)_(required|length|charset|spaces|blocked)$/.exec(e.code);
    if (name) return name[1] === 'name' ? 'NAME NOT ALLOWED' : 'ROOM NAME NOT ALLOWED';
    return e.code.replace(/_/g, ' ').toUpperCase().slice(0, 47);
  }
  return 'ERROR';
}

const modeIndex = (m: Mode) => Math.max(0, MODE_IDS.indexOf(m));
const regionIndex = (r: Region) => Math.max(0, REGION_IDS.indexOf(r));
const modeId = (i: number): Mode => MODE_IDS[i] ?? 'race';
const regionId = (i: number): Region => REGION_IDS[i] ?? 'us-east';

export function settingsToBackend(s: OnlineSettings): RoomSettings {
  return {
    mode: modeId(s.mode),
    track: s.track,
    laps: s.laps,
    maxSeats: s.max_seats,
    aiFill: !!s.ai_fill,
    aiLevel: s.ai_level,
    // CATCH UP acts only where drones race (race, circuit): elsewhere the room's default, which nothing reads
    catchUp: modeId(s.mode) === 'race' || modeId(s.mode) === 'circuit' ? !!s.catch_up : true,
    teams: !!s.teams,
    points: s.points,
    minutes: s.minutes,
  };
}

export function settingsFromBackend(s: RoomSettings): OnlineSettings {
  return {
    mode: modeIndex(s.mode),
    track: s.track,
    laps: s.laps,
    max_seats: s.maxSeats,
    ai_fill: +s.aiFill,
    ai_level: s.aiLevel,
    catch_up: +s.catchUp,
    teams: +s.teams,
    points: s.points,
    minutes: s.minutes,
  };
}

export function summaryFromBackend(r: RoomSummary): OnlineRoomSummary {
  return {
    id: r.id,
    name: r.name,
    host_name: r.hostName,
    mode: modeIndex(r.mode),
    track: r.track,
    laps: r.laps,
    ai_fill: +r.aiFill,
    region: regionIndex(r.region),
    players: r.players,
    max_seats: r.maxSeats,
    phase: r.phase === 'racing' ? OnlinePhase.RACING : OnlinePhase.LOBBY,
    ping_ms: -1,
  };
}

/** The room as the lobby screen shows it: members in their seats, AI or open seats up to maxSeats, closed after. */
export function roomFromBackend(r: RoomView, me: string | null): OnlineRoomState {
  const room = emptyRoom();
  room.in_room = 1;
  room.id = r.id;
  room.code = r.code;
  room.name = r.name;
  room.is_private = +(r.visibility === 'private');
  room.region = regionIndex(r.region);
  room.phase = r.phase === 'racing' ? OnlinePhase.RACING : OnlinePhase.LOBBY;
  room.race_no = r.raceNo;
  room.settings = settingsFromBackend(r.settings);
  for (let s = 0; s < ONLINE_MAX_SEATS; s++) {
    const m = r.members.find((x) => x.seat === s);
    let seat: OnlineSeat;
    if (m) {
      seat = {
        kind: OnlineSeatKind.HUMAN,
        player_id: m.playerId,
        name: m.name,
        car: m.car,
        colour: m.colour,
        ready: +m.ready,
        team: m.team ?? -1,
        is_host: +(m.playerId === r.hostId),
        is_you: +(m.playerId === me),
      };
      if (seat.is_you) room.your_seat = s;
    } else if (s >= r.settings.maxSeats) seat = emptySeat(OnlineSeatKind.CLOSED);
    else seat = emptySeat(r.settings.aiFill ? OnlineSeatKind.AI : OnlineSeatKind.OPEN);
    room.seats[s] = seat;
  }
  room.you_are_host = +(r.hostId === me);
  room.humans = r.members.length;
  room.race_seats = raceSeats(r);
  return room;
}

/**
 * While the room races: the room seats whose player is in the running race (bit s: seat s). A player who joined during the race has a
 * room seat but no car in it (the match's seats were fixed at its start): that player waits for the next race.
 */
export function raceSeats(r: RoomView): number {
  if (r.phase !== 'racing' || !r.match) return 0;
  const racing = new Set(r.match.seats.filter((s) => s.kind === 'human' || s.kind === 'parked').map((s) => s.playerId));
  let bits = 0;
  for (const m of r.members) if (racing.has(m.playerId) && m.seat >= 0 && m.seat < ONLINE_MAX_SEATS) bits |= 1 << m.seat;
  return bits;
}

const SEAT_KIND_OF_MATCH = {
  human: OnlineSeatKind.HUMAN,
  ai: OnlineSeatKind.AI,
  parked: OnlineSeatKind.HUMAN,
  empty: OnlineSeatKind.OPEN,
};

export function matchFromBackend(m: MatchRequest, me: string | null, serverNow: number): OnlineMatch {
  const out = emptyMatch();
  out.valid = 1;
  out.match_id = m.matchId;
  out.race_no = m.raceNo;
  out.mode = modeIndex(m.mode);
  out.track = m.track;
  out.laps = m.laps;
  out.ai_level = m.aiLevel;
  out.catch_up = +m.catchUp;
  out.teams = +m.teams;
  out.points = m.points;
  out.minutes = m.minutes;
  out.seed = m.seed >>> 0;
  out.seat_count = m.seatCount;
  out.host_seat = m.hostSeat;
  out.input_delay = m.inputDelay;
  out.start_in_ms = Math.max(0, Math.round(m.startAt - serverNow));
  out.circuit_race = m.circuitRace ?? 0;
  (m.standings ?? []).slice(0, ONLINE_MAX_SEATS).forEach((p, k) => (out.standings[k] = p));
  for (const s of m.seats) {
    if (s.seat < 0 || s.seat >= ONLINE_MAX_SEATS) continue;
    out.seats[s.seat] = {
      kind: SEAT_KIND_OF_MATCH[s.kind],
      player_id: s.playerId ?? '',
      name: s.name ?? '',
      car: s.car ?? 0,
      colour: s.colour ?? 0,
      ready: 0,
      team: s.team ?? -1,
      is_host: +(s.seat === m.hostSeat),
      is_you: +(s.playerId !== undefined && s.playerId === me),
    };
    if (out.seats[s.seat].is_you) out.your_seat = s.seat;
  }
  return out;
}

/** the game's results of the race (OnlineResults) as the host's finish report; undefined when the game left none */
export function resultsReport(r: OnlineResults): RaceResults | undefined {
  if (!r.valid) return undefined;
  return {
    raceNo: r.race_no,
    circuitRaces: r.circuit_races,
    places: r.places.slice(0, r.count).map((p) => ({ seat: p.seat, timeMs: p.time_ms, score: p.score })),
  };
}

/** /api/health requests the server clock's estimate takes the shortest of (LobbyScreensHost.measureServerClock). */
const SERVER_CLOCK_SAMPLES = 5;

export class LobbyScreensHost {
  readonly state: OnlineState = emptyState();
  /** The raw match request of the current race (for NetMatch), or null. */
  matchRequest: MatchRequest | null = null;
  /** The room's running match this page asked to watch (WATCH RACE: it has no seat in it), until the page takes it (takeWatchRequest). */
  private watchRequest: MatchRequest | null = null;
  private roomView: RoomView | null = null;
  private browsing: { mode: number; region: number } | null = null;
  private lastPoll = -Infinity;
  private serverOffsetMs = 0;
  private finishedMatchId: string | null = null;
  /** Another tab of this browser took the player's session over (409 superseded): this page no longer acts for the player. */
  supersededByAnotherTab = false;
  private loop: ReturnType<typeof setTimeout> | null = null;
  private readonly pollMs: number;
  private readonly now: () => number;
  private readonly region: number;

  constructor(
    readonly client: LobbyClient,
    private readonly port: ScreensPort,
    opts: LobbyScreensHostOptions = {},
  ) {
    this.pollMs = opts.pollMs ?? 2500;
    this.now = opts.now ?? Date.now;
    this.region = opts.region ?? 0;
    this.state.region_name = REGION_NAMES[this.region] ?? REGION_NAMES[0];
  }

  /** The id of the room the player is in, or null. */
  get roomId(): string | null {
    return this.roomView?.id ?? null;
  }

  /** This machine's clock minus the lobby server's (ms), for NetMatch's serverOffsetMs. */
  get localMinusServerMs(): number {
    return -this.serverOffsetMs;
  }

  /**
   * The race of the current match is over: its results go to the ONLINE RESULTS screen (published with the next
   * state), and the lobby hears that the game left the race (MATCH_DONE: the host finishes the room's race).
   */
  async matchFinished(results: OnlineResults): Promise<void> {
    this.state.results = structuredClone(results);
    await this.perform({ ...emptyAction(OnlineActionKind.MATCH_DONE) });
    this.publish();
  }

  /**
   * The player left the race (the match page's "return to lobby" after a lost connection, or the race menu's LEAVE RACE): no results
   * from this game; the lobby hears that it left the race (MATCH_DONE without results), and the screens say why (`status`).
   */
  async matchLeft(status = 'CONNECTION LOST: YOU LEFT THE RACE'): Promise<void> {
    this.state.results = emptyResults();
    await this.perform({ ...emptyAction(OnlineActionKind.MATCH_DONE) });
    this.state.status = status;
    this.publish();
  }

  /** The running match to watch, once (the page starts the spectator's race with it), or null. */
  takeWatchRequest(): MatchRequest | null {
    const m = this.watchRequest;
    this.watchRequest = null;
    return m;
  }

  /**
   * The race this page watched is over: its results go to ONLINE RESULTS as a racer's do. Nothing goes to the lobby (a spectator is not in
   * the race); the room's next race seats this player as any player who joined during the race.
   */
  watchFinished(results: OnlineResults): void {
    this.state.results = structuredClone(results);
    this.publish();
  }

  /** The page stopped watching before the race's end (BACK TO LOBBY, or the race could not be followed): the screens say why. */
  watchLeft(status = ''): void {
    this.state.status = status;
    this.publish();
  }

  /**
   * A room link (`?room=<code>`, browser/online-page.ts): join that room as JOIN BY CODE would, publish, then open the game's ONLINE
   * screens wherever its front end is (ScreensPort.openScreens): the room lobby when the join worked, else ONLINE with the reason on its
   * status line ("NO ROOM WITH THAT CODE", "THE ROOM HAS CLOSED"). Call after connect: with no session (the lobby unreachable, no
   * invite) the join is not tried and the connection's own status stays.
   */
  async joinFromLink(code: string): Promise<void> {
    if (this.state.connection === OnlineConnection.CONNECTED)
      await this.perform({ ...emptyAction(OnlineActionKind.JOIN_CODE), text: code });
    else if (!this.state.status) this.state.status = 'NOT CONNECTED';
    this.publish();
    this.port.openScreens();
  }

  /** The lobby server's clock now, estimated from /api/health at connect. */
  serverNow(): number {
    return this.now() + this.serverOffsetMs;
  }

  /**
   * The lobby server's clock against this machine's, from /api/health: SERVER_CLOCK_SAMPLES requests, the one with the shortest round trip
   * taken, its server time put at the middle of the trip. Every machine's tick 0 is the match's startAt on this estimate, and a peer's
   * timeline clock starts from it until the host's PONGs come: one sample's error (the whole trip back, plus however long this page's
   * thread took to take the answer, on a page still loading the game) moved a peer's clock by 2-3 ticks at its first PONG, in the countdown.
   */
  private async measureServerClock(): Promise<void> {
    let best: { rtt: number; offset: number } | null = null;
    for (let k = 0; k < SERVER_CLOCK_SAMPLES; k++) {
      const t0 = this.now();
      const health = await this.client.health();
      const t1 = this.now();
      const rtt = t1 - t0;
      if (!best || rtt < best.rtt) best = { rtt, offset: health.time + rtt / 2 - t1 };
    }
    if (best) this.serverOffsetMs = best.offset;
  }

  /** Open a session (a new one, or the token the client already holds) and publish the first state. */
  async connect(name: string): Promise<void> {
    this.state.connection = OnlineConnection.CONNECTING;
    this.publish();
    try {
      await this.measureServerClock();
      if (this.client.token) await this.client.getSession();
      else await this.client.createSession(name);
      this.state.player_name = this.client.name ?? name.toUpperCase(); // the game's font has no lower case
      this.state.connection = OnlineConnection.CONNECTED;
      this.state.status = '';
    } catch (e) {
      this.state.connection = OnlineConnection.ERROR;
      this.state.status = statusOf(e);
    }
    this.publish();
  }

  /** Run the posted actions, poll when due, publish. */
  async pump(): Promise<void> {
    const actions = this.port.takeActions();
    if (actions.length) {
      this.state.busy = 1;
      this.publish();
      for (const a of actions) await this.perform(a);
      this.state.busy = 0;
    }
    if (this.now() - this.lastPoll >= this.pollMs) await this.poll();
    this.publish();
  }

  startLoop(intervalMs = 100): void {
    if (this.loop) return;
    const tick = () => {
      void this.pump().finally(() => {
        if (this.loop) this.loop = setTimeout(tick, intervalMs);
      });
    };
    this.loop = setTimeout(tick, 0);
  }

  stopLoop(): void {
    if (this.loop) clearTimeout(this.loop);
    this.loop = null;
  }

  // ------------------------------------------------------------------ actions

  /**
   * The room lobby's actions: none of them runs while a started race counts down (the screens turn those rows off; this keeps
   * anything else the page posts from changing the room before the race takes the screen).
   */
  static readonly LOBBY_ACTIONS: ReadonlySet<OnlineActionKind> = new Set([
    OnlineActionKind.READY,
    OnlineActionKind.LEAVE,
    OnlineActionKind.CHANGE_CAR,
    OnlineActionKind.KICK,
    OnlineActionKind.HAND_HOST,
    OnlineActionKind.SETTINGS,
    OnlineActionKind.START,
    OnlineActionKind.REMATCH,
  ]);

  /** A match request is in hand and its start is still ahead (on the lobby server's clock). */
  matchCountingDown(): boolean {
    return this.matchRequest !== null && this.serverNow() < this.matchRequest.startAt;
  }

  /**
   * The room lobby's actions that wait for the next race: none of them runs while the room races (the screens show those rows off;
   * the lobby server would refuse most, and a READY would be cleared at the race's end anyway). CHANGE CAR and LEAVE still run.
   */
  static readonly NEXT_RACE_ACTIONS: ReadonlySet<OnlineActionKind> = new Set([
    OnlineActionKind.READY,
    OnlineActionKind.START,
    OnlineActionKind.SETTINGS,
    OnlineActionKind.KICK,
    OnlineActionKind.HAND_HOST,
  ]);

  /** The room this page is in is racing (on the lobby's last word). */
  roomRacing(): boolean {
    return this.roomView?.phase === 'racing';
  }

  async perform(a: OnlineAction): Promise<void> {
    if (LobbyScreensHost.LOBBY_ACTIONS.has(a.kind as OnlineActionKind) && this.matchCountingDown()) {
      console.log(`[online] lobby action ${a.kind} ignored: the race is counting down`);
      return;
    }
    if (LobbyScreensHost.NEXT_RACE_ACTIONS.has(a.kind as OnlineActionKind) && this.roomRacing()) {
      console.log(`[online] lobby action ${a.kind} ignored: the room is racing`);
      return;
    }
    try {
      this.state.status = '';
      if (a.kind !== OnlineActionKind.SET_NAME && this.state.connection !== OnlineConnection.CONNECTED) {
        this.state.status = 'NOT CONNECTED';
        return;
      }
      const roomId = this.roomView?.id;
      switch (a.kind as OnlineActionKind) {
        case OnlineActionKind.SET_NAME:
          if (this.state.connection === OnlineConnection.CONNECTED) await this.client.rename(a.text);
          else await this.connect(a.text);
          this.state.player_name = this.client.name ?? a.text;
          break;
        case OnlineActionKind.BROWSE:
          this.browsing = { mode: a.filter_mode, region: a.filter_region };
          await this.refreshList();
          break;
        case OnlineActionKind.CREATE:
          this.setRoom(
            await this.client.createRoom({
              name: a.text || undefined,
              visibility: a.is_private ? 'private' : 'public',
              region: regionId(a.region),
              settings: settingsToBackend(a.settings),
            }),
          );
          break;
        case OnlineActionKind.JOIN:
          this.enterRoom(await this.client.joinRoom(a.room_id));
          break;
        case OnlineActionKind.JOIN_CODE:
          this.enterRoom(await this.client.joinByCode(a.text));
          break;
        case OnlineActionKind.QUICK:
          this.enterRoom(
            (
              await this.client.quickMatch({
                mode: a.filter_mode >= 0 ? modeId(a.filter_mode) : undefined,
                region: a.filter_region >= 0 ? regionId(a.filter_region) : undefined,
              })
            ).room,
          );
          break;
        case OnlineActionKind.READY:
          if (roomId) this.setRoom(await this.client.ready(roomId, { ready: a.value !== 0 }));
          break;
        case OnlineActionKind.CHANGE_CAR:
          if (roomId) {
            const me = this.roomView!.members.find((m) => m.playerId === this.client.playerId);
            this.setRoom(
              await this.client.ready(roomId, {
                ready: me?.ready ?? false,
                car: a.value,
                colour: a.value2,
                ...(a.team >= 0 && a.team <= 3 ? { team: a.team } : {}),
              }),
            );
          }
          break;
        case OnlineActionKind.LEAVE:
          if (roomId) await this.client.leave(roomId);
          this.setRoom(null);
          break;
        case OnlineActionKind.KICK:
          if (roomId) this.setRoom(await this.client.kick(roomId, this.playerAt(a.value)));
          break;
        case OnlineActionKind.HAND_HOST:
          if (roomId) this.setRoom(await this.client.transferHost(roomId, this.playerAt(a.value)));
          break;
        case OnlineActionKind.SETTINGS:
          if (roomId)
            this.setRoom(
              await this.client.settings(roomId, {
                ...settingsToBackend(a.settings),
                ...(a.text ? { name: a.text } : {}),
                visibility: a.is_private ? 'private' : 'public',
              }),
            );
          break;
        case OnlineActionKind.START:
          if (roomId) this.setRoom(await this.client.start(roomId));
          break;
        case OnlineActionKind.REMATCH:
          if (roomId) this.setRoom(await this.client.rematch(roomId));
          break;
        case OnlineActionKind.WATCH: {
          // a player with no seat in the running race (the screens offer WATCH RACE only then): the page shows it
          const r = this.roomView;
          const me = this.client.playerId;
          if (r?.phase === 'racing' && r.match && !r.match.seats.some((x) => x.playerId === me && (x.kind === 'human' || x.kind === 'parked')))
            this.watchRequest = r.match;
          else this.state.status = 'NO RACE TO WATCH';
          break;
        }
        case OnlineActionKind.MATCH_DONE:
          this.finishedMatchId = this.matchRequest?.matchId ?? null;
          if (roomId && this.roomView?.hostId === this.client.playerId && this.roomView.phase === 'racing')
            this.setRoom(await this.client.finish(roomId, resultsReport(this.state.results)));
          this.setMatch(null);
          break;
        default:
          break;
      }
    } catch (e) {
      this.state.status = statusOf(e);
      if (e instanceof LobbyError && e.status === 0) this.state.connection = OnlineConnection.ERROR;
      if (e instanceof LobbyError && e.code === 'superseded') this.takenOverByAnotherTab();
      if (
        e instanceof LobbyError &&
        (e.code === 'room_not_found' || e.code === 'not_member' || e.code === 'kicked')
      )
        this.setRoom(null);
    }
  }

  /**
   * The page is closing (pagehide): leave the room with a beacon, so the seat goes now rather than when its presence expires. Not
   * when another tab has the session: that tab holds the seat. `send` is navigator.sendBeacon.
   */
  leaveOnUnload(send: (url: string, body: Blob) => boolean): boolean {
    if (this.supersededByAnotherTab || !this.roomView || this.state.connection !== OnlineConnection.CONNECTED)
      return false;
    return this.client.leaveBeacon(this.roomView.id, send);
  }

  /**
   * A room this page joined (by id, code or quick match). A rejoin while the room is racing (the page reloaded mid-race) does not
   * enter the race under way, whose seat the protocol has handed to a drone: the page waits in the room lobby for the next race.
   */
  private enterRoom(r: RoomView): void {
    // the screens show the race in progress and that this player joins the next one (game/boot/boot_online.c race_running)
    if (r.phase === 'racing' && r.match && !this.matchRequest) this.finishedMatchId = r.match.matchId;
    this.setRoom(r);
  }

  /** Another tab of this browser made a newer session for the player: this page stops polling and shows why. */
  private takenOverByAnotherTab(): void {
    this.supersededByAnotherTab = true;
    this.state.connection = OnlineConnection.ERROR;
    this.state.status = statusOf(new LobbyError(409, 'superseded', ''));
    this.setRoom(null);
  }

  private playerAt(seat: number): string {
    const m = this.roomView?.members.find((x) => x.seat === seat);
    if (!m) throw new LobbyError(400, 'bad_player', `no player in seat ${seat}`);
    return m.playerId;
  }

  // ------------------------------------------------------------------ polling and state

  private async poll(): Promise<void> {
    this.lastPoll = this.now();
    if (this.state.connection !== OnlineConnection.CONNECTED) return;
    try {
      if (this.roomView) this.setRoom(await this.client.getRoom(this.roomView.id));
      else if (this.browsing) await this.refreshList();
    } catch (e) {
      this.state.status = statusOf(e);
      if (e instanceof LobbyError && e.code === 'superseded') this.takenOverByAnotherTab();
      if (
        e instanceof LobbyError &&
        (e.code === 'room_not_found' || e.code === 'not_member' || e.code === 'kicked')
      ) {
        // closed, or this player was removed: a private room then reads as not found
        if (this.roomView) this.state.status = 'YOU ARE NO LONGER IN THE ROOM';
        this.setRoom(null);
      }
    }
  }

  private async refreshList(): Promise<void> {
    const f = this.browsing ?? { mode: -1, region: -1 };
    const rooms = await this.client.listRooms({
      mode: f.mode >= 0 ? modeId(f.mode) : undefined,
      region: f.region >= 0 ? regionId(f.region) : undefined,
    });
    this.state.rooms = rooms.slice(0, ONLINE_MAX_ROOMS).map(summaryFromBackend);
    this.state.room_count = this.state.rooms.length;
  }

  private setRoom(r: RoomView | null): void {
    this.roomView = r;
    if (!r) {
      this.state.room = emptyRoom();
      this.setMatch(null);
      return;
    }
    this.browsing = null;
    this.state.room = roomFromBackend(r, this.client.playerId);
    const m = r.phase === 'racing' ? r.match : null;
    if (m && m.matchId !== this.finishedMatchId) this.setMatch(m);
    else if (!m) this.setMatch(null);
  }

  private setMatch(m: MatchRequest | null): void {
    this.matchRequest = m;
    this.state.match = m ? matchFromBackend(m, this.client.playerId, this.serverNow()) : emptyMatch();
  }

  private publish(): void {
    this.state.serial = (this.state.serial + 1) >>> 0;
    // the running race's time so far, as of this state (the screens count on from it)
    const m = this.roomView?.phase === 'racing' ? this.roomView.match : null;
    this.state.room.race_ms = m ? Math.max(0, Math.round(this.serverNow() - m.startAt)) : -1;
    this.port.publish(structuredClone(this.state));
  }
}

/** A ScreensPort held in memory: tests, and the bridge before the Wasm exports exist. */
export class MemoryScreensPort implements ScreensPort {
  latest: OnlineState = emptyState();
  readonly posted: OnlineAction[] = [];
  publish(state: OnlineState): void {
    this.latest = state;
  }
  takeActions(): OnlineAction[] {
    return this.posted.splice(0);
  }
  post(a: OnlineAction): void {
    this.posted.push(a);
  }
  /** openScreens calls, each with the state published before it */
  readonly opened: OnlineState[] = [];
  openScreens(): void {
    this.opened.push(this.latest);
  }
}
