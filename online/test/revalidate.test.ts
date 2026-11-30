/**
 * The ghost re-validation (lib/server/revalidate.ts, POST /api/leaderboards/revalidate) through the router, with stand-in
 * verifiers: a "game" whose result is a pure function of the pads (as test/leaderboards.test.ts), on build A for the posts, then
 * a new build B whose game is the same (every run carries over), or a build C whose game constant changed (a run that steers
 * more than a threshold replays to another time: flagged, its ghost not offered on C, its entry kept).
 */
import { beforeEach, describe, expect, it } from 'vitest';
import type { RunSetup } from '../lib/leaderboards/boards.js';
import { encodeInputLog } from '../lib/leaderboards/input-log.js';
import { packInput } from '../lib/protocol/types.js';
import { makeContext, type Ctx } from '../lib/server/context.js';
import { MemoryStore } from '../lib/server/memory-store.js';
import { handle } from '../lib/server/router.js';
import { inviteCookie } from './helpers/client.js';
import type { ReplayOutcome, RunVerifier } from '../lib/server/run-verifier.js';

const BUILD_A = 'aaaaaaaaaaaaaaaa';
const BUILD_B = 'bbbbbbbbbbbbbbbb';
const BUILD_C = 'cccccccccccccccc';
const START = 0x1000;
const A = 0x8000;
const TOKEN = 'admin-token-for-tests';

/** The stand-in game. `steerFactor` is its "game constant": a run's time is 1000 ms a tick plus steering x factor, so changing
 * the factor changes the result of every run that steers and of no other. */
class StandInVerifier implements RunVerifier {
  replays = 0;
  constructor(
    private readonly id: string,
    private readonly steerFactor = 1,
  ) {}
  async buildId() {
    return this.id;
  }
  async replay(_setup: RunSetup, pads: Uint32Array): Promise<ReplayOutcome> {
    this.replays++;
    let over: number | null = null;
    let steer = 0;
    let t = 0;
    for (; t < pads.length; t++) {
      steer += (pads[t] >>> 8) & 0xff;
      if (Math.floor(pads[t] / 65536) & START) {
        over = t;
        break;
      }
    }
    const timeMs = over === null ? -1 : 1000 * (over + 1) + steer * this.steerFactor;
    return {
      overTick: over,
      timeMs,
      bestLapMs: timeMs < 0 ? -1 : Math.floor(timeMs / 3),
      laps: 3,
      stuntScore: 0,
      ticks: over === null ? pads.length : over + 1,
      replayMs: 1,
    };
  }
}

let ctx: Ctx;
let store: MemoryStore;
let clock: { t: number };
let ip = 0;

function deploy(verifier: RunVerifier, env: Record<string, string> = { LEADERBOARD_ADMIN_TOKEN: TOKEN }) {
  const now = () => clock.t;
  ctx = makeContext({ env, now, store, verifier });
}

beforeEach(() => {
  clock = { t: 1_800_000_000_000 };
  store = new MemoryStore(() => clock.t);
  deploy(new StandInVerifier(BUILD_A));
});

async function call(method: string, path: string, body?: unknown, headers: Record<string, string> = {}) {
  const res = await handle(
    new Request(`http://test${path}`, {
      method,
      headers: {
        'content-type': 'application/json',
        'x-forwarded-for': `10.9.0.${++ip}`,
        cookie: await inviteCookie(ctx),
        ...headers,
      },
      body: body === undefined ? undefined : JSON.stringify(body),
    }),
    ctx,
  );
  return { status: res.status, body: (await res.json()) as Record<string, any> };
}

const admin = { authorization: `Bearer ${TOKEN}` };
const revalidate = (body: unknown = {}) => call('POST', '/api/leaderboards/revalidate', body, admin);

function pads(ticks: number, steer: number): number[] {
  return Array.from({ length: ticks }, (_, t) => packInput(A | (t === ticks - 1 ? START : 0), steer, 0));
}

/** Post a run of player n on track `track` (played on `build`), steering `steer` every tick. */
async function post(n: number, track: number, ticks: number, steer: number, build = BUILD_A) {
  const setup: RunSetup = { mode: 'race', track, direction: 'forward', car: 2, paint: -1, seed: n };
  const p = pads(ticks, steer);
  const out = await new StandInVerifier(build).replay(setup, Uint32Array.from(p));
  const r = await call('POST', '/api/leaderboards/submit', {
    secret: `secret-${String(n).padStart(4, '0')}-abcdefghijklmnopqrstuvwxyz`,
    name: `P${n}`,
    buildId: build,
    setup,
    ticks: p.length,
    log: await encodeInputLog(p),
    claim: { timeMs: out.timeMs, bestLapMs: out.bestLapMs, stuntScore: 0 },
  });
  expect(r.status).toBe(201);
  return r.body.runId as string;
}

async function seed() {
  const runs = [
    await post(1, 0, 100, 0), // no steering: the same time under every factor
    await post(2, 0, 110, 0),
    await post(3, 1, 120, 2), // steers: another time under a changed factor
    await post(4, 2, 130, 0),
  ];
  return runs;
}

