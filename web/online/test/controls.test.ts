// The player's controls (src/browser/controls.ts): the default map is the page's old map bit for bit, binding / conflicts / swap /
// reset, the storage (and none), and a remapped player's pads are the pads the same presses make under the defaults.
import { describe, expect, it } from 'vitest';
import { packInput, type PackedInput } from '../../../online/lib/protocol/types.js';
import {
  ACTIONS,
  Controls,
  defaultControls,
  N64,
  rawAsStandard,
  PadReader,
  type PadDevice,
  STORAGE_KEY,
  type ActionId,
  type DeviceState,
  type KeyValueStore,
  type PadLike,
} from '../src/browser/controls.js';

function memoryStore(): KeyValueStore & { data: Map<string, string> } {
  const data = new Map<string, string>();
  return { data, get: (k) => data.get(k) ?? null, set: (k, v) => void data.set(k, v), remove: (k) => void data.delete(k) };
}
const throwingStore: KeyValueStore = {
  get() {
    throw new Error('SecurityError: storage is off');
  },
  set() {
    throw new Error('QuotaExceededError');
  },
  remove() {
    throw new Error('SecurityError');
  },
};

// ---- the old maps, as they were before the controls (the oracles)

/** web/online/src/browser/local-pad.ts LocalPad.read before the controls (always a race). */
class OldLocalPad {
  private steer = 0;
  read(held: Set<string>, pad: PadLike | null): PackedInput {
    const KEY_BUTTONS: Record<string, number> = {
      KeyX: N64.A, Escape: N64.B, Backspace: N64.B, Space: N64.Z, KeyZ: N64.Z, KeyQ: N64.L, KeyE: N64.R, KeyR: N64.R,
      KeyI: N64.CU, KeyK: N64.CD, KeyJ: N64.CL, KeyL: N64.CR, Enter: N64.START, NumpadEnter: N64.START,
    };
    const key = (...codes: string[]) => codes.some((c) => held.has(c));
    let buttons = 0;
    for (const [code, bit] of Object.entries(KEY_BUTTONS)) if (held.has(code)) buttons |= bit;
    const up = key('ArrowUp', 'KeyW'), down = key('ArrowDown', 'KeyS'), left = key('ArrowLeft', 'KeyA'), right = key('ArrowRight', 'KeyD');
    if (up) buttons |= N64.A;
    if (down) buttons |= N64.B;
    const target = (right ? 1 : 0) - (left ? 1 : 0);
    if (target === 0) this.steer = 0;
    else {
      if (Math.sign(this.steer) !== target) this.steer = 0;
      this.steer = Math.max(-1, Math.min(1, this.steer + target / 9));
    }
    let sx = this.steer * 80;
    let sy = (up ? 80 : 0) - (down ? 80 : 0);
    if (pad) {
      const pressed = (i: number) => !!pad.buttons[i]?.pressed;
      const value = (i: number) => pad.buttons[i]?.value ?? 0;
      if (pressed(0) || value(7) > 0.3) buttons |= N64.A;
      if (pressed(1) || value(6) > 0.3) buttons |= N64.B;
      if (pressed(4)) buttons |= N64.L;
      if (pressed(5)) buttons |= N64.R;
      if (pressed(2)) buttons |= N64.CL;
      if (pressed(3)) buttons |= N64.Z;
      if (pressed(9)) buttons |= N64.START;
      if (pressed(12)) buttons |= N64.DU;
      if (pressed(13)) buttons |= N64.DD;
      if (pressed(14)) buttons |= N64.DL;
      if (pressed(15)) buttons |= N64.DR;
      const ax = (i: number) => pad.axes[i] ?? 0;
      if (-ax(3) > 0.5) buttons |= N64.CU;
      if (-ax(3) < -0.5) buttons |= N64.CD;
      if (ax(2) < -0.5) buttons |= N64.CL;
      if (ax(2) > 0.5) buttons |= N64.CR;
      if (Math.abs(ax(0)) > Math.abs(sx / 80)) sx = ax(0) * 80;
      if (Math.abs(ax(1)) > Math.abs(sy / 80)) sy = -ax(1) * 80;
    }
    const clamp = (v: number) => Math.max(-127, Math.min(127, Math.round(v)));
    return packInput(buttons, clamp(sx), clamp(sy));
  }
}

