/**
 * The player's controls: which keys and gamepad buttons press which N64 controls, for each of the four console ports (players 1..4).
 * The CONTROLS screen (controls-screen.ts) edits them; they are kept in this browser (localStorage, when it is there).
 *
 * Remapping only changes how a key or a gamepad becomes a pad. What the game reads is the same N64 pad word and stick bytes as before
 * (an online race's inputs and a recorded run's log are packInput words, online/lib/protocol/types.ts), so a run played with
 * remapped keys records exactly what the same presses record under the defaults.
 *
 * The defaults are the map the page had before (the Windows app's keyboard map, Rush2049-Win/src/game.c pad_poll, and the first
 * "standard" gamepad as web/shell/shell.js mapped it):
 *   keys     arrows / WASD steer; up / W gas and down / S brake in a race, the D-pad up / down outside one; X = A; Escape /
 *            Backspace = B; Space / Z = Z; Q = L; E / R = R; I J K L = C buttons; Return = START
 *   gamepad  left stick = the analog stick; right trigger / left trigger = gas / brake; A / B = A / B; Y = Z; X = C-left;
 *            LB / RB = L / R; right stick = C buttons; Start = START; D-pad = D-pad
 *
 * Some controls depend on where the game is (racing: a race running and not paused, game.c game_is_racing):
 *   - gas and brake keys press A and B in a race only (so Up in a menu or the pause menu never selects), and push the stick up /
 *     down, as the arrow keys always did; gas and brake on a gamepad press A and B everywhere, as the triggers always did;
 *   - up and down from a key or a button press the D-pad and push the stick outside a race; from a stick they push the stick
 *     everywhere;
 *   - steering from a key or a button ramps the stick over 9 fields (a tap is not a full-lock jerk) and, outside a race, presses
 *     the D-pad left / right; from a stick it is the stick's own value.
 * A key may be bound to two controls only when they never apply at the same time (up and gas, down and brake).
 *
 * Each player has keys (player 1 gets the default keys; players 2..4 none until bound) and a gamepad: the connected "standard"
 * gamepads in index order are players 1, 2, 3 and 4.
 */
import { packInput, type PackedInput } from '../../../../online/lib/protocol/types.js';

/** The N64 pad word's bits (gcb_set_pad, online protocol). */
export const N64 = {
  A: 0x8000,
  B: 0x4000,
  Z: 0x2000,
  START: 0x1000,
  DU: 0x0800,
  DD: 0x0400,
  DL: 0x0200,
  DR: 0x0100,
  L: 0x0020,
  R: 0x0010,
  CU: 0x0008,
  CD: 0x0004,
  CL: 0x0002,
  CR: 0x0001,
} as const;

export const ACTIONS = [
  'steer_left',
  'steer_right',
  'gas',
  'brake',
  'up',
  'down',
  'a',
  'b',
  'start',
  'z',
  'r',
  'c_down',
  'c_left',
  'c_up',
  'l',
  'c_right',
  'd_up',
  'd_down',
  'd_left',
  'd_right',
] as const;
export type ActionId = (typeof ACTIONS)[number];

/** Where a control applies: in a race, outside one, or both. */
export type Context = 'race' | 'menu' | 'both';

export interface ActionInfo {
  id: ActionId;
  /** What the player sees. */
  label: string;
  /** The N64 control it is, under the label. */
  n64: string;
  group: 'Driving' | 'Menus' | 'Buttons' | 'D-pad';
}

