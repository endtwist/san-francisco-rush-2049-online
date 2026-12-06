/**
 * Rooms: traditional online lobbies (owner decision, plans/online.md): public rooms in a browser with
 * filters, private rooms joined by code, 2-16 seats, quick match, host controls (settings between races,
 * kick, hand over host), ready-up, rematch; rooms persist across races until the last player leaves.
 *
 * Storage (all keys expire):
 *   room:{id}            JSON Room                    TTL roomTtl, refreshed on every write and heartbeat
 *   code:{CODE}          room id                       same TTL
 *   rooms:index          ZSET public room id -> last activity (ms)
 *   pres:{id}:{player}   presence: when last seen (ms) TTL presenceTtl, set by heartbeats / room reads
 *   pl:{player}          JSON {roomId, code, pub}      the player's current room
 * Writes to a room are optimistic: read, change, compare-and-set, retry on a concurrent change.
 *
 * Abandoned rooms go away: the browser list and quick match offer only rooms with a member seen within liveSeenSec (a closed tab's
 * room drops off the list within that), and a listed room whose members' presence has expired is closed then and there (its code
 * freed), whether its match ended or not. Among rooms of the same name the list shows the newest first, so a room found by its name is
 * the one made last, not an older room of a previous match.
 */
import {
  initialHostTerm,
  reportHostLost as takeHostLostReport,
  resumePoint,
  type HostTermState,
} from '../protocol/host-term.js';
import { buildMigrationOrder, nextSeatAfter } from '../protocol/migration.js';
import type { SeatKind } from '../protocol/types.js';
import type { Ctx } from './context.js';
import { HttpError, bad, conflict, forbidden, notFound } from './http.js';
import { CODE_RE, ROOM_ID_RE, matchId, roomCode, roomId, seed32 } from './ids.js';
import { ROOM_NAME_MAX, cleanName } from './names.js';
import { rateLimit } from './ratelimit.js';
import type { Session } from './sessions.js';
import { pushLobbySignal } from './signal.js';
import type { StoreOp } from './store.js';

// ------------------------------------------------------------------ model

export type Mode = 'race' | 'circuit' | 'battle' | 'stunt';
/** Per mode: number of tracks / arenas (indices into the game's own tables; the client names them). */
export const MODES: Record<Mode, { tracks: number; ai: boolean; laps: boolean }> = {
  race: { tracks: 6, ai: true, laps: true },
  circuit: { tracks: 4, ai: true, laps: false }, // BEGINNER .. EXTREME
  battle: { tracks: 8, ai: false, laps: false },
  stunt: { tracks: 4, ai: false, laps: false },
};
export const REGIONS = ['us-east', 'us-west', 'europe', 'asia'] as const;
export type Region = (typeof REGIONS)[number];
export const MIN_SEATS = 2;
export const MAX_SEATS = 16;
export const MAX_CAR = 31;
export const MAX_COLOUR = 15;
export const MAX_TEAM = 3; // battle teams 0-3: BLUE, RED, YELLOW, GREEN

export interface RoomSettings {
  mode: Mode;
  track: number;
  laps: number; // race
  maxSeats: number; // 2-16
  aiFill: boolean; // race / circuit only (owner Q4)
  aiLevel: number; // 0 NORMAL, 1 ADVANCED, 2 EXTREME
  catchUp: boolean;
  teams: boolean; // battle
  points: number; // battle score limit
  minutes: number; // battle / stunt time limit
}

export const DEFAULT_SETTINGS: RoomSettings = {
  mode: 'race',
  track: 2,
  laps: 3,
  maxSeats: 8, // 8 cars by default (AI fill): a slow machine keeps up; a room may pick up to 16
  aiFill: true,
  aiLevel: 0,
  catchUp: true,
  teams: false,
  points: 5,
  minutes: 3,
};

export interface Member {
  playerId: string;
  name: string;
  seat: number;
  ready: boolean;
  rematch: boolean;
  car: number;
  colour: number;
  /** Battle: the team picked in CHANGE CAR's TEAM row (0-3), -1 none (game/boot/online_link.h online_battle_team). */
  team: number;
  joinedAt: number;
}

export interface MatchSeat {
  seat: number;
  kind: SeatKind;
  playerId?: string;
  name?: string;
  car?: number;
  colour?: number;
  team?: number;
}

/** What every peer needs to build the identical start state. */
export interface MatchRequest {
  v: 1;
  matchId: string;
  roomId: string;
  raceNo: number;
  mode: Mode;
  track: number;
  laps: number;
  aiLevel: number;
  catchUp: boolean;
  teams: boolean;
  points: number;
  minutes: number;
  /** Deterministic seed for anything random in the start state. */
  seed: number;
  seatCount: number;
  seats: MatchSeat[];
  hostSeat: number;
  /** Fixed host-migration order (lib/protocol/migration.ts). */
  migrationOrder: number[];
  /** Race / circuit: dropped humans become drones; battle / stunt: their cars park. */
  aiTakeover: boolean;
  /** Tick 0 of the timeline. Wall clock of the server (ms); peers convert via their host clock sync. */
  startAt: number;
  startTick: 0;
  inputDelay: number;
  compat: string;
  /** Circuit: a series is one match per race. The race of the circuit (0: its first) and each seat's series points before it. */
  circuitRace: number;
  standings: number[];
}

/** A circuit series in a room: one match per race; the host's finish report adds each seat's points and starts the next race. */
export interface CircuitSeries {
  /** The seed of every race of the series: the circuit's schedule comes from it. */
  seed: number;
  /** The race being run, or after the last one, the number of races run. */
  circuitRace: number;
  /** The races of the circuit (the game reports it with the first finish; 0 until then). */
  races: number;
  /** Each seat's points so far. */
  standings: number[];
  /** Each finished race's points per seat. */
  history: number[][];
  over: boolean;
}

