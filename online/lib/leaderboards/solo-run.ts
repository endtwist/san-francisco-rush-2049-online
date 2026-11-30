/**
 * One leaderboard run in a game module (web/src/web_match.c "leaderboard runs"): the browser's run, the ghost instance
 * that replays another run's log beside it, and the lobby's verifier all drive the module through this.
 *
 * The run starts from the board's direct start (begin), then each tick gives the local player's pad to the game
 * (gcb_match_advance, one human seat) and the run is over at the first tick after which the game says so (gcb_match_over).
 * A solo run has no rollback: the snapshot imports the glue calls do nothing (soloSnapshotImports).
 */
import { SOLO_DIRECTION, SOLO_MODE, type RunResult, type RunSetup } from './boards.js';

/** The exports a leaderboard run needs (web/src/match_exports.js names; every value a u32 / i32 number). */
export interface SoloModuleExports {
  memory: WebAssembly.Memory;
  _malloc(bytes: number): number;
  _gcb_web_match_begin_solo(
    resources: number,
    mode: number,
    track: number,
    direction: number,
    car: number,
    paint: number,
    seed: number,
    hashInterval: number,
  ): number;
  _gcb_match_advance(tickInputs: number): number;
  _gcb_match_state_hash(tick: number, out: number): number;
  _gcb_web_solo_result(out: number): void;
  _gcb_web_car_pose(out: number): number;
  _gcb_web_ghost_set(active: number, pose: number): void;
  _gcb_web_frame_recording(on: number): void;
  rushSnapshotImports?: unknown;
}

/** The snapshot imports of a run without rollback: nothing is kept. */
export const soloSnapshotImports = {
  rush_snapshot_save(): void {},
  rush_snapshot_restore(): number {
    return 0;
  },
  rush_snapshot_hash(): void {},
};

/** GcbTickInputs (gcb.h): tick, canonical, seat_count, inputs[16], nevents, events[16]. */
const TICK_INPUTS_BYTES = 16 + 4 * 16 + 8 * 16;
/** The pose web_car_pose writes: the 3x3 rotation and the model's position, then the car's physics position. */
export const POSE_FLOATS = 15;

export interface SoloRunOptions {
  /** The resources folder as the module's file system sees it ("/res" in the browser, a host path in Node). */
  resources: string;
  /** Ticks between the sim hashes the module keeps (gcb_match_state_hash); the default keeps only tick 0's. */
  hashInterval?: number;
  /** false: the ticks record no frame for a renderer (the verifier and the ghost instance draw nothing). */
  frameRecording?: boolean;
}

export class SoloRun {
  private readonly tickInputs: number;
  private readonly scratch: number;
  private readonly ghostPose: number;
  /** The last tick simulated (-1: at the start). */
  tick = -1;
  overTick: number | null = null;

  constructor(
    readonly module: SoloModuleExports,
    readonly setup: RunSetup,
    opts: SoloRunOptions,
  ) {
    module.rushSnapshotImports = soloSnapshotImports;
    const path = new TextEncoder().encode(opts.resources);
    const resources = module._malloc(path.length + 1);
    this.bytes().set(path, resources);
    this.bytes()[resources + path.length] = 0;
    this.tickInputs = module._malloc(TICK_INPUTS_BYTES);
    this.scratch = module._malloc(64);
    this.ghostPose = module._malloc(48);
    const rc = module._gcb_web_match_begin_solo(
      resources,
      SOLO_MODE[setup.mode],
      setup.track,
      SOLO_DIRECTION[setup.direction],
      setup.car,
      setup.paint,
      setup.seed >>> 0,
      opts.hashInterval ?? 1 << 30,
    );
    if (rc !== 0) throw new Error(`the run's start failed (${rc}): ${JSON.stringify(setup)}`);
    if (opts.frameRecording === false) module._gcb_web_frame_recording(0);
  }

  private bytes(): Uint8Array {
    return new Uint8Array(this.module.memory.buffer);
  }

  /** The next tick with this pad (PackedInput); whether the run is over after it. */
  advance(pad: number): boolean {
    const t = this.tick + 1;
    const w = new Uint32Array(this.module.memory.buffer, this.tickInputs, TICK_INPUTS_BYTES / 4);
    w.fill(0);
    w[0] = t;
    w[1] = 1;
    w[2] = 1;
    w[3] = pad >>> 0;
    if (this.module._gcb_match_advance(this.tickInputs) !== 0) throw new Error(`tick ${t} did not advance`);
    this.tick = t;
    if (this.overTick === null && this.result().overTick !== null) this.overTick = t;
    return this.overTick !== null;
  }

  /** The game's values now (web_solo_result). */
  result(): RunResult {
    this.module._gcb_web_solo_result(this.scratch);
    const r = new Int32Array(this.module.memory.buffer, this.scratch, 6);
    return {
      overTick: r[0] ? (this.overTick ?? this.tick) : null,
      timeMs: r[2],
      bestLapMs: r[3],
      laps: r[4],
      stuntScore: r[5],
    };
  }

  /** The local car's pose now (web_car_pose), or null before its model exists. */
  pose(): Float32Array | null {
    if (!this.module._gcb_web_car_pose(this.scratch)) return null;
    return new Float32Array(this.module.memory.buffer, this.scratch, POSE_FLOATS).slice();
  }

  /** Draw a ghost car at this pose (12 floats of a pose) from the next tick on; null removes it. */
  setGhost(pose: Float32Array | null): void {
    if (!pose) {
      this.module._gcb_web_ghost_set(0, 0);
      return;
    }
    new Float32Array(this.module.memory.buffer, this.ghostPose, 12).set(pose.subarray(0, 12));
    this.module._gcb_web_ghost_set(1, this.ghostPose);
  }

  /** The sim hash kept after `tick` (a multiple of the hash interval), as hex, or null. */
  stateHash(tick: number): string | null {
    if (!this.module._gcb_match_state_hash(tick, this.scratch)) return null;
    return new BigUint64Array(this.module.memory.buffer, this.scratch, 1)[0].toString(16);
  }
}