/** Rush2049-Win/src/game.c pad_poll (keys + the HostGamepad web/shell/shell.js made of the first "standard" pad), float as in C. */
class OldPadPoll {
  private ramp = Math.fround(0);
  read(held: Set<string>, pad: PadLike | null, racing: boolean): PackedInput {
    const k = (c: string) => held.has(c);
    let b = 0;
    const up = k('ArrowUp') || k('KeyW'), down = k('ArrowDown') || k('KeyS'), left = k('ArrowLeft') || k('KeyA'), right = k('ArrowRight') || k('KeyD');
    if (!racing) {
      if (up) b |= N64.DU;
      if (down) b |= N64.DD;
      if (left) b |= N64.DL;
      if (right) b |= N64.DR;
    }
    if (k('Enter') || k('NumpadEnter')) b |= N64.START;
    if (k('KeyX')) b |= N64.A;
    if (k('Escape') || k('Backspace')) b |= N64.B;
    if (k('Space') || k('KeyZ')) b |= N64.Z;
    if (k('KeyQ')) b |= N64.L;
    if (k('KeyE') || k('KeyR')) b |= N64.R;
    if (k('KeyI')) b |= N64.CU;
    if (k('KeyK')) b |= N64.CD;
    if (k('KeyJ')) b |= N64.CL;
    if (k('KeyL')) b |= N64.CR;
    if (racing) {
      if (up) b |= N64.A;
      if (down) b |= N64.B;
    }
    let target = 0;
    if (left) target -= 1;
    if (right) target += 1;
    const rate = Math.fround(1 / 9);
    if (target === 0) this.ramp = 0;
    else {
      this.ramp = Math.fround(this.ramp + (target > 0 ? rate : -rate));
      if (this.ramp > 1) this.ramp = 1;
      if (this.ramp < -1) this.ramp = -1;
    }
    if (target !== 0 && this.ramp > 0 !== target > 0) this.ramp = Math.fround(target * rate);
    let sx = Math.fround(this.ramp * 80);
    let sy = (up ? 80 : 0) - (down ? 80 : 0);
    if (pad) {
      // HostGamepad: buttons A B X Y LB RB START DU DD DL DR; sticks up-positive; triggers
      const pressed = (i: number) => !!pad.buttons[i]?.pressed;
      const lx = Math.fround(pad.axes[0] ?? 0), ly = Math.fround(-(pad.axes[1] ?? 0));
      const rx = Math.fround(pad.axes[2] ?? 0), ry = Math.fround(-(pad.axes[3] ?? 0));
      const lt = Math.fround(pad.buttons[6]?.value ?? 0), rt = Math.fround(pad.buttons[7]?.value ?? 0);
      if (pressed(0) || rt > 0.3) b |= N64.A;
      if (pressed(1) || lt > 0.3) b |= N64.B;
      if (pressed(4)) b |= N64.L;
      if (pressed(5)) b |= N64.R;
      if (pressed(2)) b |= N64.CL;
      if (pressed(3)) b |= N64.Z;
      if (pressed(9)) b |= N64.START;
      if (pressed(12)) b |= N64.DU;
      if (pressed(13)) b |= N64.DD;
      if (pressed(14)) b |= N64.DL;
      if (pressed(15)) b |= N64.DR;
      if (ry > 0.5) b |= N64.CU;
      if (ry < -0.5) b |= N64.CD;
      if (rx < -0.5) b |= N64.CL;
      if (rx > 0.5) b |= N64.CR;
      if (Math.abs(lx) > Math.abs(sx / 80)) sx = Math.fround(lx * 80);
      if (Math.abs(ly) > Math.abs(sy / 80)) sy = Math.fround(ly * 80);
    }
    const r = (v: number) => Math.max(-127, Math.min(127, Math.round(v)));
    return packInput(b, r(sx), r(sy));
  }
}

// ---- random devices

function rng(seed: number) {
  let s = seed >>> 0;
  return () => ((s = (Math.imul(s, 1664525) + 1013904223) >>> 0) / 4294967296);
}
const KEYS = ['ArrowUp', 'ArrowDown', 'ArrowLeft', 'ArrowRight', 'KeyW', 'KeyA', 'KeyS', 'KeyD', 'KeyX', 'Escape', 'Backspace', 'Space', 'KeyZ',
  'KeyQ', 'KeyE', 'KeyR', 'KeyI', 'KeyJ', 'KeyK', 'KeyL', 'Enter', 'NumpadEnter', 'KeyG', 'ShiftLeft'];