export const ACTION_INFO: Record<ActionId, ActionInfo> = {
  steer_left: { id: 'steer_left', label: 'Steer left', n64: 'Stick left', group: 'Driving' },
  steer_right: { id: 'steer_right', label: 'Steer right', n64: 'Stick right', group: 'Driving' },
  gas: { id: 'gas', label: 'Gas', n64: 'A', group: 'Driving' },
  brake: { id: 'brake', label: 'Brake', n64: 'B', group: 'Driving' },
  z: { id: 'z', label: 'Wings · weapon', n64: 'Z', group: 'Driving' },
  r: { id: 'r', label: 'Gear up', n64: 'R', group: 'Driving' },
  c_down: { id: 'c_down', label: 'Gear down', n64: 'C-down', group: 'Driving' },
  c_left: { id: 'c_left', label: 'Reverse', n64: 'C-left', group: 'Driving' },
  c_up: { id: 'c_up', label: 'Reset car', n64: 'C-up', group: 'Driving' },
  up: { id: 'up', label: 'Up', n64: 'Stick / D-pad up', group: 'Menus' },
  down: { id: 'down', label: 'Down', n64: 'Stick / D-pad down', group: 'Menus' },
  a: { id: 'a', label: 'Select', n64: 'A', group: 'Menus' },
  b: { id: 'b', label: 'Back', n64: 'B', group: 'Menus' },
  start: { id: 'start', label: 'Pause · start', n64: 'START', group: 'Menus' },
  l: { id: 'l', label: 'L', n64: 'L', group: 'Buttons' },
  c_right: { id: 'c_right', label: 'C-right', n64: 'C-right', group: 'Buttons' },
  d_up: { id: 'd_up', label: 'D-pad up', n64: 'D-pad up', group: 'D-pad' },
  d_down: { id: 'd_down', label: 'D-pad down', n64: 'D-pad down', group: 'D-pad' },
  d_left: { id: 'd_left', label: 'D-pad left', n64: 'D-pad left', group: 'D-pad' },
  d_right: { id: 'd_right', label: 'D-pad right', n64: 'D-pad right', group: 'D-pad' },
};

/** The plain buttons: the N64 bit an action presses wherever the game is. */
const BUTTON_BITS: Partial<Record<ActionId, number>> = {
  a: N64.A,
  b: N64.B,
  start: N64.START,
  z: N64.Z,
  l: N64.L,
  r: N64.R,
  c_up: N64.CU,
  c_down: N64.CD,
  c_left: N64.CL,
  c_right: N64.CR,
  d_up: N64.DU,
  d_down: N64.DD,
  d_left: N64.DL,
  d_right: N64.DR,
};

/**
 * An input, as a string: 'key:<KeyboardEvent.code>' (a key), 'button:<index>' (a gamepad's button, 0..31: a "standard" gamepad's, or
 * one made standard by connectedPads), 'axis:<index>+' or 'axis:<index>-' (one half of a gamepad axis, 0..15; axes 0..3 = left x,
 * left y, right x, right y, down positive).
 */
export type Input = string;
export type Device = 'keys' | 'pad';
export const PLAYERS = 4;
/** At most this many inputs per control and device. */
export const MAX_BINDINGS = 4;

export type Bindings = Record<ActionId, Input[]>;
export interface PlayerControls {
  keys: Bindings;
  pad: Bindings;
}

export function inputDevice(input: Input): Device {
  return input.startsWith('key:') ? 'keys' : 'pad';
}
export const isAxis = (input: Input) => input.startsWith('axis:');

/** Where an action bound to this input applies (the conflicts rule: two controls on one input must never apply together). */
export function actionContext(action: ActionId, input: Input): Context {
  if ((action === 'gas' || action === 'brake') && input.startsWith('key:')) return 'race';
  if ((action === 'up' || action === 'down') && !isAxis(input)) return 'menu';
  return 'both';
}
const overlap = (a: Context, b: Context) => a === 'both' || b === 'both' || a === b;

function emptyBindings(): Bindings {
  return Object.fromEntries(ACTIONS.map((a) => [a, [] as Input[]])) as Bindings;
}

