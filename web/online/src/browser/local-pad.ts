/**
 * The local player's pad in a race, packed for the protocol (packInput): player 1's controls (controls.ts: the keys and the first
 * "standard" gamepad, as the player bound them on the CONTROLS screen; the defaults are the Windows app's keyboard map in a race,
 * Rush2049-Win/src/game.c pad_poll, and web/shell/shell.js's gamepad map). Always read as in a race: gas and brake press A and B.
 */
import { packInput, type PackedInput } from '../../../../online/lib/protocol/types.js';
import { actionHeld, inputValue, isAxis, N64, PadReader, pageControls, type PageControls } from './controls.js';

export class LocalPad {
  private readonly reader = new PadReader();
  enabled = true;

  constructor(private readonly page: PageControls = pageControls()) {}

  /** A spectator's car switch now (sidewaysPress). */
  sideways(): number {
    return this.enabled ? sidewaysPress(this.page) : 0;
  }

  /** The pad now (one call per host frame: the steering ramp advances per call). */
  read(): PackedInput {
    if (!this.enabled || this.page.suspended) {
      this.reader.reset();
      return 0;
    }
    const p = this.reader.read(this.page.controls.player(0), this.page.devices(0), true);
    padTrace.push(p);
    if (padTrace.length > 1200) padTrace.splice(0, padTrace.length - 600);
    return p;
  }
}

/** The pads LocalPad read last (up to 1200, oldest first): tests (window.rushControls.racePads) check what a key made of the pad. */
export const padTrace: PackedInput[] = [];

/**
 * A spectator's car switch: -1 (left), +1 (right) or 0, from player 1's steering, L / R and D-pad left / right controls (keys or
 * gamepad; a stick past 0.6). The caller acts on its changes.
 */
export function sidewaysPress(page: PageControls = pageControls()): number {
  const c = page.controls.player(0);
  const state = page.devices(0);
  const steering = (action: 'steer_left' | 'steer_right') =>
    [...c.keys[action], ...c.pad[action]].some((i) => inputValue(i, state) > (isAxis(i) ? 0.6 : 0));
  let dir = 0;
  if (steering('steer_left') || actionHeld(c, 'l', state) || actionHeld(c, 'd_left', state)) dir -= 1;
  if (steering('steer_right') || actionHeld(c, 'r', state) || actionHeld(c, 'd_right', state)) dir += 1;
  return dir;
}

/** The test driver: gas held and the drone pilot's steering (RUSH_ONLINE_AUTOPILOT=1). */
export function autopilotPad(stickX: number): PackedInput {
  return packInput(N64.A, Math.max(-127, Math.min(127, stickX | 0)), 0);
}