/** The host's finish report of a race (POST /finish body.results). */
export interface RaceResults {
  raceNo: number;
  /** Circuit: the races of the circuit. */
  circuitRaces?: number;
  /** The finishing order: the seat, the time (-1: not finished), the score (circuit: the race's series points). */
  places: { seat: number; timeMs: number; score: number }[];
}

export interface Room {
  v: 1;
  id: string;
  code: string;
  name: string;
  visibility: 'public' | 'private';
  region: Region;
  compat: string;
  hostId: string;
  createdAt: number;
  updatedAt: number;
  phase: 'lobby' | 'racing';
  raceNo: number;
  settings: RoomSettings;
  members: Member[];
  kicked: string[];
  match: MatchRequest | null;
  /** The running match's host term (lib/protocol/host-term.ts): who owns its timeline now. Null in the lobby. */
  hostTerm?: HostTermState | null;
  /** Circuit: the series being run, or the last one (until the next starts). */
  series: CircuitSeries | null;
}

export interface RoomSummary {
  id: string;
  code: string | null;
  name: string;
  mode: Mode;
  track: number;
  laps: number;
  region: Region;
  players: number;
  maxSeats: number;
  aiFill: boolean;
  phase: Room['phase'];
  hostName: string;
  updatedAt: number;
}

const INDEX = 'rooms:index';
const roomKey = (id: string) => `room:${id}`;
const codeKey = (c: string) => `code:${c}`;
const presKey = (id: string, p: string) => `pres:${id}:${p}`;
const plKey = (p: string) => `pl:${p}`;

// ------------------------------------------------------------------ validation

function int(v: unknown, lo: number, hi: number, what: string): number {
  if (typeof v !== 'number' || !Number.isInteger(v) || v < lo || v > hi)
    throw bad(`bad_${what}`, `${what} must be an integer ${lo}-${hi}`);
  return v;
}
function bool(v: unknown, what: string): boolean {
  if (typeof v !== 'boolean') throw bad(`bad_${what}`, `${what} must be true or false`);
  return v;
}

/** Merge a partial settings object into `base`, validating every field and the cross-field rules. */
export function mergeSettings(base: RoomSettings, patch: Record<string, unknown>): RoomSettings {
  const s = { ...base };
  const known = new Set(Object.keys(DEFAULT_SETTINGS));
  for (const k of Object.keys(patch)) if (!known.has(k)) throw bad('unknown_setting', `unknown setting ${k}`);
  if (patch.mode !== undefined) {
    if (typeof patch.mode !== 'string' || !Object.hasOwn(MODES, patch.mode))
      // not `in`: 'toString' / '__proto__' are in every object
      throw bad('bad_mode', `mode must be one of ${Object.keys(MODES).join(', ')}`);
    s.mode = patch.mode as Mode;
  }
  const m = MODES[s.mode];
  if (patch.track !== undefined) s.track = int(patch.track, 0, m.tracks - 1, 'track');
  else s.track = Math.min(s.track, m.tracks - 1);
  if (patch.laps !== undefined) s.laps = int(patch.laps, 1, 8, 'laps');
  if (patch.maxSeats !== undefined) s.maxSeats = int(patch.maxSeats, MIN_SEATS, MAX_SEATS, 'maxSeats');
  if (patch.aiFill !== undefined) s.aiFill = bool(patch.aiFill, 'aiFill');
  if (patch.aiLevel !== undefined) s.aiLevel = int(patch.aiLevel, 0, 2, 'aiLevel');
  if (patch.catchUp !== undefined) s.catchUp = bool(patch.catchUp, 'catchUp');
  if (patch.teams !== undefined) s.teams = bool(patch.teams, 'teams');
  if (patch.points !== undefined) s.points = int(patch.points, 1, 50, 'points');
  if (patch.minutes !== undefined) s.minutes = int(patch.minutes, 1, 15, 'minutes');
  if (!m.ai) s.aiFill = false; // owner Q4: AI fill only in race and circuit
  if (s.mode !== 'battle') s.teams = false;
  if (!m.ai) s.catchUp = DEFAULT_SETTINGS.catchUp; // the drones' catch-up: race and circuit only (the game runs it nowhere else)
  return s;
}

function region(v: unknown): Region {
  if (v === undefined) return 'us-east';
  if (typeof v !== 'string' || !(REGIONS as readonly string[]).includes(v))
    throw bad('bad_region', `region must be one of ${REGIONS.join(', ')}`);
  return v as Region;
}

function checkRoomId(id: string) {
  if (!ROOM_ID_RE.test(id)) throw notFound('room_not_found', 'no such room');
}

export function normaliseCode(raw: unknown): string {
  if (typeof raw !== 'string') throw bad('bad_code', 'code must be a string');
  // ASCII before upper-casing (toUpperCase maps some non-ASCII letters to ASCII ones, e.g. 'ﬀ' -> 'FF')
  if (!/^\s*[A-Za-z0-9]+\s*$/.test(raw)) throw bad('bad_code', 'room codes are 6 characters');
  const c = raw.trim().toUpperCase();
  if (!CODE_RE.test(c)) throw bad('bad_code', 'room codes are 6 characters');
  return c;
}

// ------------------------------------------------------------------ views

export function summary(r: Room): RoomSummary {
  const host = r.members.find((m) => m.playerId === r.hostId);
  return {
    id: r.id,
    code: r.visibility === 'public' ? r.code : null,
    name: r.name,
    mode: r.settings.mode,
    track: r.settings.track,
    laps: r.settings.laps,
    region: r.region,
    players: r.members.length,
    maxSeats: r.settings.maxSeats,
    aiFill: r.settings.aiFill,
    phase: r.phase,
    hostName: host?.name ?? '',
    updatedAt: r.updatedAt,
  };
}

/** Full room as members see it (everything but the kick list). */
export function memberView(r: Room) {
  const { kicked: _k, ...rest } = r;
  return { ...rest, ver: r.updatedAt };
}

// ------------------------------------------------------------------ persistence