const DEFAULT_KEYS: Partial<Record<ActionId, string[]>> = {
  steer_left: ['ArrowLeft', 'KeyA'],
  steer_right: ['ArrowRight', 'KeyD'],
  gas: ['ArrowUp', 'KeyW'],
  brake: ['ArrowDown', 'KeyS'],
  up: ['ArrowUp', 'KeyW'],
  down: ['ArrowDown', 'KeyS'],
  a: ['KeyX'],
  b: ['Escape', 'Backspace'],
  start: ['Enter', 'NumpadEnter'],
  z: ['Space', 'KeyZ'],
  l: ['KeyQ'],
  r: ['KeyE', 'KeyR'],
  c_up: ['KeyI'],
  c_down: ['KeyK'],
  c_left: ['KeyJ'],
  c_right: ['KeyL'],
};
const DEFAULT_PAD: Partial<Record<ActionId, Input[]>> = {
  steer_left: ['axis:0-'],
  steer_right: ['axis:0+'],
  gas: ['button:7'],
  brake: ['button:6'],
  up: ['axis:1-'],
  down: ['axis:1+'],
  a: ['button:0'],
  b: ['button:1'],
  start: ['button:9'],
  z: ['button:3'],
  l: ['button:4'],
  r: ['button:5'],
  c_up: ['axis:3-'],
  c_down: ['axis:3+'],
  c_left: ['button:2', 'axis:2-'],
  c_right: ['axis:2+'],
  d_up: ['button:12'],
  d_down: ['button:13'],
  d_left: ['button:14'],
  d_right: ['button:15'],
};

/** A player's defaults: player 1 (index 0) has the keys, every player the gamepad map. */
export function defaultControls(player: number): PlayerControls {
  const keys = emptyBindings();
  const pad = emptyBindings();
  for (const a of ACTIONS) {
    if (player === 0) keys[a] = (DEFAULT_KEYS[a] ?? []).map((c) => 'key:' + c);
    pad[a] = [...(DEFAULT_PAD[a] ?? [])];
  }
  return { keys, pad };
}

/** Keys the page keeps for itself: never bound (F1 is the controls help; Tab moves the focus; the browser's and the system's own). */
export const RESERVED_KEYS = new Set(['F1', 'Tab', 'F5', 'F11', 'F12', 'MetaLeft', 'MetaRight', 'OSLeft', 'OSRight', 'ContextMenu']);

export function validInput(input: unknown): input is Input {
  if (typeof input !== 'string') return false;
  if (input.startsWith('key:')) return input.length > 4 && input.length < 40 && !RESERVED_KEYS.has(input.slice(4));
  return /^button:([12]?\d|3[01])$/.test(input) || /^axis:(\d|1[0-5])[+-]$/.test(input);
}

// ---- reading devices into a pad

/** What a gamepad looks like to the mapping (the Gamepad API's Gamepad, or a test's). */
export interface PadLike {
  buttons: ReadonlyArray<{ pressed: boolean; value: number } | undefined>;
  axes: ReadonlyArray<number>;
}
export interface DeviceState {
  keys: { has(code: string): boolean };
  pad: PadLike | null;
}

/** How far an input is pressed, 0..1. The triggers count from 0.3 of their travel, as the page always read them. */
export function inputValue(input: Input, state: DeviceState): number {
  if (input.startsWith('key:')) return state.keys.has(input.slice(4)) ? 1 : 0;
  const pad = state.pad;
  if (!pad) return 0;
  if (input.startsWith('button:')) {
    const i = Number(input.slice(7));
    const b = pad.buttons[i];
    if (!b) return 0;
    if (i === 6 || i === 7) return b.value > 0.3 ? b.value : 0;
    return b.pressed ? 1 : 0;
  }
  const i = Number(input.slice(5, -1));
  const v = (pad.axes[i] ?? 0) * (input.endsWith('-') ? -1 : 1);
  return v > 0 ? Math.min(1, v) : 0;
}
/** Whether an input counts as held for a button: a stick half past half way, a key, a button. */
const held = (input: Input, state: DeviceState) => inputValue(input, state) > (isAxis(input) ? 0.5 : 0);

/** Fields of a held steering key to full lock (pad_poll's ramp: ~0.15 s). */
export const STEER_RAMP_FIELDS = 9;

/**
 * One player's pad from their devices. Holds the steering ramp of the keys, so one reader per consumer (the game's screens, a race),
 * read once per field.
 */
export class PadReader {
  private steer = 0;

