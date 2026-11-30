/**
 * Ghost re-validation with the real game (lib/server/revalidate.ts on WasmRunVerifier): runs played and posted on build A, then
 * re-validated on build B, a build of the same game code with another build id, and on build C, a test build with one game
 * constant changed (the points of stunt trick 9, game/native/stunt.h: 5 -> 6).
 *
 * Three match modules (web/build.sh match), so this suite runs only when they are named:
 *   RUSH_MATCH_MODULE=A/rush2049_match.mjs RUSH_MATCH_MODULE_SAME=B/rush2049_match.mjs RUSH_MATCH_MODULE_CHANGED=C/rush2049_match.mjs \
 *   RUSH_RESOURCES=../Rush2049-Mac/Resources npx vitest run test/revalidate-real.test.ts
 * (B: a tree whose only change is a comment in web/src; C: a tree with the constant changed.)
 */
import path from 'node:path';
import { pathToFileURL } from 'node:url';
import { describe, expect, it } from 'vitest';
import type { RunSetup } from '../lib/leaderboards/boards.js';
import { encodeInputLog } from '../lib/leaderboards/input-log.js';
import { SoloRun, type SoloModuleExports } from '../lib/leaderboards/solo-run.js';
import { packInput } from '../lib/protocol/types.js';
import { makeContext, type Ctx } from '../lib/server/context.js';
import { MemoryStore } from '../lib/server/memory-store.js';
import { handle } from '../lib/server/router.js';
import { inviteCookie } from './helpers/client.js';
import { WasmRunVerifier } from '../lib/server/run-verifier.js';

const moduleA = process.env.RUSH_MATCH_MODULE;
const moduleSame = process.env.RUSH_MATCH_MODULE_SAME;
const moduleChanged = process.env.RUSH_MATCH_MODULE_CHANGED;
const resources = path.resolve(
  process.env.RUSH_RESOURCES ?? path.join(__dirname, '../../Rush2049-Mac/Resources'),
);
const A = 0x8000;
const TOKEN = 'real-revalidation-token';

/** A run played on build A by the drone pilot's steering with gas held, to its end. */
async function playRun(setup: RunSetup) {
  const factory = (await import(pathToFileURL(path.resolve(moduleA!)).href)).default as (
    o: object,
  ) => Promise<SoloModuleExports & { _gcb_web_autopilot_stick(port: number): number }>;
  const module = await factory({ print: () => {}, printErr: () => {} });
  const run = new SoloRun(module, setup, { resources, frameRecording: false });
  const pads: number[] = [];
  while (pads.length < 30000) {
    const pad = packInput(A, Math.max(-80, Math.min(80, module._gcb_web_autopilot_stick(0))), 0);
    pads.push(pad);
    if (run.advance(pad)) break;
  }
  return { pads, result: run.result() };
}

async function call(ctx: Ctx, method: string, p: string, body?: unknown, ip = '10.4.0.1') {
  const res = await handle(
    new Request(`http://test${p}`, {
      method,
      headers: {
        'content-type': 'application/json',
        'x-forwarded-for': ip,
        authorization: `Bearer ${TOKEN}`,
        cookie: await inviteCookie(ctx),
      },
      body: body === undefined ? undefined : JSON.stringify(body),
    }),
    ctx,
  );
  return { status: res.status, body: (await res.json()) as Record<string, any> };
}

describe.skipIf(!moduleA || !moduleSame || !moduleChanged)(
  `ghost re-validation with the real game${moduleA && moduleSame && moduleChanged ? '' : ' (set RUSH_MATCH_MODULE, _SAME and _CHANGED to run)'}`,
  () => {
    it('carries every run over to a build of the same game; a changed stunt constant flags the stunt run only', async () => {
      const store = new MemoryStore();
      const verifierA = new WasmRunVerifier(moduleA!, resources);
      const buildA = await verifierA.buildId();
      let ctx = makeContext({ env: { LEADERBOARD_ADMIN_TOKEN: TOKEN }, store, verifier: verifierA });
      const runs: Record<string, { setup: RunSetup; runId: string; result: any }> = {};
      let player = 0;
      for (const setup of [
        { mode: 'race', track: 0, direction: 'forward', car: 2, paint: -1, seed: 0x2049 },
        { mode: 'stunt', track: 1, direction: 'forward', car: 2, paint: -1, seed: 0x5157 },
      ] as RunSetup[]) {
        const { pads, result } = await playRun(setup);
        player++;
        const r = await call(ctx, 'POST', '/api/leaderboards/submit', {
          secret: `real-revalidation-secret-${player}-0123456789abcdef`,
          name: `REAL${player}`,
          buildId: buildA,
          setup,
          ticks: pads.length,
          log: await encodeInputLog(pads),
          claim: { timeMs: result.timeMs, bestLapMs: result.bestLapMs, stuntScore: result.stuntScore },
        });
        expect(r.status).toBe(201);
        runs[setup.mode] = { setup, runId: r.body.runId, result };
      }
      expect(runs.stunt.result.stuntScore).toBeGreaterThan(0);

      const same = new WasmRunVerifier(moduleSame!, resources);
      const buildB = await same.buildId();
      expect(buildB).not.toBe(buildA);
      ctx = makeContext({ env: { LEADERBOARD_ADMIN_TOKEN: TOKEN }, store, verifier: same });
      const b = await call(ctx, 'POST', '/api/leaderboards/revalidate', {});
      expect(b.body).toMatchObject({
        buildId: buildB,
        runs: 2,
        carried: 2,
        valid: 2,
        remaining: 0,
        done: true,
      });
      expect(b.body.flagged).toEqual([]);
      for (const board of ['race-time.t1.forward', 'race-lap.t1.forward', 'stunt.a2']) {
        const view = await call(ctx, 'GET', `/api/leaderboards/${board}`);
        expect(view.body.entries[0].validBuilds).toEqual([buildA, buildB]);
      }

      const changed = new WasmRunVerifier(moduleChanged!, resources);
      const buildC = await changed.buildId();
      ctx = makeContext({ env: { LEADERBOARD_ADMIN_TOKEN: TOKEN }, store, verifier: changed });
      const c = await call(ctx, 'POST', '/api/leaderboards/revalidate', {});
      console.log(`revalidate-real: build C report ${JSON.stringify(c.body)}`);
      expect(c.body).toMatchObject({
        buildId: buildC,
        runs: 2,
        carried: 1,
        valid: 1,
        remaining: 0,
        done: true,
      });
      expect(c.body.flagged).toHaveLength(1);
      expect(c.body.flagged[0]).toMatchObject({
        runId: runs.stunt.runId,
        reason: 'result_mismatch',
        boards: ['stunt.a2'],
      });
      expect(c.body.flagged[0].replayed.stuntScore).not.toBe(runs.stunt.result.stuntScore);
      const stunt = await call(ctx, 'GET', '/api/leaderboards/stunt.a2');
      expect(stunt.body.entries[0]).toMatchObject({
        value: runs.stunt.result.stuntScore,
        validBuilds: [buildA, buildB],
      });
      const race = await call(ctx, 'GET', '/api/leaderboards/race-time.t1.forward');
      expect(race.body.entries[0].validBuilds).toEqual([buildA, buildB, buildC]);
    }, 240_000);
  },
);