async function loadRaw(ctx: Ctx, id: string): Promise<{ raw: string; room: Room }> {
  checkRoomId(id);
  const raw = await ctx.store.get(roomKey(id));
  if (!raw) throw notFound('room_not_found', 'no such room (it may have closed)');
  return { raw, room: JSON.parse(raw) as Room };
}

export async function getRoom(ctx: Ctx, id: string): Promise<Room> {
  return (await loadRaw(ctx, id)).room;
}

function hostAfter(r: Room, oldHostSeat: number): string | null {
  const next = nextSeatAfter(
    r.members.map((m) => m.seat),
    oldHostSeat,
  );
  return next === null ? null : r.members.find((m) => m.seat === next)!.playerId;
}

function removeMember(r: Room, playerId: string): boolean {
  const i = r.members.findIndex((m) => m.playerId === playerId);
  if (i < 0) return false;
  const [gone] = r.members.splice(i, 1);
  if (r.hostId === playerId) r.hostId = hostAfter(r, gone.seat) ?? '';
  return true;
}

/**
 * Members whose presence expired (and who joined longer ago than the presence TTL) leave the room. While a match runs, its human
 * seats stay members until it ends (unless every member is gone): a page that went quiet (a frozen tab, a starved main thread) may
 * still run the match, and it must still reach the lobby to learn its host term; the match itself already handles a seat that went
 * quiet (a drone takes it over, a silent host is reported). Leaving (LEAVE RACE, a closing tab's beacon) still removes it at once.
 */
async function stale(ctx: Ctx, r: Room): Promise<string[]> {
  if (r.members.length === 0) return [];
  const pres = await ctx.store.mget(r.members.map((m) => presKey(r.id, m.playerId)));
  const grace = ctx.config.presenceTtlSec * 1000;
  const gone = r.members.filter((m, i) => !pres[i] && ctx.now() - m.joinedAt > grace).map((m) => m.playerId);
  if (gone.length === r.members.length || r.phase !== 'racing' || !r.match) return gone;
  const seated = new Set(
    r.match.seats.filter((x) => x.kind === 'human' && x.playerId).map((x) => x.playerId),
  );
  return gone.filter((p) => !seated.has(p));
}

/** A member's page touched the lobby now: its presence (and the time it was last seen, the host-lost arbiter's liveness). */
export async function touchPresence(ctx: Ctx, roomId: string, playerId: string): Promise<void> {
  await ctx.store.set(presKey(roomId, playerId), String(ctx.now()), ctx.config.presenceTtlSec);
}

/** Whether a member's page touched the lobby within hostLiveMs. */
async function seenLately(ctx: Ctx, roomId: string, playerId: string): Promise<boolean> {
  const raw = await ctx.store.get(presKey(roomId, playerId));
  const t = raw === null ? NaN : Number(raw);
  return Number.isFinite(t) && ctx.now() - t < ctx.config.hostLiveMs;
}

interface MutateResult<T> {
  room: Room | null;
  value: T;
}

/**
 * Optimistic update: fn mutates the room (or returns 'delete'); retried on concurrent writes.
 * Stale members are reaped first. Side effects (index, code TTL, player pointers) follow the write.
 */
async function mutate<T>(ctx: Ctx, id: string, fn: (r: Room) => T): Promise<MutateResult<T>> {
  for (let attempt = 0; attempt < 12; attempt++) {
    const { raw, room } = await loadRaw(ctx, id);
    const before = room.members.map((m) => m.playerId);
    for (const p of await stale(ctx, room)) removeMember(room, p);
    const value = fn(room);
    room.updatedAt = Math.max(ctx.now(), room.updatedAt + 1);
    const empty = room.members.length === 0;
    const ok = await ctx.store.cas(
      roomKey(id),
      raw,
      empty ? null : JSON.stringify(room),
      ctx.config.roomTtlSec,
    );
    if (!ok) {
      await ctx.sleep(5 + Math.floor(Math.random() * 20 * (attempt + 1)));
      continue;
    }
    const after = new Set(room.members.map((m) => m.playerId));
    const ops: StoreOp[] = [];
    for (const p of before) if (!after.has(p)) ops.push({ op: 'del', key: presKey(id, p) });
    if (empty) {
      ops.push({ op: 'del', key: codeKey(room.code) }, { op: 'zrem', key: INDEX, member: id });
    } else {
      ops.push({ op: 'expire', key: codeKey(room.code), ttlSec: ctx.config.roomTtlSec });
      if (room.visibility === 'public') ops.push({ op: 'zadd', key: INDEX, score: ctx.now(), member: id });
      else ops.push({ op: 'zrem', key: INDEX, member: id });
    }
    await ctx.store.batch(ops);
    // Player pointers of people who left; a stale pointer is harmless (checked on use), so best effort.
    await Promise.all(before.filter((p) => !after.has(p)).map((p) => clearPointer(ctx, p, id)));
    return { room: empty ? null : room, value };
  }
  throw new HttpError(503, 'busy', 'room is busy, try again');
}

async function clearPointer(ctx: Ctx, playerId: string, roomIdWas: string) {
  const raw = await ctx.store.get(plKey(playerId));
  if (raw && (JSON.parse(raw) as { roomId: string }).roomId === roomIdWas)
    await ctx.store.cas(plKey(playerId), raw, null, 1);
}

async function enter(ctx: Ctx, r: Room, playerId: string) {
  await ctx.store.batch([
    {
      op: 'set',
      key: plKey(playerId),
      value: JSON.stringify({ roomId: r.id, code: r.code, pub: r.visibility === 'public' }),
      ttlSec: ctx.config.roomTtlSec,
    },
    { op: 'set', key: presKey(r.id, playerId), value: String(ctx.now()), ttlSec: ctx.config.presenceTtlSec },
  ]);
}

export async function currentRoomOf(ctx: Ctx, playerId: string): Promise<string | null> {
  const raw = await ctx.store.get(plKey(playerId));
  return raw ? (JSON.parse(raw) as { roomId: string }).roomId : null;
}

