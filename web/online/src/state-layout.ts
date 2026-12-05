/**
 * The C byte layout of the ONLINE screens' contract (game/boot/online_link.h), for the Wasm build: the web host
 * writes an OnlineState into linear memory and hands it to online_link_publish, and reads the OnlineActions
 * the screens posted (online_link_take_action) back out.
 *
 * The layout is computed from a schema with C's natural alignment (int32 and uint32 on 4 bytes, char arrays
 * on 1, a struct on its widest member, its size rounded up to that), which is what clang gives on wasm32 and on
 * arm64/x86-64 for these structs. Little-endian. Strings are written NUL-padded and truncated so the last
 * byte is always NUL. test/state-layout.test.ts compares every offset with the real compiler.
 */
import {
  ONLINE_CODE_LEN,
  ONLINE_ID_LEN,
  ONLINE_MAX_ROOMS,
  ONLINE_MAX_SEATS,
  ONLINE_PLAYER_NAME,
  ONLINE_REGION_NAME,
  ONLINE_ROOM_NAME,
  ONLINE_STATUS_LEN,
  emptyRoomSummary,
  type OnlineAction,
  type OnlineMatch,
  type OnlineResults,
  type OnlineState,
} from './online-types.js';

export type FieldType =
  | { kind: 'i32' }
  | { kind: 'u32' }
  | { kind: 'chars'; length: number }
  | { kind: 'struct'; def: StructDef }
  | { kind: 'array'; of: FieldType; count: number };

export interface StructDef {
  /** The C type name (or, for an anonymous struct, a descriptive one). */
  name: string;
  fields: [string, FieldType][];
}

const i32: FieldType = { kind: 'i32' };
const u32: FieldType = { kind: 'u32' };
const chars = (length: number): FieldType => ({ kind: 'chars', length });
const struct = (def: StructDef): FieldType => ({ kind: 'struct', def });
const array = (of: FieldType, count: number): FieldType => ({ kind: 'array', of, count });

export const SETTINGS_DEF: StructDef = {
  name: 'OnlineSettings',
  fields: [
    'mode',
    'track',
    'laps',
    'max_seats',
    'ai_fill',
    'ai_level',
    'catch_up',
    'teams',
    'points',
    'minutes',
  ].map((n) => [n, i32] as [string, FieldType]),
};

export const ROOM_SUMMARY_DEF: StructDef = {
  name: 'OnlineRoomSummary',
  fields: [
    ['id', chars(ONLINE_ID_LEN)],
    ['name', chars(ONLINE_ROOM_NAME)],
    ['host_name', chars(ONLINE_PLAYER_NAME)],
    ['mode', i32],
    ['track', i32],
    ['laps', i32],
    ['ai_fill', i32],
    ['region', i32],
    ['players', i32],
    ['max_seats', i32],
    ['phase', i32],
    ['ping_ms', i32],
  ],
};

export const SEAT_DEF: StructDef = {
  name: 'OnlineSeat',
  fields: [
    ['kind', i32],
    ['player_id', chars(ONLINE_ID_LEN)],
    ['name', chars(ONLINE_PLAYER_NAME)],
    ['car', i32],
    ['colour', i32],
    ['ready', i32],
    ['is_host', i32],
    ['is_you', i32],
    ['team', i32],
  ],
};

export const ROOM_DEF: StructDef = {
  name: 'OnlineRoomState',
  fields: [
    ['in_room', i32],
    ['id', chars(ONLINE_ID_LEN)],
    ['code', chars(ONLINE_CODE_LEN)],
    ['name', chars(ONLINE_ROOM_NAME)],
    ['is_private', i32],
    ['region', i32],
    ['phase', i32],
    ['race_no', i32],
    ['settings', struct(SETTINGS_DEF)],
    ['seats', array(struct(SEAT_DEF), ONLINE_MAX_SEATS)],
    ['your_seat', i32],
    ['you_are_host', i32],
    ['humans', i32],
    ['race_seats', i32],
    ['race_ms', i32],
  ],
};

export const MATCH_DEF: StructDef = {
  name: 'OnlineMatch',
  fields: [
    ['valid', i32],
    ['match_id', chars(ONLINE_ID_LEN)],
    ['race_no', i32],
    ['mode', i32],
    ['track', i32],
    ['laps', i32],
    ['ai_level', i32],
    ['catch_up', i32],
    ['teams', i32],
    ['points', i32],
    ['minutes', i32],
    ['seed', u32],
    ['seat_count', i32],
    ['host_seat', i32],
    ['your_seat', i32],
    ['input_delay', i32],
    ['start_in_ms', i32],
    ['seats', array(struct(SEAT_DEF), ONLINE_MAX_SEATS)],
    ['circuit_race', i32],
    ['standings', array(i32, ONLINE_MAX_SEATS)],
  ],
};

export const RESULT_PLACE_DEF: StructDef = {
  name: 'OnlineResults.places',
  fields: [
    ['seat', i32],
    ['kind', i32],
    ['name', chars(ONLINE_PLAYER_NAME)],
    ['time_ms', i32],
    ['score', i32],
  ],
};