function randomFrames(seed: number, n: number): { held: Set<string>; pad: PadLike | null }[] {
  const r = rng(seed);
  const frames = [];
  let held = new Set<string>();
  for (let i = 0; i < n; i++) {
    // held keys change now and then, so the steering ramps run
    if (r() < 0.25) {
      held = new Set(held);
      const k = KEYS[Math.floor(r() * KEYS.length)];
      if (held.has(k)) held.delete(k);
      else held.add(k);
    }
    const quantize = (v: number) => Math.round(v * 64) / 64;
    const pad: PadLike | null = r() < 0.2 ? null : {
      buttons: Array.from({ length: 17 }, (_, b) => {
        const v = b === 6 || b === 7 ? quantize(r()) : r() < 0.12 ? 1 : 0;
        return { pressed: v > 0.1, value: v };
      }),
      axes: Array.from({ length: 4 }, () => (r() < 0.4 ? 0 : quantize(r() * 2 - 1))),
    };
    frames.push({ held, pad });
  }
  return frames;
}
const state = (f: { held: Set<string>; pad: PadLike | null }): DeviceState => ({ keys: f.held, pad: f.pad });

describe('the default controls are the old map', () => {
  it('in a race: LocalPad, bit for bit', () => {
    for (let seed = 1; seed <= 20; seed++) {
      const old = new OldLocalPad(), now = new PadReader(), c = defaultControls(0);
      for (const f of randomFrames(seed, 600)) expect(now.read(c, state(f), true)).toBe(old.read(f.held, f.pad));
    }
  });
  it("in and out of races: game.c's pad_poll, bit for bit", () => {
    for (let seed = 1; seed <= 20; seed++) {
      const old = new OldPadPoll(), now = new PadReader(), c = defaultControls(0);
      const r = rng(seed * 7);
      let racing = false;
      for (const f of randomFrames(seed + 100, 600)) {
        if (r() < 0.05) racing = !racing;
        expect(now.read(c, state(f), racing)).toBe(old.read(f.held, f.pad, racing));
      }
    }
  });
  it('players 2..4 have no keys and the gamepad map', () => {
    for (let p = 1; p < 4; p++) {
      const c = defaultControls(p);
      expect(ACTIONS.every((a) => c.keys[a].length === 0)).toBe(true);
      expect(c.pad).toEqual(defaultControls(0).pad);
    }
  });
});

describe('binding', () => {
  it('adds, replaces, keeps several per control, and up to four', () => {
    const c = new Controls(memoryStore());
    expect(c.bind(0, 'gas', 'key:KeyG')).toEqual({ ok: true });
    expect(c.player(0).keys.gas).toEqual(['key:ArrowUp', 'key:KeyW', 'key:KeyG']);
    expect(c.bind(0, 'gas', 'key:KeyH', { replacing: 'key:KeyW' })).toEqual({ ok: true });
    expect(c.player(0).keys.gas).toEqual(['key:ArrowUp', 'key:KeyH', 'key:KeyG']);
    expect(c.bind(0, 'gas', 'key:KeyT')).toEqual({ ok: true });
    expect(c.bind(0, 'gas', 'key:KeyY')).toEqual({ ok: false, reason: 'full' });
    expect(c.bind(0, 'gas', 'key:KeyG')).toEqual({ ok: true }); // already there: nothing changes
    expect(c.player(0).keys.gas).toHaveLength(4);
  });
  it('never binds the keys the page keeps', () => {
    const c = new Controls(memoryStore());
    for (const k of ['F1', 'Tab', 'MetaLeft']) expect(c.bind(0, 'z', 'key:' + k)).toEqual({ ok: false, reason: 'reserved' });
    expect(c.bind(0, 'z', 'button:99')).toEqual({ ok: false, reason: 'reserved' });
  });
  it('unbinds', () => {
    const c = new Controls(memoryStore());
    c.unbind(0, 'z', 'key:Space');
    expect(c.player(0).keys.z).toEqual(['key:KeyZ']);
  });
  it('a gamepad button, a trigger and a stick half', () => {
    const c = new Controls(memoryStore());
    expect(c.bind(0, 'l', 'button:10')).toEqual({ ok: true });
    expect(c.bind(1, 'gas', 'axis:1-')).toEqual({ ok: false, reason: 'conflict', conflicts: [{ player: 1, action: 'up', input: 'axis:1-' }] });
  });
});