  read(controls: PlayerControls, state: DeviceState, racing: boolean): PackedInput {
    let buttons = 0;
    let digitalUp = false;
    let digitalDown = false;
    let analogX = 0;
    let analogY = 0;
    for (const action of ACTIONS) {
      for (const device of ['keys', 'pad'] as const) {
        for (const input of controls[device][action]) {
          const value = inputValue(input, state);
          if (value <= 0) continue;
          const axis = isAxis(input);
          switch (action) {
            case 'steer_left':
            case 'steer_right': {
              const sign = action === 'steer_left' ? -1 : 1;
              if (axis) {
                if (value > Math.abs(analogX)) analogX = sign * value;
              } else if (!racing) buttons |= sign < 0 ? N64.DL : N64.DR;
              break;
            }
            case 'up':
            case 'down': {
              const sign = action === 'up' ? 1 : -1;
              if (axis) {
                if (value > Math.abs(analogY)) analogY = sign * value;
              } else if (!racing) {
                buttons |= sign > 0 ? N64.DU : N64.DD;
                if (sign > 0) digitalUp = true;
                else digitalDown = true;
              }
              break;
            }
            case 'gas':
            case 'brake':
              if (axis && value <= 0.5) break;
              if (input.startsWith('key:')) {
                if (!racing) break;
                if (action === 'gas') digitalUp = true;
                else digitalDown = true;
              }
              buttons |= action === 'gas' ? N64.A : N64.B;
              break;
            default:
              if (!axis || value > 0.5) buttons |= BUTTON_BITS[action] ?? 0;
          }
        }
      }
    }
    const steerTarget = this.steerKeys(controls, state);
    const rate = 1 / STEER_RAMP_FIELDS;
    if (steerTarget === 0) this.steer = 0;
    else {
      if (Math.sign(this.steer) !== steerTarget) this.steer = 0;
      this.steer = Math.max(-1, Math.min(1, this.steer + steerTarget * rate));
    }
    let sx = this.steer * 80;
    let sy = (digitalUp ? 80 : 0) - (digitalDown ? 80 : 0);
    if (Math.abs(analogX) > Math.abs(sx / 80)) sx = analogX * 80;
    if (Math.abs(analogY) > Math.abs(sy / 80)) sy = analogY * 80;
    const clamp = (v: number) => Math.max(-127, Math.min(127, Math.round(v)));
    return packInput(buttons, clamp(sx), clamp(sy));
  }

  /** The keys' (and buttons') steering: -1, 0 or +1; left and right together cancel, as pad_poll's. */
  private steerKeys(controls: PlayerControls, state: DeviceState): number {
    const any = (action: ActionId) =>
      (['keys', 'pad'] as const).some((d) => controls[d][action].some((i) => !isAxis(i) && inputValue(i, state) > 0));
    return (any('steer_right') ? 1 : 0) - (any('steer_left') ? 1 : 0);
  }

  reset(): void {
    this.steer = 0;
  }
}

/** Whether a control is held now on any of the player's inputs (menus of the page: the race menu, a spectator's car switch). */
export function actionHeld(controls: PlayerControls, action: ActionId, state: DeviceState, devices: Device[] = ['keys', 'pad']): boolean {
  return devices.some((d) => controls[d][action].some((i) => held(i, state)));
}

// ---- editing

export interface Conflict {
  player: number;
  action: ActionId;
  input: Input;
}

export type BindResult = { ok: true } | { ok: false; reason: 'reserved' | 'full' } | { ok: false; reason: 'conflict'; conflicts: Conflict[] };

/** The storage the controls are kept in (localStorage, or nothing). */
export interface KeyValueStore {
  get(key: string): string | null;
  set(key: string, value: string): void;
  remove(key: string): void;
}

/** localStorage wrapped: every access may throw (storage off, a private window, a full quota); then the page keeps them only in memory. */
export function browserStore(): KeyValueStore {
  const ls = (): Storage | null => {
    try {
      return typeof localStorage !== 'undefined' ? localStorage : null;
    } catch {
      return null;
    }
  };
  return {
    get(key) {
      try {
        return ls()?.getItem(key) ?? null;
      } catch {
        return null;
      }
    },
    set(key, value) {
      try {
        ls()?.setItem(key, value);
      } catch {
        /* no storage: this page only */
      }
    },
    remove(key) {
      try {
        ls()?.removeItem(key);
      } catch {
        /* no storage */
      }
    },
  };
}

