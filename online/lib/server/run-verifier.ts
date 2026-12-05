/**
 * The leaderboards' verifier: a submitted run is replayed from its input log by the same game the browser ran, the Wasm
 * match module in Node (web/build.sh match -> web/build/rush2049_match.mjs, no renderer), and the result it reaches is the
 * one the boards take. The browser's claim must equal it exactly.
 *
 * One module instance per replay (a module runs one match). Measured on an M3 Max: a 3-minute race (11,215 ticks) replays
 * in about 4 s (0.34 ms a tick with no frame recorded, plus about 0.35 s for the start), a 5-minute stunt in about 3 s: inside
 * the leaderboard function's limit (vercel.json), so a submission is verified within its own request.
 *
 * Configured by RUSH_MATCH_MODULE (the module's .mjs) and RUSH_RESOURCES (the game's resources folder,
 * Rush2049-Mac/Resources), or a deployment's staged copy (verifierFromEnv). The build id is the module's own
 * rush2049_match.build-id.json (web/build.sh write_build_id).
 */
import { existsSync } from 'node:fs';
import { readFile } from 'node:fs/promises';
import path from 'node:path';
import { pathToFileURL } from 'node:url';
import type { RunResult, RunSetup } from '../leaderboards/boards.js';
import { SoloRun, type SoloModuleExports } from '../leaderboards/solo-run.js';

export interface ReplayOutcome extends RunResult {
  /** Ticks replayed (the log's length, or fewer when the run was over before its end). */
  ticks: number;
  replayMs: number;
}

export interface RunVerifier {
  /** The build this verifier replays on. */
  buildId(): Promise<string>;
  /** Replay the pads from the run's start; stops at the first tick after which the run is over. */
  replay(setup: RunSetup, pads: Uint32Array): Promise<ReplayOutcome>;
}

type ModuleFactory = (opts: Record<string, unknown>) => Promise<SoloModuleExports>;

export class WasmRunVerifier implements RunVerifier {
  private factory: Promise<ModuleFactory> | null = null;
  private id: Promise<string> | null = null;

  constructor(
    private readonly modulePath: string,
    private readonly resources: string,
  ) {}

  /** The module's own build id (web/build.sh writes <module>.build-id.json when it links the module; build-id.json: older builds). */
  buildId(): Promise<string> {
    const dir = path.dirname(this.modulePath);
    const own = path.join(
      dir,
      `${path.basename(this.modulePath, path.extname(this.modulePath))}.build-id.json`,
    );
    this.id ??= readFile(own, 'utf8')
      .catch(() => readFile(path.join(dir, 'build-id.json'), 'utf8'))
      .then((text) => (JSON.parse(text) as { buildId: string }).buildId);
    return this.id;
  }

  private load(): Promise<ModuleFactory> {
    this.factory ??= import(pathToFileURL(path.resolve(this.modulePath)).href).then(
      (m: { default: ModuleFactory }) => m.default,
    );
    return this.factory;
  }

  async replay(setup: RunSetup, pads: Uint32Array): Promise<ReplayOutcome> {
    const factory = await this.load();
    const t0 = performance.now();
    const module = await factory({ print: () => {}, printErr: () => {} });
    const run = new SoloRun(module, setup, {
      resources: path.resolve(this.resources),
      frameRecording: false,
    });
    for (let t = 0; t < pads.length; t++) if (run.advance(pads[t])) break;
    return { ...run.result(), ticks: run.tick + 1, replayMs: Math.round(performance.now() - t0) };
  }
}

/**
 * A deployment's verifier, staged beside the functions by scripts/stage_verifier.sh (verifier/: the match module, its build id and the
 * game's resources) and shipped with the leaderboards function (vercel.json includeFiles). Paths from the function's working directory.
 */
export const STAGED_MATCH_MODULE = 'verifier/rush2049_match.mjs';
export const STAGED_RESOURCES = 'verifier/res';

/**
 * The verifier the environment configures (RUSH_MATCH_MODULE), else the staged one when it is there, or null (the leaderboards then
 * take no submissions).
 */
export function verifierFromEnv(env: Record<string, string | undefined>): RunVerifier | null {
  if (env.RUSH_MATCH_MODULE)
    return new WasmRunVerifier(env.RUSH_MATCH_MODULE, env.RUSH_RESOURCES ?? 'Rush2049-Mac/Resources');
  if (env.RUSH_MATCH_MODULE !== '' && existsSync(STAGED_MATCH_MODULE))
    return new WasmRunVerifier(STAGED_MATCH_MODULE, env.RUSH_RESOURCES ?? STAGED_RESOURCES);
  return null;
}
