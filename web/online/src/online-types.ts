/**
 * The ONLINE screens' contract in TypeScript: the structs and enums of game/boot/online_link.h, field for
 * field, with the C names. The C header is the source of truth; state-layout.ts writes these into its exact
 * byte layout, and test/state-layout.test.ts checks every offset against the C compiler.
 */

export const ONLINE_MAX_SEATS = 16;
export const ONLINE_MAX_ROOMS = 32;
export const ONLINE_ID_LEN = 24;
export const ONLINE_CODE_LEN = 8;
export const ONLINE_PLAYER_NAME = 16;
export const ONLINE_ROOM_NAME = 24;
export const ONLINE_STATUS_LEN = 48;
export const ONLINE_REGION_NAME = 16;

export enum OnlineMode {
  RACE = 0,
  CIRCUIT = 1,
  BATTLE = 2,
  STUNT = 3,
}
export enum OnlineRegion {
  US_EAST = 0,
  US_WEST = 1,
  EUROPE = 2,
  ASIA = 3,
}
export enum OnlinePhase {
  LOBBY = 0,
  RACING = 1,
}
export enum OnlineSeatKind {
  OPEN = 0,
  HUMAN = 1,
  AI = 2,
  CLOSED = 3,
}
export enum OnlineConnection {
  OFFLINE = 0,
  CONNECTING = 1,
  CONNECTED = 2,
  ERROR = 3,
}
export enum OnlineActionKind {
  NONE = 0,
  SET_NAME = 1,
  BROWSE = 2,
  CREATE = 3,
  JOIN = 4,
  JOIN_CODE = 5,
  QUICK = 6,
  READY = 7,
  LEAVE = 8,
  CHANGE_CAR = 9,
  KICK = 10,
  HAND_HOST = 11,
  SETTINGS = 12,
  START = 13,
  REMATCH = 14,
  MATCH_DONE = 15,
  /** Watch the race the room is running (a player who joined during it): the page shows it (web/online spectator). */
  WATCH = 16,
}

/** The backend's ids, in the C enums' order. */
export const MODE_IDS = ['race', 'circuit', 'battle', 'stunt'] as const;
export const REGION_IDS = ['us-east', 'us-west', 'europe', 'asia'] as const;
export const REGION_NAMES = ['US EAST', 'US WEST', 'EUROPE', 'ASIA'] as const;

export interface OnlineSettings {
  mode: number;
  track: number;
  laps: number;
  max_seats: number;
  ai_fill: number;
  ai_level: number;
  catch_up: number;
  teams: number;
  points: number;
  minutes: number;
}

export interface OnlineRoomSummary {
  id: string;
  name: string;
  host_name: string;
  mode: number;
  track: number;
  laps: number;
  ai_fill: number;
  region: number;
  players: number;
  max_seats: number;
  phase: number;
  ping_ms: number;
}

export interface OnlineSeat {
  kind: number;
  player_id: string;
  name: string;
  car: number;
  colour: number;
  ready: number;
  is_host: number;
  is_you: number;
  /** Battle: the team the player picked in CHANGE CAR's TEAM row (0 BLUE, 1 RED, 2 YELLOW, 3 GREEN), -1 none. */
  team: number;
}

export interface OnlineRoomState {
  in_room: number;
  id: string;
  code: string;
  name: string;
  is_private: number;
  region: number;
  phase: number;
  race_no: number;
  settings: OnlineSettings;
  seats: OnlineSeat[];
  your_seat: number;
  you_are_host: number;
  humans: number;
  /** While the room races: the seats in the running race (bit s: seat s); a player who joined during it waits for the next. 0 otherwise. */
  race_seats: number;
  /** While the room races: the race's time so far (ms since its tick 0) when published; -1 otherwise. */
  race_ms: number;
}

export interface OnlineMatch {
  valid: number;
  match_id: string;
  race_no: number;
  mode: number;
  track: number;
  laps: number;
  ai_level: number;
  catch_up: number;
  teams: number;
  points: number;
  minutes: number;
  seed: number;
  seat_count: number;
  host_seat: number;
  your_seat: number;
  input_delay: number;
  start_in_ms: number;
  seats: OnlineSeat[];
  /** circuit: the race of the series (0: the first; one match per race) */
  circuit_race: number;
  /** circuit: each seat's series points before this race */
  standings: number[];
}

export interface OnlineResultPlace {
  seat: number;
  kind: number;
  name: string;
  time_ms: number;
  score: number;
}

export interface OnlineResults {
  valid: number;
  race_no: number;
  count: number;
  places: OnlineResultPlace[];
  /** circuit: the races of the series */
  circuit_races: number;
}