export const STORAGE_KEY = 'rush2049-controls';
const STORAGE_VERSION = 1;

/** The four players' controls: edits, conflicts, persistence. */
export class Controls {
  private players: PlayerControls[];
  private readonly listeners = new Set<() => void>();
  /** Whether the last save reached the storage (false: kept in memory only). */
  saved = true;

  constructor(private readonly store: KeyValueStore = browserStore()) {
    this.players = Controls.load(store);
  }

  /** The stored controls; anything missing or not understood is the default (per control, so a new control gets its default). */
  static load(store: KeyValueStore): PlayerControls[] {
    const players = Array.from({ length: PLAYERS }, (_, p) => defaultControls(p));
    let raw: unknown = null;
    try {
      const text = store.get(STORAGE_KEY);
      raw = text ? JSON.parse(text) : null;
    } catch {
      raw = null;
    }
    const data = raw as { v?: unknown; players?: unknown } | null;
    if (!data || data.v !== STORAGE_VERSION || !Array.isArray(data.players)) return players;
    data.players.slice(0, PLAYERS).forEach((stored: unknown, p: number) => {
      const s = stored as Partial<Record<Device, Record<string, unknown>>> | null;
      if (!s || typeof s !== 'object') return;
      for (const device of ['keys', 'pad'] as const) {
        const map = s[device];
        if (!map || typeof map !== 'object') continue;
        for (const action of ACTIONS) {
          const list = map[action];
          if (!Array.isArray(list)) continue;
          const inputs = [...new Set(list.filter(validInput).filter((i) => inputDevice(i) === device))].slice(0, MAX_BINDINGS);
          players[p][device][action] = inputs;
        }
      }
    });
    return players;
  }

  player(p: number): PlayerControls {
    return this.players[p];
  }

  /** Every binding of an input on one device: for the keys, across all players (one keyboard); for a gamepad, the player's own. */
  bindingsOf(input: Input, player: number): Conflict[] {
    const device = inputDevice(input);
    const out: Conflict[] = [];
    this.players.forEach((pc, p) => {
      if (device === 'pad' && p !== player) return;
      for (const action of ACTIONS) if (pc[device][action].includes(input)) out.push({ player: p, action, input });
    });
    return out;
  }

  /** The bindings that binding input to (player, action) would clash with. */
  conflicts(player: number, action: ActionId, input: Input): Conflict[] {
    const ctx = actionContext(action, input);
    return this.bindingsOf(input, player).filter(
      (b) => !(b.player === player && b.action === action) && (b.player !== player || overlap(ctx, actionContext(b.action, input))),
    );
  }

  /**
   * Bind input to (player, action): in place of `replacing` (one of its inputs) or added. With conflicts it changes nothing and says
   * which unless `resolve` is given: 'swap' gives each clashing control the input being replaced (when there is one and the clash is
   * the same player's), else just takes the input from them.
   */
  bind(player: number, action: ActionId, input: Input, opts: { replacing?: Input; resolve?: 'swap' } = {}): BindResult {
    if (!validInput(input)) return { ok: false, reason: 'reserved' };
    const device = inputDevice(input);
    const list = this.players[player][device][action];
    const replacing = opts.replacing && list.includes(opts.replacing) ? opts.replacing : undefined;
    if (replacing === input || (!replacing && list.includes(input))) return { ok: true };
    if (!replacing && list.length >= MAX_BINDINGS) return { ok: false, reason: 'full' };
    const conflicts = this.conflicts(player, action, input);
    if (conflicts.length && opts.resolve !== 'swap') return { ok: false, reason: 'conflict', conflicts };
    const backAt = new Map<Conflict, number>();
    for (const c of conflicts) {
      const other = this.players[c.player][device][c.action];
      backAt.set(c, other.indexOf(input));
      other.splice(other.indexOf(input), 1);
    }
    if (replacing) list[list.indexOf(replacing)] = input;
    else list.push(input);
    // the swap's other half: the replaced input goes where the new one was, unless that would clash in turn (then it is just dropped)
    if (replacing)
      for (const c of conflicts) {
        const other = this.players[c.player][device][c.action];
        if (c.player === player && !other.includes(replacing) && this.conflicts(c.player, c.action, replacing).length === 0)
          other.splice(backAt.get(c) ?? other.length, 0, replacing);
      }
    this.changed();
    return { ok: true };
  }