function memberOf(r: Room, playerId: string): Member {
  const m = r.members.find((x) => x.playerId === playerId);
  if (!m) throw forbidden('not_member', 'you are not in this room');
  return m;
}
function requireHost(r: Room, playerId: string) {
  memberOf(r, playerId);
  if (r.hostId !== playerId) throw forbidden('not_host', 'only the room host can do that');
}
function requireLobby(r: Room) {
  if (r.phase !== 'lobby') throw conflict('race_in_progress', 'not while a race is running');
}

// ------------------------------------------------------------------ operations

export async function createRoom(
  ctx: Ctx,
  s: Session,
  body: Record<string, unknown>,
  ip?: string,
): Promise<Room> {
  await rateLimit(ctx, 'create', s.playerId);
  if (ip) await rateLimit(ctx, 'createIp', ip);
  const name =
    body.name === undefined
      ? `${s.name} ROOM`.slice(0, ROOM_NAME_MAX).trim()
      : cleanName(body.name, ROOM_NAME_MAX, 'room_name');
  const visibility = body.visibility === undefined ? 'public' : body.visibility;
  if (visibility !== 'public' && visibility !== 'private')
    throw bad('bad_visibility', 'visibility must be public or private');
  const settingsPatch =
    typeof body.settings === 'object' && body.settings ? (body.settings as Record<string, unknown>) : {};
  const settings = mergeSettings(DEFAULT_SETTINGS, settingsPatch);
  const reg = region(body.region);
  await leaveCurrent(ctx, s.playerId);

  const now = ctx.now();
  const id = roomId();
  let code = '';
  for (let i = 0; i < 8 && !code; i++) {
    const c = roomCode();
    if (await ctx.store.set(codeKey(c), id, ctx.config.roomTtlSec, { nx: true })) code = c;
  }
  if (!code) throw new HttpError(503, 'busy', 'could not allocate a room code');
  const room: Room = {
    v: 1,
    id,
    code,
    name,
    visibility,
    region: reg,
    compat: s.compat,
    hostId: s.playerId,
    createdAt: now,
    updatedAt: now,
    phase: 'lobby',
    raceNo: 0,
    settings,
    kicked: [],
    match: null,
    series: null,
    members: [
      {
        playerId: s.playerId,
        name: s.name,
        seat: 0,
        ready: false,
        rematch: false,
        car: 0,
        colour: 0,
        team: -1,
        joinedAt: now,
      },
    ],
  };
  await ctx.store.set(roomKey(id), JSON.stringify(room), ctx.config.roomTtlSec);
  if (visibility === 'public') await ctx.store.batch([{ op: 'zadd', key: INDEX, score: now, member: id }]);
  await enter(ctx, room, s.playerId);
  return room;
}

export async function resolveCode(ctx: Ctx, rawCode: unknown): Promise<string> {
  const code = normaliseCode(rawCode);
  const id = await ctx.store.get(codeKey(code));
  if (!id) throw notFound('code_not_found', 'no room with that code');
  return id;
}

/** Join by room id (public rooms, or private with the right code) or by code. Idempotent for members. */
export async function joinRoom(
  ctx: Ctx,
  s: Session,
  id: string,
  opts: { code?: unknown } = {},
): Promise<Room> {
  await rateLimit(ctx, 'mutate', s.playerId);
  const code = opts.code === undefined ? null : normaliseCode(opts.code);
  const cur = await currentRoomOf(ctx, s.playerId);
  if (cur && cur !== id) await leaveCurrent(ctx, s.playerId);
  const { room } = await mutate(ctx, id, (r) => {
    const existing = r.members.find((m) => m.playerId === s.playerId);
    if (existing) {
      existing.name = s.name;
      return;
    }
    if (r.kicked.includes(s.playerId)) throw forbidden('kicked', 'the host removed you from this room');
    if (r.visibility === 'private' && code !== r.code)
      throw forbidden('private_room', 'this room needs its code');
    if (r.compat !== s.compat)
      throw conflict('build_mismatch', 'your game build or ROM differs from this room');
    if (r.members.length >= r.settings.maxSeats) throw conflict('room_full', 'no free seat');
    const taken = new Set(r.members.map((m) => m.seat));
    let seat = 0;
    while (taken.has(seat)) seat++;
    r.members.push({
      playerId: s.playerId,
      name: s.name,
      seat,
      ready: false,
      rematch: false,
      car: 0,
      colour: 0,
      team: -1,
      joinedAt: ctx.now(),
    });
  });
  await enter(ctx, room!, s.playerId);
  return room!;
}

export async function leaveRoom(ctx: Ctx, s: Session, id: string): Promise<{ closed: boolean }> {
  const { room } = await mutate(ctx, id, (r) => {
    memberOf(r, s.playerId);
    removeMember(r, s.playerId);
  });
  await ctx.store.del(`sig:${id}:${s.playerId}`);
  return { closed: room === null };
}

async function leaveCurrent(ctx: Ctx, playerId: string) {
  const cur = await currentRoomOf(ctx, playerId);
  if (!cur) return;
  try {
    await mutate(ctx, cur, (r) => {
      removeMember(r, playerId);
    });
  } catch (e) {
    if (!(e instanceof HttpError && e.status === 404)) throw e;
  }
  await ctx.store.del(plKey(playerId));
}