export const RESULTS_DEF: StructDef = {
  name: 'OnlineResults',
  fields: [
    ['valid', i32],
    ['race_no', i32],
    ['count', i32],
    ['places', array(struct(RESULT_PLACE_DEF), ONLINE_MAX_SEATS)],
    ['circuit_races', i32],
  ],
};

export const STATE_DEF: StructDef = {
  name: 'OnlineState',
  fields: [
    ['serial', u32],
    ['connection', i32],
    ['player_name', chars(ONLINE_PLAYER_NAME)],
    ['region_name', chars(ONLINE_REGION_NAME)],
    ['status', chars(ONLINE_STATUS_LEN)],
    ['busy', i32],
    ['room_count', i32],
    ['rooms', array(struct(ROOM_SUMMARY_DEF), ONLINE_MAX_ROOMS)],
    ['room', struct(ROOM_DEF)],
    ['match', struct(MATCH_DEF)],
    ['results', struct(RESULTS_DEF)],
  ],
};

export const ACTION_DEF: StructDef = {
  name: 'OnlineAction',
  fields: [
    ['kind', i32],
    ['value', i32],
    ['value2', i32],
    ['filter_mode', i32],
    ['filter_region', i32],
    ['is_private', i32],
    ['region', i32],
    ['settings', struct(SETTINGS_DEF)],
    ['text', chars(ONLINE_ROOM_NAME)],
    ['room_id', chars(ONLINE_ID_LEN)],
    ['team', i32],
  ],
};

// ------------------------------------------------------------------ sizes and offsets

export function alignOf(t: FieldType): number {
  switch (t.kind) {
    case 'i32':
    case 'u32':
      return 4;
    case 'chars':
      return 1;
    case 'array':
      return alignOf(t.of);
    case 'struct':
      return Math.max(1, ...t.def.fields.map(([, f]) => alignOf(f)));
  }
}

export function sizeOf(t: FieldType): number {
  switch (t.kind) {
    case 'i32':
    case 'u32':
      return 4;
    case 'chars':
      return t.length;
    case 'array':
      return sizeOf(t.of) * t.count;
    case 'struct': {
      let off = 0;
      for (const [, f] of t.def.fields) off = roundUp(off, alignOf(f)) + sizeOf(f);
      return roundUp(off, alignOf(t));
    }
  }
}

/** Offset of every top-level field of a struct. */
export function fieldOffsets(def: StructDef): Map<string, number> {
  const out = new Map<string, number>();
  let off = 0;
  for (const [name, f] of def.fields) {
    off = roundUp(off, alignOf(f));
    out.set(name, off);
    off += sizeOf(f);
  }
  return out;
}

const roundUp = (n: number, a: number) => Math.ceil(n / a) * a;

export const STATE_SIZE = sizeOf(struct(STATE_DEF));
export const ACTION_SIZE = sizeOf(struct(ACTION_DEF));

// ------------------------------------------------------------------ encode / decode

const ascii = new TextEncoder();
const asciiDecoder = new TextDecoder('latin1');

function write(view: DataView, at: number, t: FieldType, value: unknown, path: string): void {
  switch (t.kind) {
    case 'i32':
      view.setInt32(at, Number(value ?? 0) | 0, true);
      return;
    case 'u32':
      view.setUint32(at, Number(value ?? 0) >>> 0, true);
      return;
    case 'chars': {
      const bytes = ascii.encode(String(value ?? ''));
      const n = Math.min(bytes.length, t.length - 1);
      for (let i = 0; i < t.length; i++) view.setUint8(at + i, i < n ? bytes[i] : 0);
      return;
    }
    case 'array': {
      const list = (value ?? []) as unknown[];
      if (list.length > t.count)
        throw new Error(`${path}: ${list.length} entries, the C array holds ${t.count}`);
      const step = sizeOf(t.of);
      for (let i = 0; i < t.count; i++)
        write(view, at + i * step, t.of, list[i] ?? blankOf(t.of), `${path}[${i}]`);
      return;
    }
    case 'struct': {
      const obj = (value ?? {}) as Record<string, unknown>;
      const offs = fieldOffsets(t.def);
      for (const [name, f] of t.def.fields)
        write(view, at + offs.get(name)!, f, obj[name], `${path}.${name}`);
      return;
    }
  }
}

function read(view: DataView, at: number, t: FieldType): unknown {
  switch (t.kind) {
    case 'i32':
      return view.getInt32(at, true);
    case 'u32':
      return view.getUint32(at, true);
    case 'chars': {
      const bytes = new Uint8Array(view.buffer, view.byteOffset + at, t.length);
      const end = bytes.indexOf(0);
      return asciiDecoder.decode(bytes.subarray(0, end < 0 ? t.length : end));
    }
    case 'array': {
      const step = sizeOf(t.of);
      return Array.from({ length: t.count }, (_, i) => read(view, at + i * step, t.of));
    }
    case 'struct': {
      const offs = fieldOffsets(t.def);
      const obj: Record<string, unknown> = {};
      for (const [name, f] of t.def.fields) obj[name] = read(view, at + offs.get(name)!, f);
      return obj;
    }
  }
}