  unbind(player: number, action: ActionId, input: Input): void {
    const list = this.players[player][inputDevice(input)][action];
    const at = list.indexOf(input);
    if (at < 0) return;
    list.splice(at, 1);
    this.changed();
  }

  /** A player's controls back to the defaults (player 1's keys too). Keys another player had taken stay theirs, so none is doubled. */
  reset(player: number): void {
    const fresh = defaultControls(player);
    for (const action of ACTIONS)
      fresh.keys[action] = fresh.keys[action].filter((input) =>
        this.bindingsOf(input, player).every((b) => b.player === player),
      );
    this.players[player] = fresh;
    this.changed();
  }

  /** Whether a player's controls are the defaults. */
  isDefault(player: number): boolean {
    return JSON.stringify(this.players[player]) === JSON.stringify(defaultControls(player));
  }

  subscribe(fn: () => void): () => void {
    this.listeners.add(fn);
    return () => this.listeners.delete(fn);
  }

  private changed(): void {
    this.save();
    for (const fn of this.listeners) fn();
  }

  save(): void {
    const text = JSON.stringify({ v: STORAGE_VERSION, players: this.players });
    try {
      this.store.set(STORAGE_KEY, text);
      this.saved = this.store.get(STORAGE_KEY) === text;
    } catch {
      this.saved = false;
    }
  }
}

// ---- the page's devices

/**
 * Gamepads without a "standard" mapping. Browsers list such a pad's raw HID controls, each in its own order: Firefox in the report's
 * order, Chrome by usage (X 0, Y 1, ..., hat 9). What holds in every browser:
 *  - a hat switch is an axis: directions 0..7 (up, up-right, ..., up-left) spread over -1..1, and centred beyond 1 (1.286; Firefox
 *    reads 0 until the hat first moves). An axis seen beyond +-1.05 is a hat from then on; a pad's known hat axis counts from the start.
 *  - a trigger on an axis rests at -1: an axis first seen at -0.9 or below reads (v + 1) / 2, so it rests at 0 and pulls to +1.
 * Such a pad becomes a "standard" one: its buttons in the browser's order (a generic pad's order is close to the standard one: face
 * buttons, shoulders, triggers, select / start, stick presses), its hat on the D-pad (12..15), its other axes in order (the first
 * two the left stick, the next two the right stick). Whatever lands in the wrong place is rebound on the CONTROLS screen, which reads
 * every button and axis.
 *
 * Known pads get their own buttons' places:
 *  - Nintendo Switch Online N64 controller (057e:2019; Firefox and Safari id '057e-2019-...', Chrome '... Vendor: 057e Product: 2019').
 *    Measured on the pad, the same in Firefox and in the HID report (button index -> N64): 0 B, 1 A, 2 C-up, 3 C-left, 4 L, 5 R, 6 Z,
 *    7 C-down, 8 C-right, 9 START, 10 ZR; Firefox axes 0 hat, 1 X, 2 Y (down +), 3 / 4 unused; the stick reaches 0.65..0.72 at full tilt (down and left the least).
 */
interface KnownPad {
  /** Standard index for a raw button index. */
  buttons: Record<number, number>;
  /** Raw button index -> right stick direction ([axis 2 or 3, -1 / +1]): the N64's C buttons, where the standard defaults read them. */
  rightStick?: Record<number, [number, number]>;
  /** The hat's axis before it first moves (Firefox reads it 0 until then), by the browser's id form. */
  hatAxis?: (id: string) => number | undefined;
  /** Stick: dead zone and full tilt, as fractions of the axis. */
  stick?: { dead: number; full: number };
}
const KNOWN_PADS: { id: RegExp; pad: KnownPad }[] = [
  {
    id: /^0*57e-0*2019-|Vendor: 057e Product: 2019/i,
    pad: {
      buttons: { 0: 1, 1: 0, 4: 4, 5: 5, 6: 3, 9: 9, 10: 10 },
      rightStick: { 2: [3, -1], 7: [3, 1], 3: [2, -1], 8: [2, 1] },
      hatAxis: (id) => (/^0*57e-/i.test(id) ? 0 : undefined),
      stick: { dead: 0.06, full: 0.65 },
    },
  },
];
/** A raw pad's stick dead zone (its resting noise), and how far a hat's centred value lies outside the axis. */
const RAW_STICK_DEAD = 0.06;
const HAT_SEEN = 1.05;

