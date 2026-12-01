/**
 * The leaderboards against the real game: a run played in the Wasm match module (web/build.sh match), submitted through
 * the router and verified by WasmRunVerifier, which replays it in a fresh module instance.
 *
 * The module is a build product (emsdk), so this suite runs when RUSH_MATCH_MODULE names it:
 *   RUSH_MATCH_MODULE=../web/build/rush2049_match.mjs RUSH_RESOURCES=../Rush2049-Mac/Resources npx vitest run test/leaderboards-real.test.ts
 * Without the variable it is reported as skipped, with the reason in its title.
 */
import path from 'node:path';
import { pathToFileURL } from 'node:url';
import { describe, expect, it } from 'vitest';
import type { RunSetup } from '../lib/leaderboards/boards.js';
import { encodeInputLog } from '../lib/leaderboards/input-log.js';
import { SoloRun, type SoloModuleExports } from '../lib/leaderboards/solo-run.js';
import { packInput } from '../lib/protocol/types.js';
import { makeContext } from '../lib/server/context.js';
import { MemoryStore } from '../lib/server/memory-store.js';
import { handle } from '../lib/server/router.js';
import { inviteCookie } from './helpers/client.js';
import { WasmRunVerifier } from '../lib/server/run-verifier.js';

const modulePath = process.env.RUSH_MATCH_MODULE;
const resources = path.resolve(
  process.env.RUSH_RESOURCES ?? path.join(__dirname, '../../Rush2049-Mac/Resources'),
);
const A = 0x8000;

/** A run played by the drone pilot's steering with gas held (the online page's RUSH_ONLINE_AUTOPILOT pad), to its end. On a mirrored
 * track the pilot's stick is negated: it steers by the unmirrored track, and the player's stick is mirrored. */
async function playRun(setup: RunSetup) {
  const factory = (await import(pathToFileURL(path.resolve(modulePath!)).href)).default as (
    o: object,
  ) => Promise<SoloModuleExports & { _gcb_web_autopilot_stick(port: number): number }>;
  const module = await factory({ print: () => {}, printErr: () => {} });
  const run = new SoloRun(module, setup, { resources, frameRecording: false });
  const pads: number[] = [];
  while (pads.length < 30000) {
    const pad = packInput(
      A,
      Math.max(
        -80,
        Math.min(80, (setup.direction === 'mirror' ? -1 : 1) * module._gcb_web_autopilot_stick(0)),
      ),
      0,
    );
    pads.push(pad);
    if (run.advance(pad)) break;
  }
  return { pads, result: run.result() };
}

