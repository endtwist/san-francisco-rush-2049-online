/**
 * The C byte layout of the records screens' contract (game/frontend/records_link.h), for the Wasm build: the web host
 * writes a RecordsState into linear memory and hands it to records_link_publish (web_records_publish), and reads the
 * RecordsActions the screens posted (web_records_take_action). Computed by state-layout.ts's schema rules (C's natural
 * alignment, little-endian, NUL-terminated char arrays); test/records-layout.test.ts compares every offset with the C
 * compiler.
 */
import { readStruct, sizeOf, writeStruct, type FieldType, type StructDef } from './state-layout.js';

export const RECORDS_ROWS = 10;
export const RECORDS_NAME_LEN = 16;
export const RECORDS_RUN_ID_LEN = 24;
export const RECORDS_MESSAGE_LEN = 48;

export enum RecordsMetric {
  Time = 0,
  Lap = 1,
  Stunt = 2,
}
export enum RecordsDirection {
  Forward = 0,
  Mirror = 1,
  Backward = 2,
}
export enum RecordsBoardStatus {
  None = 0,
  Loading = 1,
  Ready = 2,
  Error = 3,
}
export enum RecordsPostState {
  None = 0,
  Posting = 1,
  Posted = 2,
  Failed = 3,
  NotRanked = 4,
}
export enum RecordsConnection {
  Offline = 0,
  Connected = 1,
  Error = 2,
}
export enum RecordsActionKind {
  None = 0,
  ShowBoard = 1,
  RaceGhost = 2,
  /** TIME TRIAL: key (a race time board or a stunt board), value (the car), paint, run_id (the ghost's run; '' none). */
  Trial = 3,
}

export interface RecordsBoardKey {
  metric: RecordsMetric;
  track: number;
  direction: RecordsDirection;
}

export interface RecordsEntry {
  rank: number;
  name: string;
  value: number;
  car: number;
  ghost: number;
  run_id: string;
}

export interface RecordsPost {
  state: RecordsPostState;
  key: RecordsBoardKey;
  value: number;
  rank: number;
  improved: number;
  best: number;
  message: string;
  /** The run raced a ghost: its name and its result on `key`. */
  has_ghost: number;
  ghost_name: string;
  ghost_value: number;
}

export interface RecordsState {
  serial: number;
  connection: RecordsConnection;
  player_name: string;
  key: RecordsBoardKey;
  status: RecordsBoardStatus;
  message: string;
  total: number;
  count: number;
  entries: RecordsEntry[];
  has_you: number;
  you: RecordsEntry;
  board_run: number;
  post: RecordsPost;
  /** The host runs TIME TRIAL (RECORDS_ACT_TRIAL): the MAIN MENU offers it. */
  trials: number;
}

export interface RecordsAction {
  kind: RecordsActionKind;
  key: RecordsBoardKey;
  value: number;
  run_id: string;
  /** TRIAL: -1 the car's own paint, 0-2. */
  paint: number;
}

const i32: FieldType = { kind: 'i32' };
const u32: FieldType = { kind: 'u32' };
const chars = (length: number): FieldType => ({ kind: 'chars', length });
const struct = (def: StructDef): FieldType => ({ kind: 'struct', def });
const array = (of: FieldType, count: number): FieldType => ({ kind: 'array', of, count });

export const BOARD_KEY_DEF: StructDef = {
  name: 'RecordsBoardKey',
  fields: [
    ['metric', i32],
    ['track', i32],
    ['direction', i32],
  ],
};

export const ENTRY_DEF: StructDef = {
  name: 'RecordsEntry',
  fields: [
    ['rank', i32],
    ['name', chars(RECORDS_NAME_LEN)],
    ['value', i32],
    ['car', i32],
    ['ghost', i32],
    ['run_id', chars(RECORDS_RUN_ID_LEN)],
  ],
};

