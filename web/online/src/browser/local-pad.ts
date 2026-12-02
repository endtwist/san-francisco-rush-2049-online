/**
 * The local player's pad in a race, packed for the protocol (packInput): the keyboard map of the Windows app in a
 * race (Rush2049-Win/src/game.c pad_poll) and the first "standard" Gamepad API pad, as web/shell/shell.js maps it.
 * Keys: arrows / WASD steer, up / W gas (A), down / S brake (B), X = A, Escape / Backspace = B, Space / Z = Z,
 * Q / E (or R) = L / R, I J K L = C buttons, Return = START.
 */
import { packInput, type PackedInput } from '../../../../online/lib/protocol/types.js';

const N64 = {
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

const KEY_BUTTONS: Record<string, number> = {
  KeyX: N64.A,
  Escape: N64.B,
  Backspace: N64.B,
  Space: N64.Z,
  KeyZ: N64.Z,
  KeyQ: N64.L,
  KeyE: N64.R,
  KeyR: N64.R,
  KeyI: N64.CU,
  KeyK: N64.CD,
  KeyJ: N64.CL,
  KeyL: N64.CR,
  Enter: N64.START,
  NumpadEnter: N64.START,
};

/** Seconds of a held steering key to full lock (pad_poll ramps over ~0.15 s: 9 fields). */
const STEER_RAMP_FIELDS = 9;

export class LocalPad {
  private readonly held = new Set<string>();
  private steer = 0;
  enabled = true;

  constructor(target: EventTarget = window) {
    target.addEventListener('keydown', (e) => this.held.add((e as KeyboardEvent).code));
    target.addEventListener('keyup', (e) => this.held.delete((e as KeyboardEvent).code));
    target.addEventListener('blur', () => this.held.clear());
  }

  private key(...codes: string[]): boolean {
    return codes.some((c) => this.held.has(c));
  }

  /** The pad now (one call per host frame: the steering ramp advances per call). */
  read(): PackedInput {
    if (!this.enabled) return 0;
    let buttons = 0;
    for (const [code, bit] of Object.entries(KEY_BUTTONS)) if (this.held.has(code)) buttons |= bit;
    const up = this.key('ArrowUp', 'KeyW');
    const down = this.key('ArrowDown', 'KeyS');
    const left = this.key('ArrowLeft', 'KeyA');
    const right = this.key('ArrowRight', 'KeyD');
    if (up) buttons |= N64.A;
    if (down) buttons |= N64.B;
    const target = (right ? 1 : 0) - (left ? 1 : 0);
    const rate = 1 / STEER_RAMP_FIELDS;
    if (target === 0) this.steer = 0;
    else {
      if (Math.sign(this.steer) !== target) this.steer = 0;
      this.steer = Math.max(-1, Math.min(1, this.steer + target * rate));
    }
    let sx = this.steer * 80;
    let sy = (up ? 80 : 0) - (down ? 80 : 0);
    const pad = firstStandardPad();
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

function firstStandardPad(): Gamepad | null {
  const pads = typeof navigator !== 'undefined' && navigator.getGamepads ? navigator.getGamepads() : [];
  for (const p of pads) if (p && p.connected && p.mapping === 'standard') return p;
  return null;
}

/** The test driver: gas held and the drone pilot's steering (RUSH_ONLINE_AUTOPILOT=1). */
export function autopilotPad(stickX: number): PackedInput {
  return packInput(N64.A, Math.max(-127, Math.min(127, stickX | 0)), 0);
}