export interface PadDevice extends PadLike {
  id: string;
  index: number;
  connected: boolean;
  mapping: string;
  vibrationActuator?: unknown;
}

/** What has been seen of one raw pad: its hat axes and its trigger axes. */
export interface RawPadState {
  hats: Set<number>;
  triggers: Set<number> | null;
}
const rawPadStates = new Map<string, RawPadState>();
export function rawPadState(pad: PadDevice): RawPadState {
  const key = pad.index + '|' + pad.id;
  let st = rawPadStates.get(key);
  if (!st) {
    st = { hats: new Set(), triggers: null };
    const known = KNOWN_PADS.find((k) => k.id.test(pad.id))?.pad;
    const hat = known?.hatAxis?.(pad.id);
    if (hat !== undefined) st.hats.add(hat);
    rawPadStates.set(key, st);
  }
  return st;
}

function deadZone(v: number, dead: number, full = 1): number {
  const m = Math.abs(v);
  if (m <= dead) return 0;
  return Math.sign(v) * Math.min(1, (m - dead) / (full - dead));
}

/** A hat axis's directions: up, right, down, left. */
function hatDirections(v: number): [boolean, boolean, boolean, boolean] {
  if (Math.abs(v) > HAT_SEEN) return [false, false, false, false];
  const dir = Math.round((v + 1) * 3.5);
  if (dir < 0 || dir > 7 || Math.abs((v + 1) * 3.5 - dir) > 0.25) return [false, false, false, false];
  return [dir === 7 || dir <= 1, dir >= 1 && dir <= 3, dir >= 3 && dir <= 5, dir >= 5];
}

/** A pad without a "standard" mapping as a "standard" one (see above). `state` is what has been seen of it, updated here. */
export function rawAsStandard(pad: PadDevice, state: RawPadState = rawPadState(pad)): PadDevice {
  pad.axes.forEach((v, i) => {
    if (Math.abs(v) > HAT_SEEN) state.hats.add(i);
  });
  if (!state.triggers) state.triggers = new Set(pad.axes.flatMap((v, i) => (v <= -0.9 && !state.hats.has(i) ? [i] : [])));
  const known = KNOWN_PADS.find((k) => k.id.test(pad.id))?.pad;
  const pressed = (i: number) => !!pad.buttons[i]?.pressed;
  const buttons = Array.from({ length: Math.max(17, known ? 0 : pad.buttons.length) }, (_, i) => {
    if (known) return { pressed: false, value: 0 };
    const b = pad.buttons[i];
    return { pressed: !!b?.pressed, value: b ? b.value : 0 };
  });
  const press = (i: number) => (buttons[i] = { pressed: true, value: 1 });
  if (known) for (const [from, to] of Object.entries(known.buttons)) if (pressed(Number(from))) press(to);
  const sticks: number[] = [];
  let up = false, right = false, down = false, left = false;
  pad.axes.forEach((v, i) => {
    if (state.hats.has(i)) {
      const [u, r, d, l] = hatDirections(v);
      up ||= u;
      right ||= r;
      down ||= d;
      left ||= l;
    } else if (state.triggers!.has(i)) sticks.push(Math.max(0, Math.min(1, (v + 1) / 2)));
    else sticks.push(deadZone(v, known?.stick?.dead ?? RAW_STICK_DEAD, known?.stick?.full ?? 1));
  });
  if (up) press(12);
  if (down) press(13);
  if (left) press(14);
  if (right) press(15);
  let axes = sticks;
  if (known?.rightStick) {
    axes = [sticks[0] ?? 0, sticks[1] ?? 0, 0, 0];
    for (const [from, [axis, sign]] of Object.entries(known.rightStick)) if (pressed(Number(from))) axes[axis] += sign;
  }
  return { id: pad.id, index: pad.index, connected: true, mapping: 'standard', buttons, axes, vibrationActuator: pad.vibrationActuator };
}