describe('conflicts', () => {
  it("a key on two controls that apply together is a conflict; up and gas never apply together", () => {
    const c = new Controls(memoryStore());
    expect(c.conflicts(0, 'gas', 'key:ArrowUp')).toEqual([]); // up (menus) and gas (races)
    expect(c.conflicts(0, 'gas', 'key:Space')).toEqual([{ player: 0, action: 'z', input: 'key:Space' }]);
    expect(c.conflicts(0, 'steer_left', 'key:ArrowUp')).toEqual([
      { player: 0, action: 'gas', input: 'key:ArrowUp' },
      { player: 0, action: 'up', input: 'key:ArrowUp' },
    ]);
    const r = c.bind(0, 'gas', 'key:Space');
    expect(r.ok).toBe(false);
    expect(c.player(0).keys.gas).toEqual(['key:ArrowUp', 'key:KeyW']); // nothing changed
  });
  it('one keyboard: another player\'s key is a conflict whatever the control; a gamepad is each player\'s own', () => {
    const c = new Controls(memoryStore());
    expect(c.conflicts(1, 'up', 'key:KeyW')).toEqual([
      { player: 0, action: 'gas', input: 'key:KeyW' },
      { player: 0, action: 'up', input: 'key:KeyW' },
    ]);
    expect(c.conflicts(1, 'a', 'button:0')).toEqual([]);
    expect(c.conflicts(1, 'z', 'button:0')).toEqual([{ player: 1, action: 'a', input: 'button:0' }]);
  });
  it('swap: replacing a key, the other control gets the replaced one', () => {
    const c = new Controls(memoryStore());
    // Wings: Z -> E, which was Gear up's: Gear up gets Z
    expect(c.bind(0, 'z', 'key:KeyE', { replacing: 'key:KeyZ', resolve: 'swap' })).toEqual({ ok: true });
    expect(c.player(0).keys.z).toEqual(['key:Space', 'key:KeyE']);
    expect(c.player(0).keys.r).toEqual(['key:KeyZ', 'key:KeyR']);
  });
  it('swap: the replaced key is dropped where it would clash in turn', () => {
    const c = new Controls(memoryStore());
    // Gas: W -> Space, which was Wings': W would go to Wings, but W is Up's too (menus), and Wings applies in menus: Wings just loses Space
    expect(c.bind(0, 'gas', 'key:Space', { replacing: 'key:KeyW', resolve: 'swap' })).toEqual({ ok: true });
    expect(c.player(0).keys.gas).toEqual(['key:ArrowUp', 'key:Space']);
    expect(c.player(0).keys.z).toEqual(['key:KeyZ']);
    expect(c.player(0).keys.up).toEqual(['key:ArrowUp', 'key:KeyW']);
    for (const a of ACTIONS) for (const i of c.player(0).keys[a]) expect(c.conflicts(0, a, i)).toEqual([]);
  });
  it('swap when adding: the key moves', () => {
    const c = new Controls(memoryStore());
    expect(c.bind(0, 'l', 'key:Space', { resolve: 'swap' })).toEqual({ ok: true });
    expect(c.player(0).keys.l).toEqual(['key:KeyQ', 'key:Space']);
    expect(c.player(0).keys.z).toEqual(['key:KeyZ']);
  });
  it("another player's key moves to this player", () => {
    const c = new Controls(memoryStore());
    expect(c.bind(1, 'gas', 'key:KeyW', { resolve: 'swap' })).toEqual({ ok: true });
    expect(c.player(1).keys.gas).toEqual(['key:KeyW']);
    expect(c.player(0).keys.gas).toEqual(['key:ArrowUp']);
    expect(c.player(0).keys.up).toEqual(['key:ArrowUp']);
  });
});

describe('reset', () => {
  it('per player, back to the defaults', () => {
    const c = new Controls(memoryStore());
    c.bind(0, 'gas', 'key:KeyG');
    c.bind(1, 'a', 'button:2', { resolve: 'swap' });
    expect(c.isDefault(0)).toBe(false);
    c.reset(0);
    expect(c.isDefault(0)).toBe(true);
    expect(c.isDefault(1)).toBe(false);
    c.reset(1);
    expect(c.isDefault(1)).toBe(true);
  });
  it("leaves another player's keys alone: a key is never doubled", () => {
    const c = new Controls(memoryStore());
    c.bind(1, 'gas', 'key:KeyW', { resolve: 'swap' });
    c.reset(0);
    expect(c.player(0).keys.gas).toEqual(['key:ArrowUp']);
    expect(c.player(1).keys.gas).toEqual(['key:KeyW']);
  });
});