export async function updateSettings(
  ctx: Ctx,
  s: Session,
  id: string,
  body: Record<string, unknown>,
): Promise<Room> {
  await rateLimit(ctx, 'mutate', s.playerId);
  const { room } = await mutate(ctx, id, (r) => {
    requireHost(r, s.playerId);
    requireLobby(r);
    const { name, visibility, region: reg, ...rest } = body;
    const settingsPatch =
      typeof rest.settings === 'object' && rest.settings ? (rest.settings as Record<string, unknown>) : rest;
    const next = mergeSettings(r.settings, settingsPatch);
    if (next.maxSeats < r.members.length)
      throw conflict('too_many_players', `${r.members.length} players are in the room`);
    // seats past the new maximum move down into free seats
    const taken = new Set(r.members.filter((m) => m.seat < next.maxSeats).map((m) => m.seat));
    for (const m of [...r.members].sort((a, b) => a.seat - b.seat)) {
      if (m.seat < next.maxSeats) continue;
      let seat = 0;
      while (taken.has(seat)) seat++;
      taken.add(seat);
      m.seat = seat;
    }
    if (name !== undefined) r.name = cleanName(name, ROOM_NAME_MAX, 'room_name');
    if (visibility !== undefined) {
      if (visibility !== 'public' && visibility !== 'private')
        throw bad('bad_visibility', 'visibility must be public or private');
      r.visibility = visibility;
    }
    if (reg !== undefined) r.region = region(reg);
    const changed = JSON.stringify(next) !== JSON.stringify(r.settings);
    r.settings = next;
    if (changed)
      for (const m of r.members) {
        m.ready = false;
        m.rematch = false;
      } // everyone re-confirms new settings
  });
  return room!;
}

export async function setReady(
  ctx: Ctx,
  s: Session,
  id: string,
  body: Record<string, unknown>,
): Promise<Room> {
  await rateLimit(ctx, 'mutate', s.playerId);
  const ready = body.ready === undefined ? true : bool(body.ready, 'ready');
  const car = body.car === undefined ? undefined : int(body.car, 0, MAX_CAR, 'car');
  const colour = body.colour === undefined ? undefined : int(body.colour, 0, MAX_COLOUR, 'colour');
  const team = body.team === undefined ? undefined : int(body.team, -1, MAX_TEAM, 'team');
  const { room } = await mutate(ctx, id, (r) => {
    const m = memberOf(r, s.playerId);
    m.ready = ready;
    if (!ready) m.rematch = false;
    if (car !== undefined) m.car = car;
    if (colour !== undefined) m.colour = colour;
    if (team !== undefined) m.team = team;
  });
  return room!;
}

export async function kick(ctx: Ctx, s: Session, id: string, body: Record<string, unknown>): Promise<Room> {
  await rateLimit(ctx, 'mutate', s.playerId);
  const target = body.playerId;
  if (typeof target !== 'string') throw bad('bad_player', 'playerId required');
  if (target === s.playerId) throw bad('bad_player', 'use leave to leave your own room');
  const { room } = await mutate(ctx, id, (r) => {
    requireHost(r, s.playerId);
    memberOf(r, target);
    removeMember(r, target);
    r.kicked = [...r.kicked.filter((k) => k !== target), target].slice(-64);
  });
  await ctx.store.del(`sig:${id}:${target}`);
  return room!;
}

export async function transferHost(
  ctx: Ctx,
  s: Session,
  id: string,
  body: Record<string, unknown>,
): Promise<Room> {
  await rateLimit(ctx, 'mutate', s.playerId);
  const target = body.playerId;
  if (typeof target !== 'string') throw bad('bad_player', 'playerId required');
  const { room } = await mutate(ctx, id, (r) => {
    requireHost(r, s.playerId);
    memberOf(r, target);
    r.hostId = target;
  });
  return room!;
}

function buildMatch(ctx: Ctx, r: Room): MatchRequest {
  const st = r.settings;
  const ai = MODES[st.mode].ai && st.aiFill;
  const seats: MatchSeat[] = [];
  for (let seat = 0; seat < st.maxSeats; seat++) {
    const m = r.members.find((x) => x.seat === seat);
    if (m)
      seats.push({
        seat,
        kind: 'human',
        playerId: m.playerId,
        name: m.name,
        car: m.car,
        colour: m.colour,
        team: m.team ?? -1,
      });
    else seats.push({ seat, kind: ai ? 'ai' : 'empty' });
  }
  const hostSeat = memberOf(r, r.hostId).seat;
  const series = st.mode === 'circuit' ? r.series : null;
  return {
    v: 1,
    matchId: matchId(),
    roomId: r.id,
    raceNo: r.raceNo,
    mode: st.mode,
    track: st.track,
    laps: st.laps,
    aiLevel: st.aiLevel,
    catchUp: st.catchUp,
    teams: st.teams,
    points: st.points,
    minutes: st.minutes,
    seed: series ? series.seed : seed32(),
    seatCount: st.maxSeats,
    seats,
    hostSeat,
    migrationOrder: buildMigrationOrder(
      seats.map((x) => x.kind),
      hostSeat,
    ),
    aiTakeover: MODES[st.mode].ai,
    startAt: ctx.now() + ctx.config.startDelayMs,
    startTick: 0,
    inputDelay: 2,
    compat: r.compat,
    circuitRace: series ? series.circuitRace : 0,
    standings: series ? [...series.standings] : new Array<number>(st.maxSeats).fill(0),
  };
}

function minHumans(r: Room): number {
  return MODES[r.settings.mode].ai && r.settings.aiFill ? 1 : 2;
}

function begin(ctx: Ctx, r: Room) {
  if (r.members.length < minHumans(r))
    throw conflict('not_enough_players', `needs at least ${minHumans(r)} players`);
  if (r.settings.mode !== 'circuit') r.series = null;
  else if (!r.series || r.series.over)
    r.series = {
      seed: seed32(),
      circuitRace: 0,
      races: 0,
      standings: new Array<number>(r.settings.maxSeats).fill(0),
      history: [],
      over: false,
    };
  r.raceNo += 1;
  r.phase = 'racing';
  r.match = buildMatch(ctx, r);
  r.hostTerm = initialHostTerm(r.match.hostSeat);
  for (const m of r.members) {
    m.ready = false;
    m.rematch = false;
  }
}

/** Host starts the race once every other player is READY. Produces the match request. */
export async function startRace(ctx: Ctx, s: Session, id: string): Promise<Room> {
  await rateLimit(ctx, 'mutate', s.playerId);
  const { room } = await mutate(ctx, id, (r) => {
    requireHost(r, s.playerId);
    requireLobby(r);
    const waiting = r.members.filter((m) => m.playerId !== r.hostId && !m.ready).map((m) => m.name);
    if (waiting.length) throw conflict('not_ready', `waiting for ${waiting.join(', ')}`);
    begin(ctx, r);
  });
  return room!;
}