describe.skipIf(!modulePath)(
  `leaderboards with the real game${modulePath ? '' : ' (set RUSH_MATCH_MODULE to run)'}`,
  () => {
    it('accepts a played race, rejects it with a changed time, an edited input or another build', async () => {
      const verifier = new WasmRunVerifier(modulePath!, resources);
      const ctx = makeContext({ env: {}, store: new MemoryStore(), verifier });
      const setup: RunSetup = {
        mode: 'race',
        track: 0,
        direction: 'forward',
        car: 2,
        paint: -1,
        seed: 0x2049,
      };
      const { pads, result } = await playRun(setup);
      expect(result.overTick).toBe(pads.length - 1);
      expect(result.timeMs).toBeGreaterThan(60_000);
      let ip = 0;
      const submit = async (over: Record<string, unknown> = {}) => {
        const body = {
          secret: 'real-module-test-secret-0123456789abcdef',
          name: 'REPLAY',
          buildId: await verifier.buildId(),
          setup,
          ticks: pads.length,
          log: await encodeInputLog(pads),
          claim: { timeMs: result.timeMs, bestLapMs: result.bestLapMs },
          ...over,
        };
        const res = await handle(
          new Request('http://test/api/leaderboards/submit', {
            method: 'POST',
            headers: {
              'content-type': 'application/json',
              'x-forwarded-for': `10.9.0.${++ip}`,
              cookie: await inviteCookie(ctx),
            },
            body: JSON.stringify(body),
          }),
          ctx,
        );
        return { status: res.status, body: (await res.json()) as Record<string, any> };
      };

      const accepted = await submit();
      expect(accepted.status).toBe(201);
      expect(accepted.body.result).toMatchObject({ timeMs: result.timeMs, bestLapMs: result.bestLapMs });
      console.log(
        `[leaderboards] ${pads.length} ticks (race ${result.timeMs} ms) verified in ${accepted.body.replayMs} ms`,
      );
      // a 3-minute race inside the function's limit (vercel.json: 60 s) with room to spare
      expect(accepted.body.replayMs).toBeLessThan(20_000);

      const time = await submit({ claim: { timeMs: result.timeMs - 1, bestLapMs: result.bestLapMs } });
      expect([time.status, time.body.error]).toEqual([422, 'result_mismatch']);

      const edited = pads.slice();
      for (let t = 2000; t < 2060; t++) edited[t] = packInput(A, 80, 0); // a second of full lock mid-race
      const input = await submit({ log: await encodeInputLog(edited) });
      expect(input.status).toBe(422);

      const build = await submit({ buildId: 'ffffffffffffffff' });
      expect([build.status, build.body.error]).toEqual([409, 'build_mismatch']);
    }, 300_000);

    it('verifies a stunt run (score) and races backward and mirrored on boards of their own', async () => {
      const verifier = new WasmRunVerifier(modulePath!, resources);
      const ctx = makeContext({ env: {}, store: new MemoryStore(), verifier });
      let ip = 0;
      const post = async (setup: RunSetup, pads: number[], claim: Record<string, number>) => {
        const res = await handle(
          new Request('http://test/api/leaderboards/submit', {
            method: 'POST',
            headers: {
              'content-type': 'application/json',
              'x-forwarded-for': `10.8.0.${++ip}`,
              cookie: await inviteCookie(ctx),
            },
            body: JSON.stringify({
              secret: 'real-module-test-secret-variants-0123456789',
              name: 'VARIANT',
              buildId: await verifier.buildId(),
              setup,
              ticks: pads.length,
              log: await encodeInputLog(pads),
              claim,
            }),
          }),
          ctx,
        );
        return { status: res.status, body: (await res.json()) as Record<string, any> };
      };

      const stunt: RunSetup = {
        mode: 'stunt',
        track: 1,
        direction: 'forward',
        car: 4,
        paint: 0,
        seed: 31337,
      };
      const s = await playRun(stunt);
      expect(s.result.overTick).toBe(s.pads.length - 1);
      expect(s.result.stuntScore).toBeGreaterThan(0);
      const ok = await post(stunt, s.pads, { stuntScore: s.result.stuntScore });
      expect(ok.status).toBe(201);
      expect(ok.body.boards).toEqual([
        expect.objectContaining({ board: 'stunt.a2', value: s.result.stuntScore, improved: true }),
      ]);
      console.log(
        `[leaderboards] stunt: ${s.pads.length} ticks, score ${s.result.stuntScore}, verified in ${ok.body.replayMs} ms`,
      );
      const tampered = await post(stunt, s.pads, { stuntScore: s.result.stuntScore + 1 });
      expect([tampered.status, tampered.body.error]).toEqual([422, 'result_mismatch']);

      for (const direction of ['backward', 'mirror'] as const) {
        const setup: RunSetup = { mode: 'race', track: 1, direction, car: 2, paint: -1, seed: 4242 };
        const r = await playRun(setup);
        expect(r.result.timeMs).toBeGreaterThan(0);
        const res = await post(setup, r.pads, { timeMs: r.result.timeMs, bestLapMs: r.result.bestLapMs });
        expect(res.status).toBe(201);
        expect(res.body.boards.map((b: any) => b.board)).toEqual([
          `race-time.t2.${direction}`,
          `race-lap.t2.${direction}`,
        ]);
        console.log(
          `[leaderboards] track 2 ${direction}: ${r.pads.length} ticks, ${r.result.timeMs} ms, verified in ${res.body.replayMs} ms`,
        );
      }
      // the forward boards of that track stayed empty
      const fwd = await handle(new Request('http://test/api/leaderboards/race-time.t2.forward'), ctx);
      expect(((await fwd.json()) as { total: number }).total).toBe(0);
    }, 600_000);

    it('verifies runs with what a fresh save has locked: TRACK 6 in PANTHER, STUNT 4 in VENOM', async () => {
      // every track, arena and car is open in the online version ("Unlock all", references/unlocks-and-cheats.md); a run starts the race
      // directly, so the boards take them as they take the others
      const verifier = new WasmRunVerifier(modulePath!, resources);
      const ctx = makeContext({ env: {}, store: new MemoryStore(), verifier });
      let ip = 0;
      const post = async (setup: RunSetup, pads: number[], claim: Record<string, number>) => {
        const res = await handle(
          new Request('http://test/api/leaderboards/submit', {
            method: 'POST',
            headers: {
              'content-type': 'application/json',
              'x-forwarded-for': `10.7.0.${++ip}`,
              cookie: await inviteCookie(ctx),
            },
            body: JSON.stringify({
              secret: 'real-module-test-secret-unlocked-0123456789',
              name: 'UNLOCKED',
              buildId: await verifier.buildId(),
              setup,
              ticks: pads.length,
              log: await encodeInputLog(pads),
              claim,
            }),
          }),
          ctx,
        );
        return { status: res.status, body: (await res.json()) as Record<string, any> };
      };
      const race: RunSetup = { mode: 'race', track: 5, direction: 'forward', car: 12, paint: 1, seed: 6006 };
      const r = await playRun(race);
      expect(r.result.timeMs).toBeGreaterThan(0);
      const raced = await post(race, r.pads, { timeMs: r.result.timeMs, bestLapMs: r.result.bestLapMs });
      expect(raced.status).toBe(201);
      expect(raced.body.boards.map((b: any) => b.board)).toEqual([
        'race-time.t6.forward',
        'race-lap.t6.forward',
      ]);
      console.log(
        `[leaderboards] track 6, car 12: ${r.pads.length} ticks, ${r.result.timeMs} ms, verified in ${raced.body.replayMs} ms`,
      );
      const stunt: RunSetup = {
        mode: 'stunt',
        track: 3,
        direction: 'forward',
        car: 9,
        paint: -1,
        seed: 4004,
      };
      const s = await playRun(stunt);
      expect(s.result.overTick).toBe(s.pads.length - 1);
      const scored = await post(stunt, s.pads, { stuntScore: s.result.stuntScore });
      expect(scored.status).toBe(201);
      expect(scored.body.boards).toEqual([
        expect.objectContaining({ board: 'stunt.a4', value: s.result.stuntScore }),
      ]);
      console.log(
        `[leaderboards] stunt 4, car 9: ${s.pads.length} ticks, score ${s.result.stuntScore}, verified in ${scored.body.replayMs} ms`,
      );
    }, 600_000);
  },
);