describe('storage', () => {
  it('saves every change and loads it back', () => {
    const store = memoryStore();
    const c = new Controls(store);
    c.bind(0, 'gas', 'key:KeyG', { replacing: 'key:KeyW' });
    c.bind(2, 'l', 'key:Numpad1');
    expect(c.saved).toBe(true);
    const again = new Controls(store);
    expect(again.player(0).keys.gas).toEqual(['key:ArrowUp', 'key:KeyG']);
    expect(again.player(2).keys.l).toEqual(['key:Numpad1']);
  });
  it('works without storage (every access throws): in memory, saved false', () => {
    const c = new Controls(throwingStore);
    expect(c.isDefault(0)).toBe(true);
    expect(c.bind(0, 'gas', 'key:KeyG')).toEqual({ ok: true });
    expect(c.player(0).keys.gas).toContain('key:KeyG');
    expect(c.saved).toBe(false);
    c.reset(0);
    expect(c.isDefault(0)).toBe(true);
  });
  it('a store that keeps nothing: saved false', () => {
    const c = new Controls({ get: () => null, set: () => {}, remove: () => {} });
    c.bind(0, 'gas', 'key:KeyG');
    expect(c.saved).toBe(false);
  });
  it('anything not understood is the default', () => {
    for (const text of ['{', 'null', '[]', '{"v":2,"players":[]}', JSON.stringify({ v: 1, players: 'x' })]) {
      const store = memoryStore();
      store.data.set(STORAGE_KEY, text);
      const c = new Controls(store);
      for (let p = 0; p < 4; p++) expect(c.isDefault(p)).toBe(true);
    }
    const store = memoryStore();
    store.data.set(STORAGE_KEY, JSON.stringify({ v: 1, players: [{ keys: { gas: ['key:KeyG', 'button:3', 'key:F1', 7, 'key:KeyG'], nonsense: ['key:KeyA'] }, pad: { a: 'button:1' } }] }));
    const c = new Controls(store);
    expect(c.player(0).keys.gas).toEqual(['key:KeyG']); // a pad input in the keys, a reserved key, a number and a duplicate dropped
    expect(c.player(0).pad.a).toEqual(['button:0']); // not a list: the default
    expect(c.player(0).keys.steer_left).toEqual(['key:ArrowLeft', 'key:KeyA']); // missing: the default
  });
});

