/**
 * Ghost racing against the real game module (web/build.sh match): a run's input log replayed by a second instance (the
 * ghost instance of web/online/src/browser/leaderboard-page.ts) follows the original run's car path on every tick, and
 * drawing the ghost into a player's run (render/ghost_car.h) leaves the player's simulation exactly as it is without one.
 *
 *   RUSH_MATCH_MODULE=../build/rush2049_match.mjs RUSH_RESOURCES=../../Rush2049-Mac/Resources npm test -- leaderboard-ghost
 * Without the variable the suite is reported as skipped, with the reason in its title.
 */
import path from 'node:path';
import { pathToFileURL } from 'node:url';
import { describe, expect, it } from 'vitest';
import type { RunSetup } from '../../../online/lib/leaderboards/boards.js';
import { decodeInputLog, encodeInputLog } from '../../../online/lib/leaderboards/input-log.js';
import { SoloRun, type SoloModuleExports } from '../../../online/lib/leaderboards/solo-run.js';
import { packInput } from '../../../online/lib/protocol/types.js';

const modulePath = process.env.RUSH_MATCH_MODULE;
const resources = path.resolve(process.env.RUSH_RESOURCES ?? path.join(__dirname, '../../../Rush2049-Mac/Resources'));
const A = 0x8000;
type GameModule = SoloModuleExports & { _gcb_web_autopilot_stick(port: number): number; _gcb_web_ghost_models_drawn(): number };

async function instance(): Promise<GameModule> {
  const factory = (await import(pathToFileURL(path.resolve(modulePath!)).href)).default as (o: object) => Promise<GameModule>;
  return factory({ print: () => {}, printErr: () => {} });
}

const TICKS = 2400;
const setup: RunSetup = { mode: 'race', track: 2, direction: 'mirror', car: 7, paint: 1, seed: 1234567 };

describe.skipIf(!modulePath)(`ghost racing with the real game${modulePath ? '' : ' (set RUSH_MATCH_MODULE to run)'}`, () => {
  it('replays a run as a ghost on its car path tick by tick; the ghost leaves the player sim hash unchanged', async () => {
    // the original run: the drone pilot's steering, gas held; its pads, its car's pose after every tick, its hashes
    const originalModule = await instance();
    const original = new SoloRun(originalModule, setup, { resources, hashInterval: 30, frameRecording: false });
    const pads: number[] = [];
    const path0: (Float32Array | null)[] = [];
    for (let t = 0; t < TICKS; t++) {
      pads.push(packInput(A, Math.max(-80, Math.min(80, originalModule._gcb_web_autopilot_stick(0))), 0));
      original.advance(pads[t]);
      path0.push(original.pose());
    }
    // the log as the lobby keeps it
    const log = await decodeInputLog(await encodeInputLog(pads));

    // a player's run on another car and seed, the ghost replayed beside it in lockstep and drawn into it
    const ghost = new SoloRun(await instance(), setup, { resources, frameRecording: false });
    const playerSetup: RunSetup = { ...setup, car: 3, paint: -1, seed: 99 };
    const playerModule = await instance();
    const player = new SoloRun(playerModule, playerSetup, { resources, hashInterval: 30 });
    const playerPads = (t: number) => packInput(A, (t % 200) - 100 > 0 ? 40 : -40, 0);
    let differ = 0;
    for (let t = 0; t < TICKS; t++) {
      ghost.advance(log[t]);
      const pose = ghost.pose();
      if (JSON.stringify(pose && Array.from(pose)) !== JSON.stringify(path0[t] && Array.from(path0[t]!))) differ++;
      player.setGhost(pose);
      player.advance(playerPads(t));
    }
    expect(differ).toBe(0);
    expect(playerModule._gcb_web_ghost_models_drawn()).toBeGreaterThan(0);   // drawn whenever in view (the paths part, so not every frame)

    // the same player run without a ghost: the same sim hashes
    const alone = new SoloRun(await instance(), playerSetup, { resources, hashInterval: 30 });
    for (let t = 0; t < TICKS; t++) alone.advance(playerPads(t));
    for (let t = 0; t < TICKS; t += 30) expect(player.stateHash(t)).toBe(alone.stateHash(t));
  }, 600_000);
});