/** A zeroed value for array padding (room summaries carry ping -1 like an empty list row). */
function blankOf(t: FieldType): unknown {
  if (t.kind === 'struct' && t.def === ROOM_SUMMARY_DEF) return emptyRoomSummary();
  return undefined;
}

/** Write `value` as the C struct `def` into `out` at `offset` (other contracts' layouts: records-layout.ts). */
export function writeStruct(def: StructDef, value: unknown, out: Uint8Array, offset: number, path = def.name): void {
  const size = sizeOf(struct(def));
  write(new DataView(out.buffer, out.byteOffset + offset, size), 0, struct(def), value, path);
}

/** Read the C struct `def` from `bytes` at `offset`. */
export function readStruct(def: StructDef, bytes: Uint8Array, offset: number): unknown {
  return read(new DataView(bytes.buffer, bytes.byteOffset + offset, sizeOf(struct(def))), 0, struct(def));
}

/** Write `state` into `out` at `offset` in the C layout of OnlineState (STATE_SIZE bytes). */
export function encodeState(state: OnlineState, out = new Uint8Array(STATE_SIZE), offset = 0): Uint8Array {
  const view = new DataView(out.buffer, out.byteOffset + offset, STATE_SIZE);
  write(
    view,
    0,
    struct(STATE_DEF),
    {
      ...state,
      room_count: Math.min(state.rooms.length, ONLINE_MAX_ROOMS),
      rooms: state.rooms.slice(0, ONLINE_MAX_ROOMS),
    },
    'state',
  );
  return out;
}

export function decodeState(bytes: Uint8Array, offset = 0): OnlineState {
  const s = read(
    new DataView(bytes.buffer, bytes.byteOffset + offset, STATE_SIZE),
    0,
    struct(STATE_DEF),
  ) as OnlineState;
  s.rooms = s.rooms.slice(0, s.room_count);
  return s;
}

/** Read one OnlineAction (ACTION_SIZE bytes) the screens posted. */
export function decodeAction(bytes: Uint8Array, offset = 0): OnlineAction {
  return read(
    new DataView(bytes.buffer, bytes.byteOffset + offset, ACTION_SIZE),
    0,
    struct(ACTION_DEF),
  ) as OnlineAction;
}

export function encodeAction(
  action: OnlineAction,
  out = new Uint8Array(ACTION_SIZE),
  offset = 0,
): Uint8Array {
  write(
    new DataView(out.buffer, out.byteOffset + offset, ACTION_SIZE),
    0,
    struct(ACTION_DEF),
    action,
    'action',
  );
  return out;
}

/** Every leaf field as "path offset size", for comparing with the C compiler (arrays: element 0 and 1). */
export function layoutLines(def: StructDef, prefix = def.name, base = 0): string[] {
  const lines: string[] = [];
  const offs = fieldOffsets(def);
  for (const [name, f] of def.fields) {
    const at = base + offs.get(name)!;
    const path = `${prefix}.${name}`;
    lines.push(`${path} ${at} ${sizeOf(f)}`);
    if (f.kind === 'struct') lines.push(...layoutLines(f.def, path, at));
    if (f.kind === 'array' && f.of.kind === 'struct') {
      for (const i of [0, 1]) lines.push(...layoutLines(f.of.def, `${path}[${i}]`, at + i * sizeOf(f.of)));
    }
  }
  return lines;
}

export const MATCH_SIZE = sizeOf(struct(MATCH_DEF));
export const RESULTS_SIZE = sizeOf(struct(RESULTS_DEF));

/** Read the OnlineResults (RESULTS_SIZE bytes) a race left (gcb_match_results). */
export function decodeResults(bytes: Uint8Array, offset = 0): OnlineResults {
  return read(
    new DataView(bytes.buffer, bytes.byteOffset + offset, RESULTS_SIZE),
    0,
    struct(RESULTS_DEF),
  ) as OnlineResults;
}

/** Read one OnlineMatch (MATCH_SIZE bytes), e.g. the request the screens' countdown ended with. */
export function decodeMatch(bytes: Uint8Array, offset = 0): OnlineMatch {
  return read(new DataView(bytes.buffer, bytes.byteOffset + offset, MATCH_SIZE), 0, struct(MATCH_DEF)) as OnlineMatch;
}

/** Write an OnlineMatch (MATCH_SIZE bytes) in the C layout: a match request made by the host itself (tests, the solo rollback page). */
export function encodeMatch(match: OnlineMatch, out = new Uint8Array(MATCH_SIZE), offset = 0): Uint8Array {
  write(new DataView(out.buffer, out.byteOffset + offset, MATCH_SIZE), 0, struct(MATCH_DEF), match, 'match');
  return out;
}