/** The connected gamepads, every one, in index order: players 1..4. One without a "standard" mapping is made one (rawAsStandard). */
export function connectedPads(): (Gamepad | null)[] {
  const pads = typeof navigator !== 'undefined' && navigator.getGamepads ? Array.from(navigator.getGamepads()) : [];
  const usable = pads
    .filter((p): p is Gamepad => !!p && p.connected)
    .sort((a, b) => a.index - b.index)
    .map((p) => (p.mapping === 'standard' ? p : (rawAsStandard(p as unknown as PadDevice) as unknown as Gamepad)));
  return Array.from({ length: PLAYERS }, (_, i) => usable[i] ?? null);
}

function editable(target: EventTarget | null): boolean {
  const el = target as HTMLElement | null;
  if (!el || typeof el.tagName !== 'string') return false;
  return el.isContentEditable || ['INPUT', 'TEXTAREA', 'SELECT'].includes(el.tagName);
}

/**
 * The keys held now. On the document, in the capture phase: after the window's own capture listeners (the site's settings and the
 * race menu keep their keys from the game there), before anything else. Keys typed into a text field are not the game's.
 */
export class HeldKeys {
  private readonly keys = new Set<string>();

  constructor(target: EventTarget = document) {
    target.addEventListener(
      'keydown',
      (e) => {
        const k = e as KeyboardEvent;
        if (!editable(k.target)) this.keys.add(k.code);
      },
      true,
    );
    target.addEventListener('keyup', (e) => this.keys.delete((e as KeyboardEvent).code), true);
    if (typeof window !== 'undefined') window.addEventListener('blur', () => this.keys.clear());
  }

  has(code: string): boolean {
    return this.keys.has(code);
  }

  clear(): void {
    this.keys.clear();
  }
}

/** The page's controls: one for the page, shared by every bundle that runs on it (window.RushControls). */
export interface PageControls {
  controls: Controls;
  keys: HeldKeys;
  /** While true (the CONTROLS screen is up) the game gets the neutral pad. */
  suspended: boolean;
  /** Player p's devices now. */
  devices(player: number): DeviceState;
}

export function pageControls(): PageControls {
  const g = globalThis as unknown as { RushControls?: PageControls; RushConnectedPads?: typeof connectedPads };
  g.RushConnectedPads = connectedPads;   // web/shell/shell.js's host gamepad reads the same pads
  if (!g.RushControls) {
    const keys = new HeldKeys();
    g.RushControls = {
      controls: new Controls(),
      keys,
      suspended: false,
      devices: (player) => ({ keys, pad: connectedPads()[player] ?? null }),
    };
  }
  return g.RushControls;
}

/**
 * The game's four ports for the screens' instance (web/shell/shell.js Module.webPadsPoll, Rush2049-Win/src/game.c page_pads_poll):
 * one reader per player, read once per field.
 */
export class PortsReader {
  private readonly readers = Array.from({ length: PLAYERS }, () => new PadReader());
  private readonly pads: PackedInput[] = new Array(PLAYERS).fill(0);

  constructor(private readonly page: PageControls = pageControls()) {}

  /** Reads every port; returns how many there are. */
  poll(racing: boolean): number {
    const pads = connectedPads();
    for (let p = 0; p < PLAYERS; p++) {
      if (this.page.suspended) {
        this.readers[p].reset();
        this.pads[p] = 0;
        continue;
      }
      this.pads[p] = this.readers[p].read(this.page.controls.player(p), { keys: this.page.keys, pad: pads[p] }, racing);
    }
    return PLAYERS;
  }

  port(p: number): PackedInput {
    return this.pads[p] ?? 0;
  }
}