/** The host's finish report, checked: the places of this race's seats */
function raceResults(r: Room, body: Record<string, unknown>): RaceResults | null {
  const res = body.results as RaceResults | undefined;
  if (res === undefined || res === null) return null;
  if (typeof res !== 'object' || !Array.isArray(res.places) || res.places.length > MAX_SEATS)
    throw bad('bad_results', 'results.places required');
  if (res.raceNo !== r.raceNo)
    throw conflict('stale_results', `results of race ${res.raceNo}, race ${r.raceNo} is running`);
  const seatCount = r.match ? r.match.seatCount : r.settings.maxSeats;
  for (const p of res.places)
    if (
      !Number.isInteger(p?.seat) ||
      p.seat < -1 ||
      p.seat >= seatCount ||
      !Number.isInteger(p.score) ||
      p.score < 0 ||
      p.score > 9_999_999 // stunt scores run into the thousands; battle kills and circuit points are small
    )
      throw bad('bad_results', 'a place needs a seat and a score');
  if (
    res.circuitRaces !== undefined &&
    (!Number.isInteger(res.circuitRaces) || res.circuitRaces < 0 || res.circuitRaces > 24)
  )
    throw bad('bad_results', 'circuitRaces is 0-24');
  return res;
}

/** A circuit race's points into the series; true when the series has another race */
function seriesAdd(r: Room, res: RaceResults | null): boolean {
  const series = r.series;
  if (!series || series.over) return false;
  if (!res) {
    series.over = true; // the host ended the race without results: the series stops here
    return false;
  }
  const points = new Array<number>(series.standings.length).fill(0);
  for (const p of res.places) if (p.seat >= 0 && p.seat < points.length) points[p.seat] += p.score;
  for (let s = 0; s < points.length; s++) series.standings[s] += points[s];
  series.history.push(points);
  if (res.circuitRaces) series.races = res.circuitRaces;
  series.circuitRace += 1;
  series.over = series.races > 0 ? series.circuitRace >= series.races : true;
  return !series.over;
}

/**
 * The race is over (host only; body.results: the host's finish report). Back to the lobby (settings may change, ready flags reset); a
 * circuit series with races left goes straight on to its next race, with the standings so far.
 */
export async function finishRace(
  ctx: Ctx,
  s: Session,
  id: string,
  body: Record<string, unknown> = {},
): Promise<Room> {
  await rateLimit(ctx, 'mutate', s.playerId);
  const { room } = await mutate(ctx, id, (r) => {
    requireHost(r, s.playerId);
    if (r.phase !== 'racing') throw conflict('not_racing', 'no race is running');
    const res = raceResults(r, body);
    if (r.match?.mode === 'circuit' && seriesAdd(r, res) && r.members.length >= minHumans(r)) {
      begin(ctx, r);
      return;
    }
    if (r.series && !r.series.over) r.series.over = true; // too few players left for the next race
    r.phase = 'lobby';
    r.match = null;
    r.hostTerm = null;
    for (const m of r.members) {
      m.ready = false;
      m.rematch = false;
    }
  });
  return room!;
}

export interface HostTermView {
  matchId: string;
  term: number;
  hostSeat: number;
  /** The term's timeline resumes after the old host's ticks up to here (lib/protocol/host-term.ts HostTermSignal). */
  resumeAt: number;
  /**
   * Only in a host-lost answer: the reported host still talks to the lobby, so the report did not count as it would against a host
   * gone quiet (lib/protocol/host-term.ts): the reporter's link to the host is the likelier fault, and it asks the host for a new one.
   */
  hostLive?: boolean;
}

/** The running match's host term as the peers see it, or null in the lobby. */
export function hostTermView(r: Room): HostTermView | null {
  if (r.phase !== 'racing' || !r.match) return null;
  const t = r.hostTerm ?? initialHostTerm(r.match.hostSeat);
  return { matchId: r.match.matchId, term: t.term, hostSeat: t.hostSeat, resumeAt: resumePoint(t) };
}

/**
 * A peer has not heard from its match's host for hostTimeoutMs (POST /api/rooms/:id/host-lost {matchId, term,
 * hostSeat, humans, next}). When a majority of the other human seats have said so (lib/protocol/host-term.ts) the term moves:
 * the timeline goes to the first reporter after the old host in the migration order, the room's host with it, and every
 * member's signal mailbox gets the new term ('host'), so the peers re-signal to the new host. The term carries resumeAt,
 * the newest canonical tick any reporter holds: a later report against the old host that holds more raises it, and the
 * members get the term again with it. The answer is the term as it stands, which is also how a peer on an old term
 * learns the current one.
 */