const boardRow = async (board: string, name: string) =>
  (await call('GET', `/api/leaderboards/${board}`)).body.entries.find((e: any) => e.name === name);

describe('ghost re-validation', () => {
  it('carries every run over to a build whose game is unchanged, and the boards name the new build', async () => {
    const runs = await seed();
    expect((await boardRow('race-time.t1.forward', 'P1')).validBuilds).toEqual([BUILD_A]);
    const b = new StandInVerifier(BUILD_B);
    deploy(b);
    const r = await revalidate();
    expect(r.status).toBe(200);
    expect(r.body).toMatchObject({
      buildId: BUILD_B,
      runs: 4,
      checked: 4,
      valid: 4,
      carried: 4,
      remaining: 0,
      done: true,
    });
    expect(r.body.flagged).toEqual([]);
    expect(b.replays).toBe(4);
    for (const [board, name] of [
      ['race-time.t1.forward', 'P1'],
      ['race-lap.t1.forward', 'P2'],
      ['race-time.t2.forward', 'P3'],
      ['race-time.t3.forward', 'P4'],
    ])
      expect((await boardRow(board, name)).validBuilds).toEqual([BUILD_A, BUILD_B]);
    const run = await call('GET', `/api/leaderboards/run/${runs[2]}`);
    expect(run.body.run.validBuilds).toEqual([BUILD_A, BUILD_B]);
  });

  it('flags the runs a changed game constant does not reproduce; their entries keep their values, their ghosts stay on A', async () => {
    const runs = await seed();
    const before = await boardRow('race-time.t2.forward', 'P3');
    deploy(new StandInVerifier(BUILD_C, 2));
    const r = await revalidate();
    expect(r.body).toMatchObject({ runs: 4, valid: 3, carried: 3, remaining: 0, done: true });
    expect(r.body.flagged).toHaveLength(1);
    expect(r.body.flagged[0]).toMatchObject({
      runId: runs[2],
      reason: 'result_mismatch',
      boards: ['race-time.t2.forward', 'race-lap.t2.forward'],
    });
    expect(r.body.flagged[0].replayed.timeMs).toBe(before.value + 120 * 2);
    const after = await boardRow('race-time.t2.forward', 'P3');
    expect(after.value).toBe(before.value);
    expect(after.rank).toBe(before.rank);
    expect(after.validBuilds).toEqual([BUILD_A]);
    expect((await boardRow('race-time.t1.forward', 'P1')).validBuilds).toEqual([BUILD_A, BUILD_C]);
  });

  it('is resumable and idempotent: steps of one run each finish the job, and a rerun replays nothing', async () => {
    await seed();
    const b = new StandInVerifier(BUILD_B);
    deploy(b);
    const seen: number[] = [];
    for (let i = 0; i < 10; i++) {
      const r = await revalidate({ maxRuns: 1 });
      seen.push(r.body.remaining);
      if (r.body.done) break;
    }
    expect(seen).toEqual([3, 2, 1, 0]);
    expect(b.replays).toBe(4);
    const again = await revalidate();
    expect(again.body).toMatchObject({ done: true, carried: 4, replayedNow: 0 });
    expect(b.replays).toBe(4);
    // the report alone (GET) replays nothing
    const report = await call('GET', '/api/leaderboards/revalidate', undefined, admin);
    expect(report.body).toMatchObject({ done: true, valid: 4 });
    expect(b.replays).toBe(4);
  });

  it('a run posted on the new build needs no replay; the next step reports it valid', async () => {
    await seed();
    const b = new StandInVerifier(BUILD_B);
    deploy(b);
    expect((await revalidate()).body.done).toBe(true);
    clock.t += 120_000;
    await post(5, 3, 90, 0, BUILD_B);
    const replays = b.replays;
    const r = await revalidate();
    expect(r.body).toMatchObject({ runs: 5, valid: 5, carried: 4, replayedNow: 0, done: true });
    expect(b.replays).toBe(replays + 0);
    expect((await boardRow('race-time.t4.forward', 'P5')).validBuilds).toEqual([BUILD_B]);
  });

  it('needs the admin token, and is rate limited', async () => {
    await seed();
    deploy(new StandInVerifier(BUILD_B));
    expect((await call('POST', '/api/leaderboards/revalidate', {})).status).toBe(401);
    expect(
      (await call('POST', '/api/leaderboards/revalidate', {}, { authorization: 'Bearer nope' })).status,
    ).toBe(401);
    deploy(new StandInVerifier(BUILD_B), {});
    expect((await revalidate()).body.error).toBe('revalidate_not_configured');
    deploy(new StandInVerifier(BUILD_B));
    const sameIp = { ...admin, 'x-forwarded-for': '10.8.8.8' };
    const statuses: number[] = [];
    for (let i = 0; i < 14; i++)
      statuses.push((await call('POST', '/api/leaderboards/revalidate', { maxRuns: 0 }, sameIp)).status);
    expect(statuses.slice(0, 12).every((s) => s === 200)).toBe(true);
    expect(statuses.slice(12)).toEqual([429, 429]);
  });
});