export const POST_DEF: StructDef = {
  name: 'RecordsPost',
  fields: [
    ['state', i32],
    ['key', struct(BOARD_KEY_DEF)],
    ['value', i32],
    ['rank', i32],
    ['improved', i32],
    ['best', i32],
    ['message', chars(RECORDS_MESSAGE_LEN)],
    ['has_ghost', i32],
    ['ghost_name', chars(RECORDS_NAME_LEN)],
    ['ghost_value', i32],
  ],
};

export const RECORDS_STATE_DEF: StructDef = {
  name: 'RecordsState',
  fields: [
    ['serial', u32],
    ['connection', i32],
    ['player_name', chars(RECORDS_NAME_LEN)],
    ['key', struct(BOARD_KEY_DEF)],
    ['status', i32],
    ['message', chars(RECORDS_MESSAGE_LEN)],
    ['total', i32],
    ['count', i32],
    ['entries', array(struct(ENTRY_DEF), RECORDS_ROWS)],
    ['has_you', i32],
    ['you', struct(ENTRY_DEF)],
    ['board_run', i32],
    ['post', struct(POST_DEF)],
    ['trials', i32],
  ],
};

export const RECORDS_ACTION_DEF: StructDef = {
  name: 'RecordsAction',
  fields: [
    ['kind', i32],
    ['key', struct(BOARD_KEY_DEF)],
    ['value', i32],
    ['run_id', chars(RECORDS_RUN_ID_LEN)],
    ['paint', i32],
  ],
};

export const RECORDS_STATE_SIZE = sizeOf(struct(RECORDS_STATE_DEF));
export const RECORDS_ACTION_SIZE = sizeOf(struct(RECORDS_ACTION_DEF));
export const RECORDS_ENTRY_SIZE = sizeOf(struct(ENTRY_DEF));
export const RECORDS_POST_SIZE = sizeOf(struct(POST_DEF));

export function emptyEntry(): RecordsEntry {
  return { rank: 0, name: '', value: 0, car: 0, ghost: 0, run_id: '' };
}

export function emptyRecordsState(): RecordsState {
  const key = { metric: RecordsMetric.Time, track: 0, direction: RecordsDirection.Forward };
  return {
    serial: 0,
    connection: RecordsConnection.Offline,
    player_name: '',
    key: { ...key },
    status: RecordsBoardStatus.None,
    message: '',
    total: 0,
    count: 0,
    entries: [],
    has_you: 0,
    you: emptyEntry(),
    board_run: 0,
    post: {
      state: RecordsPostState.None,
      key: { ...key },
      value: 0,
      rank: 0,
      improved: 0,
      best: 0,
      message: '',
      has_ghost: 0,
      ghost_name: '',
      ghost_value: 0,
    },
    trials: 0,
  };
}

/** Write `state` (at most RECORDS_ROWS entries; count follows the list) into `out` at `offset`. */
export function encodeRecordsState(
  state: RecordsState,
  out = new Uint8Array(RECORDS_STATE_SIZE),
  offset = 0,
): Uint8Array {
  const entries = state.entries.slice(0, RECORDS_ROWS);
  writeStruct(RECORDS_STATE_DEF, { ...state, entries, count: entries.length }, out, offset, 'state');
  return out;
}

export function decodeRecordsState(bytes: Uint8Array, offset = 0): RecordsState {
  const s = readStruct(RECORDS_STATE_DEF, bytes, offset) as RecordsState;
  s.entries = s.entries.slice(0, s.count);
  return s;
}

export function decodeRecordsAction(bytes: Uint8Array, offset = 0): RecordsAction {
  return readStruct(RECORDS_ACTION_DEF, bytes, offset) as RecordsAction;
}

export function encodeRecordsAction(
  action: RecordsAction,
  out = new Uint8Array(RECORDS_ACTION_SIZE),
  offset = 0,
): Uint8Array {
  writeStruct(RECORDS_ACTION_DEF, action, out, offset, 'action');
  return out;
}