export async function reportHostLost(
  ctx: Ctx,
  s: Session,
  id: string,
  body: Record<string, unknown>,
): Promise<HostTermView> {
  await rateLimit(ctx, 'mutate', s.playerId);
  const { matchId: mid, term, hostSeat, humans } = body;
  const next = body.next ?? 0;
  if (typeof mid !== 'string' || !Number.isInteger(term) || !Number.isInteger(hostSeat))
    throw bad('bad_report', 'matchId, term and hostSeat are required');
  if (!Number.isInteger(next) || (next as number) < 0) throw bad('bad_report', 'next must be a tick count');
  if (!Array.isArray(humans) || humans.length > MAX_SEATS || !humans.every((x) => Number.isInteger(x)))
    throw bad('bad_report', 'humans must be a list of seats');
  // whether the lobby still sees the reported host's page (read before the mutation: the store is not read inside it)
  const before = await getRoom(ctx, id);
  const hostPlayer =
    before.phase === 'racing' &&
    before.match &&
    before.hostTerm &&
    before.hostTerm.term === term &&
    before.hostTerm.hostSeat === hostSeat
      ? before.match.seats.find((x) => x.seat === hostSeat)?.playerId
      : undefined;
  const hostLive =
    !!hostPlayer &&
    before.members.some((m) => m.playerId === hostPlayer) &&
    (await seenLately(ctx, id, hostPlayer));
  let moved: HostTermState | null = null;
  const { room, value } = await mutate(ctx, id, (r): HostTermView => {
    const me = memberOf(r, s.playerId);
    if (r.phase !== 'racing' || !r.match || r.match.matchId !== mid || !r.hostTerm)
      throw conflict('not_racing', 'that match is not running');
    const seat = r.match.seats.find((x) => x.playerId === s.playerId && x.kind === 'human')?.seat;
    if (seat === undefined || seat !== me.seat)
      throw forbidden('not_in_match', 'you have no seat in this match');
    const res = takeHostLostReport(
      r.hostTerm,
      {
        seat,
        term: term as number,
        hostSeat: hostSeat as number,
        humans: humans as number[],
        next: next as number,
      },
      r.match.migrationOrder,
      ctx.now(),
      hostLive,
    );
    r.hostTerm = res.state;
    if (res.changed || res.resumeRaised) moved = res.state;
    if (res.changed) {
      const newHost = r.match.seats.find((x) => x.seat === res.state.hostSeat)?.playerId;
      if (newHost && r.members.some((m) => m.playerId === newHost)) r.hostId = newHost;
    }
    const view = hostTermView(r)!;
    return hostLive && !res.changed ? { ...view, hostLive: true } : view;
  });
  const changed = moved as HostTermState | null;
  if (room && changed) {
    const last = changed.history[changed.history.length - 1];
    await pushLobbySignal(
      ctx,
      id,
      room.members.map((m) => m.playerId),
      'host',
      JSON.stringify({
        matchId: value.matchId,
        term: changed.term,
        hostSeat: changed.hostSeat,
        from: last.from,
        resumeAt: last.resumeAt,
      }),
    );
  }
  return value;
}

/**
 * REMATCH? vote (any member, in the lobby after a race): when every player in the room has voted, the next
 * race starts with the same settings without waiting for the host.
 */
export async function voteRematch(ctx: Ctx, s: Session, id: string): Promise<Room> {
  await rateLimit(ctx, 'mutate', s.playerId);
  const { room } = await mutate(ctx, id, (r) => {
    const m = memberOf(r, s.playerId);
    requireLobby(r);
    if (r.raceNo === 0) throw conflict('no_previous_race', 'rematch is offered after a race');
    m.rematch = true;
    m.ready = true;
    if (r.members.every((x) => x.rematch) && r.members.length >= minHumans(r)) begin(ctx, r);
  });
  return room!;
}

/** Presence ping (every ~15 s from each member): keeps the seat, the room and its listing alive. */
export async function heartbeat(ctx: Ctx, s: Session, id: string): Promise<{ ok: true }> {
  checkRoomId(id);
  const raw = await ctx.store.get(plKey(s.playerId));
  const pl = raw ? (JSON.parse(raw) as { roomId: string; code: string; pub: boolean }) : null;
  if (!pl || pl.roomId !== id) throw forbidden('not_member', 'you are not in this room');
  const ttl = ctx.config.roomTtlSec;
  const ops: StoreOp[] = [
    { op: 'set', key: presKey(id, s.playerId), value: String(ctx.now()), ttlSec: ctx.config.presenceTtlSec },
    { op: 'expire', key: roomKey(id), ttlSec: ttl },
    { op: 'expire', key: codeKey(pl.code), ttlSec: ttl },
    { op: 'expire', key: plKey(s.playerId), ttlSec: ttl },
  ];
  if (pl.pub) ops.push({ op: 'zadd', key: INDEX, score: ctx.now(), member: id });
  await ctx.store.batch(ops);
  return { ok: true };
}

/**
 * Room for a reader: public rooms for anyone; private rooms for members or with ?code=. A member's read also
 * counts as a heartbeat, and stale members are reaped when there are any.
 */
export async function readRoom(ctx: Ctx, s: Session | null, id: string, code: string | null): Promise<Room> {
  let room = await getRoom(ctx, id);
  const isMember = !!s && room.members.some((m) => m.playerId === s.playerId);
  if (room.visibility === 'private' && !isMember && (code === null || normaliseCode(code) !== room.code)) {
    throw notFound('room_not_found', 'no such room');
  }
  if (isMember) await ctx.store.set(presKey(id, s.playerId), String(ctx.now()), ctx.config.presenceTtlSec);
  if ((await stale(ctx, room)).length) {
    const res = await mutate(ctx, id, () => undefined);
    if (!res.room) throw notFound('room_not_found', 'the room closed');
    room = res.room;
  }
  return room;
}

export interface ListFilter {
  mode?: Mode;
  track?: number;
  region?: Region;
  freeSeats?: boolean;
  compat?: string;
  limit: number;
}

export function parseListFilter(q: URLSearchParams): ListFilter {
  const f: ListFilter = { limit: 50 };
  const mode = q.get('mode');
  if (mode) {
    if (!Object.hasOwn(MODES, mode)) throw bad('bad_mode', 'unknown mode');
    f.mode = mode as Mode;
  }
  const track = q.get('track');
  if (track !== null && track !== '') f.track = int(Number(track), 0, 15, 'track');
  const reg = q.get('region');
  if (reg) f.region = region(reg);
  const free = q.get('freeSeats') ?? q.get('free');
  if (free !== null) f.freeSeats = free === '1' || free === 'true';
  const compat = q.get('compat');
  if (compat) f.compat = compat.slice(0, 200);
  const limit = q.get('limit');
  if (limit) f.limit = int(Number(limit), 1, 100, 'limit');
  return f;
}

