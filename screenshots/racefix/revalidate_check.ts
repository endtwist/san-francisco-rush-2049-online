/**
 * Replay compatibility of the racefix build: leaderboard runs played and posted on build A (main 3c6774a36, the build live runs (production 44210b4f2881d283) were
 * recorded on), then re-validated on build B (online/racefix) through the lobby's revalidate path (lib/server/revalidate.ts on
 * WasmRunVerifier), as online/test/revalidate-real.test.ts does for "a build of the same game". Every run must carry over: valid on B,
 * none flagged, each board's entry valid on both builds; and a ghost's replay on B gives the stored result.
 *
 *   cd online && RUSH_MATCH_MODULE=A/rush2049_match.mjs RUSH_MATCH_MODULE_NEW=B/rush2049_match.mjs RUSH_RESOURCES=../Rush2049-Mac/Resources \
 *     npx tsx ~/Source/rush-2049-online-lanes/racefix/revalidate_check.ts
 */
import path from 'node:path';
import { pathToFileURL } from 'node:url';
const ONLINE = path.resolve(process.cwd());
const imp = (p: string) => import(pathToFileURL(path.join(ONLINE, p)).href);

const A = 0x8000;
const TOKEN = 'racefix-revalidation-token';

async function main() {
  const { encodeInputLog } = await imp('lib/leaderboards/input-log.ts');
  const { SoloRun } = await imp('lib/leaderboards/solo-run.ts');
  const { packInput } = await imp('lib/protocol/types.ts');
  const { makeContext } = await imp('lib/server/context.ts');
  const { MemoryStore } = await imp('lib/server/memory-store.ts');
  const { handle } = await imp('lib/server/router.ts');
  const { inviteCookie } = await imp('test/helpers/client.ts');
  const { WasmRunVerifier } = await imp('lib/server/run-verifier.ts');
  const moduleA = process.env.RUSH_MATCH_MODULE!;
  const moduleB = process.env.RUSH_MATCH_MODULE_NEW!;
  const resources = path.resolve(process.env.RUSH_RESOURCES ?? '../Rush2049-Mac/Resources');

  async function playRun(setup: unknown) {
    const factory = (await import(pathToFileURL(path.resolve(moduleA)).href)).default;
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
  async function call(ctx: unknown, method: string, p: string, body?: unknown) {
    const res = await handle(
      new Request(`http://test${p}`, {
        method,
        headers: { 'content-type': 'application/json', 'x-forwarded-for': '10.4.0.1', authorization: `Bearer ${TOKEN}`, cookie: await inviteCookie(ctx) },
        body: body === undefined ? undefined : JSON.stringify(body),
      }),
      ctx,
    );
    return { status: res.status, body: (await res.json()) as Record<string, any> };
  }

  const store = new MemoryStore();
  const verifierA = new WasmRunVerifier(moduleA, resources);
  const buildA = await verifierA.buildId();
  let ctx = makeContext({ env: { LEADERBOARD_ADMIN_TOKEN: TOKEN }, store, verifier: verifierA });
  const setups = [
    { mode: 'race', track: 0, direction: 'forward', car: 2, paint: -1, seed: 0x2049 },
    { mode: 'race', track: 3, direction: 'backward', car: 5, paint: -1, seed: 0x77 },
    { mode: 'stunt', track: 1, direction: 'forward', car: 2, paint: -1, seed: 0x5157 },
  ];
  let player = 0;
  const out: Record<string, unknown>[] = [];
  for (const setup of setups) {
    const { pads, result } = await playRun(setup);
    player++;
    const r = await call(ctx, 'POST', '/api/leaderboards/submit', {
      secret: `racefix-revalidation-secret-${player}-0123456789abcdef`,
      name: `RFX${player}`,
      buildId: buildA,
      setup,
      ticks: pads.length,
      log: await encodeInputLog(pads),
      claim: { timeMs: result.timeMs, bestLapMs: result.bestLapMs, stuntScore: result.stuntScore },
    });
    out.push({ setup, ticks: pads.length, result, posted: r.status, runId: r.body.runId });
    if (r.status !== 201) throw new Error(`posting on build A: ${r.status} ${JSON.stringify(r.body)}`);
  }
  const verifierB = new WasmRunVerifier(moduleB, resources);
  const buildB = await verifierB.buildId();
  ctx = makeContext({ env: { LEADERBOARD_ADMIN_TOKEN: TOKEN }, store, verifier: verifierB });
  // resumable, as dev/revalidate-ghosts.ts steps it: again until done
  let b = await call(ctx, 'POST', '/api/leaderboards/revalidate', {});
  const steps = [b.body];
  for (let k = 0; k < 10 && !b.body.done; k++) {
    b = await call(ctx, 'POST', '/api/leaderboards/revalidate', {});
    steps.push(b.body);
  }
  const flagged = steps.flatMap((x) => x.flagged ?? []);
  const boards = ['race-time.t1.forward', 'race-lap.t1.forward', 'race-time.t4.backward', 'stunt.a2'];
  const views: Record<string, unknown> = {};
  for (const board of boards) views[board] = (await call(ctx, 'GET', `/api/leaderboards/${board}`)).body.entries?.[0]?.validBuilds;
  const ok = buildB !== buildA && b.body.done && b.body.runs === setups.length && b.body.carried === setups.length && b.body.valid === setups.length &&
    flagged.length === 0 && Object.values(views).every((v) => Array.isArray(v) && v.includes(buildA) && v.includes(buildB));
  console.log(JSON.stringify({ buildA, buildB, runs: out, revalidateSteps: steps, flagged, validBuilds: views, ok }, null, 1));
  process.exit(ok ? 0 : 1);
}
main().catch((e) => {
  console.error(e);
  process.exit(1);
});