export interface OnlineState {
  serial: number;
  connection: number;
  player_name: string;
  region_name: string;
  status: string;
  busy: number;
  room_count: number;
  rooms: OnlineRoomSummary[];
  room: OnlineRoomState;
  match: OnlineMatch;
  results: OnlineResults;
}

export interface OnlineAction {
  kind: number;
  value: number;
  value2: number;
  filter_mode: number;
  filter_region: number;
  is_private: number;
  region: number;
  settings: OnlineSettings;
  text: string;
  room_id: string;
  /** CHANGE_CAR: the TEAM row's team (0-3), -1 none. */
  team: number;
}

/** The host side of the contract: what the game's screens read and post (in Wasm: the gcb exports). */
export interface ScreensPort {
  publish(state: OnlineState): void;
  takeActions(): OnlineAction[];
  /**
   * Open the ONLINE screens from wherever the game's front end is (title, attract, MAIN MENU): on the room lobby when the published state
   * has the player in a room, else on ONLINE, whose status line says why (online_link.h online_link_request_open). A room link.
   */
  openScreens(): void;
}

// ------------------------------------------------------------------ empty values

/** online_settings_default (the backend's DEFAULT_SETTINGS). */
export function defaultSettings(): OnlineSettings {
  return {
    mode: 0,
    track: 2,
    laps: 3,
    max_seats: 8,
    ai_fill: 1,
    ai_level: 0,
    catch_up: 1,
    teams: 0,
    points: 5,
    minutes: 3,
  };
}
export function zeroSettings(): OnlineSettings {
  return {
    mode: 0,
    track: 0,
    laps: 0,
    max_seats: 0,
    ai_fill: 0,
    ai_level: 0,
    catch_up: 0,
    teams: 0,
    points: 0,
    minutes: 0,
  };
}
export function emptySeat(kind: OnlineSeatKind = OnlineSeatKind.OPEN): OnlineSeat {
  return { kind, player_id: '', name: '', car: 0, colour: 0, ready: 0, is_host: 0, is_you: 0, team: -1 };
}
export function emptyRoomSummary(): OnlineRoomSummary {
  return {
    id: '',
    name: '',
    host_name: '',
    mode: 0,
    track: 0,
    laps: 0,
    ai_fill: 0,
    region: 0,
    players: 0,
    max_seats: 0,
    phase: 0,
    ping_ms: -1,
  };
}
export function emptyRoom(): OnlineRoomState {
  return {
    in_room: 0,
    id: '',
    code: '',
    name: '',
    is_private: 0,
    region: 0,
    phase: 0,
    race_no: 0,
    settings: zeroSettings(),
    seats: Array.from({ length: ONLINE_MAX_SEATS }, () => emptySeat()),
    your_seat: -1,
    you_are_host: 0,
    humans: 0,
    race_seats: 0,
    race_ms: -1,
  };
}
export function emptyMatch(): OnlineMatch {
  return {
    valid: 0,
    match_id: '',
    race_no: 0,
    mode: 0,
    track: 0,
    laps: 0,
    ai_level: 0,
    catch_up: 0,
    teams: 0,
    points: 0,
    minutes: 0,
    seed: 0,
    seat_count: 0,
    host_seat: 0,
    your_seat: -1,
    input_delay: 0,
    start_in_ms: 0,
    seats: Array.from({ length: ONLINE_MAX_SEATS }, () => emptySeat()),
    circuit_race: 0,
    standings: new Array<number>(ONLINE_MAX_SEATS).fill(0),
  };
}
export function emptyResults(): OnlineResults {
  return {
    valid: 0,
    race_no: 0,
    count: 0,
    places: Array.from({ length: ONLINE_MAX_SEATS }, () => ({
      seat: 0,
      kind: 0,
      name: '',
      time_ms: -1,
      score: 0,
    })),
    circuit_races: 0,
  };
}
export function emptyState(): OnlineState {
  return {
    serial: 0,
    connection: OnlineConnection.OFFLINE,
    player_name: '',
    region_name: '',
    status: '',
    busy: 0,
    room_count: 0,
    rooms: [],
    room: emptyRoom(),
    match: emptyMatch(),
    results: emptyResults(),
  };
}
export function emptyAction(kind: OnlineActionKind = OnlineActionKind.NONE): OnlineAction {
  return {
    kind,
    value: 0,
    value2: 0,
    filter_mode: -1,
    filter_region: -1,
    is_private: 0,
    region: 0,
    settings: zeroSettings(),
    text: '',
    room_id: '',
    team: -1,
  };
}