describe('a remapped run records what the defaults record', () => {
  // the same presses: the player's intent per field, pressed with the default keys, and with remapped keys and buttons
  const INTENTS: ActionId[] = ['gas', 'brake', 'steer_left', 'steer_right', 'z', 'r', 'c_down', 'c_left', 'c_up', 'start', 'a', 'b', 'l', 'c_right'];
  function intents(seed: number, n: number): Set<ActionId>[] {
    const r = rng(seed);
    const out: Set<ActionId>[] = [];
    let now = new Set<ActionId>();
    for (let i = 0; i < n; i++) {
      if (r() < 0.2) {
        now = new Set(now);
        const a = INTENTS[Math.floor(r() * INTENTS.length)];
        if (now.has(a)) now.delete(a);
        else now.add(a);
      }
      out.push(now);
    }
    return out;
  }
  /** One key per intent: the first key bound to it. */
  const keysFor = (c: ReturnType<typeof defaultControls>, wanted: Set<ActionId>) =>
    new Set([...wanted].map((a) => c.keys[a][c.keys[a].length - 1].slice(4)));

  it('keys: Gas on G, Brake on B, steering on , and ., Wings on Shift, START on P', () => {
    const remapped = new Controls(memoryStore());
    remapped.bind(0, 'gas', 'key:KeyG', { replacing: 'key:KeyW' });
    remapped.bind(0, 'brake', 'key:KeyB', { replacing: 'key:KeyS' });
    remapped.bind(0, 'steer_left', 'key:Comma', { replacing: 'key:KeyA' });
    remapped.bind(0, 'steer_right', 'key:Period', { replacing: 'key:KeyD' });
    remapped.bind(0, 'z', 'key:ShiftLeft', { replacing: 'key:KeyZ' });
    remapped.bind(0, 'start', 'key:KeyP', { replacing: 'key:NumpadEnter' });
    const defaults = defaultControls(0);
    for (let seed = 1; seed <= 10; seed++) {
      const a = new PadReader(), b = new PadReader();
      const logA: number[] = [], logB: number[] = [];
      for (const want of intents(seed, 1200)) {
        logA.push(a.read(defaults, { keys: keysFor(defaults, want), pad: null }, true));
        logB.push(b.read(remapped.player(0), { keys: keysFor(remapped.player(0), want), pad: null }, true));
      }
      expect(logB).toEqual(logA);
      expect(new Set(logA).size).toBeGreaterThan(20);
    }
  });

  it('gamepad: Gas on A, Select on RT, Brake on X, Reverse on LT', () => {
    const remapped = new Controls(memoryStore());
    remapped.bind(0, 'gas', 'button:0', { replacing: 'button:7', resolve: 'swap' }); // A <-> RT: Select gets RT
    remapped.bind(0, 'brake', 'button:2', { replacing: 'button:6', resolve: 'swap' }); // X <-> LT: Reverse gets LT
    expect(remapped.player(0).pad.a).toEqual(['button:7']);
    expect(remapped.player(0).pad.c_left).toEqual(['button:6', 'axis:2-']);
    const press = (c: ReturnType<typeof defaultControls>, want: Set<ActionId>): PadLike => {
      const buttons = Array.from({ length: 17 }, () => ({ pressed: false, value: 0 }));
      for (const a of want) {
        const input = c.pad[a].find((i) => i.startsWith('button:'));
        if (input) buttons[Number(input.slice(7))] = { pressed: true, value: 1 };
      }
      return { buttons, axes: [0, 0, 0, 0] };
    };
    const defaults = defaultControls(0);
    for (let seed = 1; seed <= 10; seed++) {
      const a = new PadReader(), b = new PadReader();
      for (const want of intents(seed + 50, 800)) {
        const pa = a.read(defaults, { keys: new Set(), pad: press(defaults, want) }, true);
        const pb = b.read(remapped.player(0), { keys: new Set(), pad: press(remapped.player(0), want) }, true);
        expect(pb).toBe(pa);
      }
    }
  });
});