/** Public rooms with a member seen lately, filtered, waiting rooms first, then fuller rooms first; of one name, the newest first. */
export async function listRooms(ctx: Ctx, f: ListFilter): Promise<RoomSummary[]> {
  const cacheKey = `list:${JSON.stringify(f)}`;
  const hit = ctx.cache.get(cacheKey);
  if (hit && ctx.now() - hit.at < ctx.config.listCacheMs) return hit.value as RoomSummary[];
  const rooms = await activeRooms(ctx);
  const out = rooms
    .filter((r) => r.visibility === 'public')
    .filter((r) => !f.mode || r.settings.mode === f.mode)
    .filter((r) => f.track === undefined || r.settings.track === f.track)
    .filter((r) => !f.region || r.region === f.region)
    .filter((r) => !f.freeSeats || r.members.length < r.settings.maxSeats)
    .filter((r) => !f.compat || r.compat === f.compat)
    .sort(
      (a, b) =>
        (a.phase === b.phase ? 0 : a.phase === 'lobby' ? -1 : 1) ||
        b.members.length - a.members.length ||
        b.updatedAt - a.updatedAt,
    );
  const shown = newestOfNameFirst(out).slice(0, f.limit).map(summary);
  ctx.cache.set(cacheKey, { at: ctx.now(), value: shown });
  if (ctx.cache.size > 200) ctx.cache.delete(ctx.cache.keys().next().value as string);
  return shown;
}

async function activeRooms(ctx: Ctx): Promise<Room[]> {
  const now = ctx.now();
  // a listed room had a heartbeat or write within two presence periods
  const ids = await ctx.store.zrangeDesc(
    INDEX,
    now - 2 * ctx.config.presenceTtlSec * 1000,
    Number.MAX_SAFE_INTEGER,
    300,
  );
  if (Math.random() < 0.05) await ctx.store.zremBelow(INDEX, now - ctx.config.roomTtlSec * 1000);
  if (ids.length === 0) return [];
  const raws = await ctx.store.mget(ids.map(roomKey));
  const gone = ids.filter((_, i) => !raws[i]);
  if (gone.length) await ctx.store.batch(gone.map((member) => ({ op: 'zrem' as const, key: INDEX, member })));
  const rooms = raws.filter((x): x is string => !!x).map((x) => JSON.parse(x) as Room);
  // the members' presence, all rooms in one read: when each was last seen (null: expired)
  const seen = await lastSeen(ctx, rooms);
  const live: Room[] = [];
  const abandoned: Room[] = [];
  rooms.forEach((r, i) => {
    const times = seen[i];
    if (times.some((t) => t !== null && now - t <= ctx.config.liveSeenSec * 1000)) live.push(r);
    else if (
      r.members.every((m, k) => times[k] === null && now - m.joinedAt > ctx.config.presenceTtlSec * 1000)
    )
      abandoned.push(r);
  });
  // every member gone: the room closes now (mutate reaps the stale members; an empty room is deleted with its code and index entry)
  for (const r of abandoned) {
    try {
      await mutate(ctx, r.id, () => undefined);
    } catch (e) {
      if (!(e instanceof HttpError && (e.status === 404 || e.status === 503))) throw e;
    }
  }
  return live;
}

/** Per room, per member: when the member was last seen (ms), or null when the presence expired. */
async function lastSeen(ctx: Ctx, rooms: Room[]): Promise<(number | null)[][]> {
  const keys = rooms.flatMap((r) => r.members.map((m) => presKey(r.id, m.playerId)));
  const values = keys.length ? await ctx.store.mget(keys) : [];
  let k = 0;
  return rooms.map((r) =>
    r.members.map(() => {
      const v = values[k++];
      if (v === null || v === undefined) return null;
      const t = Number(v);
      return Number.isFinite(t) && t > 1 ? t : ctx.now(); // a presence written before it carried a time: seen now
    }),
  );
}

/** Rooms of the same name in the list's order, the newest of each name first (each name keeps the places its rooms had). */
export function newestOfNameFirst<T extends { name: string; createdAt: number }>(rooms: T[]): T[] {
  const byName = new Map<string, T[]>();
  for (const r of rooms) byName.set(r.name, [...(byName.get(r.name) ?? []), r]);
  for (const group of byName.values()) group.sort((a, b) => b.createdAt - a.createdAt);
  const taken = new Map<string, number>();
  return rooms.map((r) => {
    const k = taken.get(r.name) ?? 0;
    taken.set(r.name, k + 1);
    return byName.get(r.name)![k];
  });
}

/**
 * Quick match: join the best public room in the lobby phase that matches the filters and has a free seat
 * (fullest first, so rooms fill up), else create a public room with those settings.
 */
export async function quickMatch(
  ctx: Ctx,
  s: Session,
  body: Record<string, unknown>,
  ip?: string,
): Promise<{ room: Room; created: boolean }> {
  const patch: Record<string, unknown> = {};
  if (body.mode !== undefined) patch.mode = body.mode;
  if (body.track !== undefined) patch.track = body.track;
  const wanted = mergeSettings(DEFAULT_SETTINGS, patch);
  const reg = body.region === undefined ? undefined : region(body.region);
  const candidates = (await activeRooms(ctx))
    .filter((r) => r.visibility === 'public' && r.phase === 'lobby' && r.compat === s.compat)
    .filter((r) => body.mode === undefined || r.settings.mode === wanted.mode)
    .filter((r) => body.track === undefined || r.settings.track === wanted.track)
    .filter((r) => !reg || r.region === reg)
    .filter((r) => r.members.length < r.settings.maxSeats && !r.kicked.includes(s.playerId))
    .sort((a, b) => b.members.length - a.members.length || b.updatedAt - a.updatedAt);
  for (const c of candidates.slice(0, 8)) {
    try {
      return { room: await joinRoom(ctx, s, c.id), created: false };
    } catch (e) {
      if (e instanceof HttpError && (e.status === 409 || e.status === 403 || e.status === 404)) continue; // filled up / closed meanwhile
      throw e;
    }
  }
  const room = await createRoom(
    ctx,
    s,
    {
      name: 'QUICK MATCH',
      visibility: 'public',
      region: reg,
      settings: patch,
    },
    ip,
  );
  return { room, created: true };
}