// Pads without a "standard" mapping (controls.ts rawAsStandard). The N64 values are the ones measured on a Switch Online N64 pad in
// Firefox (macOS): buttons 0 B, 1 A, 2 C-up, 3 C-left, 4 L, 5 R, 6 Z, 7 C-down, 8 C-right, 9 START, 10 ZR; axes 0 hat (0 until it first
// moves, then 1.286 centred), 1 X, 2 Y; rest X 0.03 / Y -0.028, full up Y -0.722, full right X 0.709.
describe('gamepads without a standard mapping', () => {
  const hat = (dir: number) => (dir === 8 ? 1.286 : -1 + (2 * dir) / 7);
  const down = (p: PadLike) => p.buttons.flatMap((b, i) => (b?.pressed ? [i] : []));
  const buttons = (n: number, pressed: number[]) => Array.from({ length: n }, (_, i) => ({ pressed: pressed.includes(i), value: pressed.includes(i) ? 1 : 0 }));

  describe('Switch Online N64 pad, Firefox', () => {
    const fresh = () => ({ hats: new Set([0]), triggers: null });
    const raw = (pressed: number[], h = 8, x = 0.03, y = -0.028, hatAxis = h === -1 ? 0 : hat(h)): PadDevice => ({
      id: '057e-2019-N64 Controller', index: 0, connected: true, mapping: '', buttons: buttons(16, pressed), axes: [hatAxis, x, y, 0, 0],
    });
    it('maps each button where the standard defaults read that N64 control', () => {
      const st = fresh();
      expect(down(rawAsStandard(raw([1]), st))).toEqual([0]);   // A
      expect(down(rawAsStandard(raw([0]), st))).toEqual([1]);   // B
      expect(down(rawAsStandard(raw([6]), st))).toEqual([3]);   // Z
      expect(down(rawAsStandard(raw([4, 5]), st))).toEqual([4, 5]);   // L, R
      expect(down(rawAsStandard(raw([9]), st))).toEqual([9]);   // START
      expect(rawAsStandard(raw([2]), st).axes.slice(2)).toEqual([0, -1]);   // C-up
      expect(rawAsStandard(raw([7]), st).axes.slice(2)).toEqual([0, 1]);   // C-down
      expect(rawAsStandard(raw([3]), st).axes.slice(2)).toEqual([-1, 0]);   // C-left
      expect(rawAsStandard(raw([8]), st).axes.slice(2)).toEqual([1, 0]);   // C-right
    });
    it('reads axis 0 as the D-pad from the start (0 before it first moves), diagonals included', () => {
      const st = fresh();
      expect(down(rawAsStandard(raw([], -1), st))).toEqual([]);   // Firefox's 0 before the hat first moves
      expect(rawAsStandard(raw([], -1), st).axes.slice(0, 2)).toEqual([0, 0]);
      expect(down(rawAsStandard(raw([], 0), st))).toEqual([12]);
      expect(down(rawAsStandard(raw([], 2), st))).toEqual([15]);
      expect(down(rawAsStandard(raw([], 4), st))).toEqual([13]);
      expect(down(rawAsStandard(raw([], 6), st))).toEqual([14]);
      expect(down(rawAsStandard(raw([], 1), st))).toEqual([12, 15]);
      expect(down(rawAsStandard(raw([], 8), st))).toEqual([]);
    });
    it('reads axes 1 / 2 as the stick, centred at rest and full range at full tilt', () => {
      const st = fresh();
      expect(rawAsStandard(raw([]), st).axes.slice(0, 2)).toEqual([0, 0]);
      expect(rawAsStandard(raw([], 8, 0.026, -0.722), st).axes[1]).toBe(-1);
      expect(rawAsStandard(raw([], 8, 0.709, -0.027), st).axes[0]).toBe(1);
      expect(rawAsStandard(raw([], 8, -0.662, -0.019), st).axes[0]).toBe(-1);
      expect(rawAsStandard(raw([], 8, 0.025, 0.65), st).axes[1]).toBe(1);
    });
    it('drives the game as a standard pad does: A is A, the stick steers', () => {
      const pad = new PadReader().read(defaultControls(0), { keys: { has: () => false }, pad: rawAsStandard(raw([1], 8, 0.709, -0.027), fresh()) }, true);
      const std = new PadReader().read(defaultControls(0), { keys: { has: () => false }, pad: { buttons: [{ pressed: true, value: 1 }], axes: [1, 0, 0, 0] } }, true);
      expect(pad).toBe(std);
    });
  });

  it('Chrome lists the N64 pad by usage: X 0, Y 1, hat 9', () => {
    const st = { hats: new Set<number>(), triggers: null };
    const axes = [0.03, -0.722, 0, 0, -0.28, 0, 0, 0, 0, hat(8)];
    const p = rawAsStandard({ id: 'N64 Controller (Vendor: 057e Product: 2019)', index: 0, connected: true, mapping: '', buttons: buttons(16, []), axes }, st);
    expect(p.axes.slice(0, 2)).toEqual([0, -1]);
    axes[9] = hat(6);
    expect(down(rawAsStandard({ id: 'N64 Controller (Vendor: 057e Product: 2019)', index: 0, connected: true, mapping: '', buttons: buttons(16, []), axes }, st))).toEqual([14]);
  });

  it('any other pad: buttons in order, its hat on the D-pad once seen, trigger axes from 0, the other axes in order', () => {
    const st = { hats: new Set<number>(), triggers: null };
    const pad = (pressed: number[], axes: number[]): PadDevice => ({ id: 'Some Pad (Vendor: 1234 Product: 5678)', index: 1, connected: true, mapping: '', buttons: buttons(12, pressed), axes });
    // axes: X, Y, a trigger resting at -1, Rx, Ry, the hat (centred)
    const first = rawAsStandard(pad([], [0.01, -0.02, -1, 0, 0, 1.286]), st);
    expect(first.axes).toEqual([0, 0, 0, 0, 0]);
    expect(down(rawAsStandard(pad([0, 9], [0, 0, -1, 0, 0, hat(4)]), st))).toEqual([0, 9, 13]);
    expect(rawAsStandard(pad([], [0, 0, 1, 0.8, 0, 1.286]), st).axes).toEqual([0, 0, 1, expect.closeTo(0.79, 2), 0]);
    expect(rawAsStandard(pad([11], [0, 0, -1, 0, 0, 1.286]), st).buttons[11]?.pressed).toBe(true);
  });
});
