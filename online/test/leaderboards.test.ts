/**
 * The leaderboards (lib/server/leaderboards.ts) through the router, with a stand-in verifier: a "game" whose result is a
 * pure function of the pads, so a tampered claim or an edited input is caught exactly as the real replay catches it. The real
 * Wasm verifier is leaderboards-real.test.ts.
 */
import { beforeEach, describe, expect, it } from 'vitest';
import { boardId, type RunSetup } from '../lib/leaderboards/boards.js';
import {
  InputLogError,
  decodeInputLog,
  encodeInputLog,
  packPads,
  unpackPads,
} from '../lib/leaderboards/input-log.js';
import { packInput } from '../lib/protocol/types.js';
import { makeContext, type Ctx } from '../lib/server/context.js';
import { MemoryStore } from '../lib/server/memory-store.js';
import { handle } from '../lib/server/router.js';
import { inviteCookie } from './helpers/client.js';
import type { ReplayOutcome, RunVerifier } from '../lib/server/run-verifier.js';

const BUILD = 'b0b0b0b0b0b0b0b0';
const START = 0x1000;
const A = 0x8000;

/** The stand-in game: the run is over after the first tick with START held; race time 1000 ms a tick plus the sum of the
 * steering bytes, best lap a third of it, stunt score the ticks with A held. */
class FakeVerifier implements RunVerifier {
  replays = 0;
  async buildId() {
    return BUILD;
  }
  async replay(_setup: RunSetup, pads: Uint32Array): Promise<ReplayOutcome> {
    this.replays++;
    let over: number | null = null;
    let steer = 0;
    let gas = 0;
    let t = 0;
    for (; t < pads.length; t++) {
      steer += (pads[t] >>> 8) & 0xff;
      if (Math.floor(pads[t] / 65536) & A) gas++;
      if (Math.floor(pads[t] / 65536) & START) {
        over = t;
        break;
      }
    }
    const timeMs = over === null ? -1 : 1000 * (over + 1) + steer;
    return {
      overTick: over,
      timeMs,
      bestLapMs: timeMs < 0 ? -1 : Math.floor(timeMs / 3),
      laps: 3,
      stuntScore: gas,
      ticks: over === null ? pads.length : over + 1,
      replayMs: 1,
    };
  }
}

let ctx: Ctx;
let verifier: FakeVerifier;
let clock: { t: number };
let ipCount = 0;

beforeEach(() => {
  clock = { t: 1_800_000_000_000 };
  verifier = new FakeVerifier();
  const now = () => clock.t;
  ctx = makeContext({ env: {}, now, store: new MemoryStore(now), verifier });
});

async function call(method: string, path: string, body?: unknown, ip = '10.1.0.1') {
  const res = await handle(
    new Request(`http://test${path}`, {
      method,
      headers: { 'content-type': 'application/json', 'x-forwarded-for': ip, cookie: await inviteCookie(ctx) },
      body: body === undefined ? undefined : JSON.stringify(body),
    }),
    ctx,
  );
  return { status: res.status, body: (await res.json()) as Record<string, any> };
}

const secretOf = (n: number) => `secret-${String(n).padStart(4, '0')}-abcdefghijklmnopqrstuvwxyz`;
const race: RunSetup = { mode: 'race', track: 0, direction: 'forward', car: 2, paint: -1, seed: 77 };

/** A run of `ticks` ticks steering by `steer`, START on its last tick. */
function pads(ticks: number, steer = 1): number[] {
  const out: number[] = [];
  for (let t = 0; t < ticks; t++) out.push(packInput(A | (t === ticks - 1 ? START : 0), steer, 0));
  return out;
}

async function submission(p: number[], over: Partial<Record<string, unknown>> = {}, setup: RunSetup = race) {
  const outcome = await verifier.replay(setup, Uint32Array.from(p));
  verifier.replays--;
  return {
    secret: secretOf(1),
    name: 'TINA',
    buildId: BUILD,
    setup,
    ticks: p.length,
    log: await encodeInputLog(p),
    claim: { timeMs: outcome.timeMs, bestLapMs: outcome.bestLapMs, stuntScore: outcome.stuntScore },
    ...over,
  };
}

const submit = (body: unknown) => call('POST', '/api/leaderboards/submit', body, `10.2.0.${++ipCount}`);

describe('input log', () => {
  it('round-trips runs of pads, compressed', async () => {
    const p = [
      ...pads(5000, 3),
      ...Array.from({ length: 4000 }, (_, i) => packInput(A, (i % 160) - 80, 0)),
      ...pads(2000, -7),
    ];
    const text = await encodeInputLog(p);
    expect([...(await decodeInputLog(text))]).toEqual(p);
    // held keys collapse to a few bytes; a stick moved every field stays near a byte a field before deflate
    expect(packPads(pads(11000)).length).toBeLessThan(20);
    expect(text.length).toBeLessThan(4000 * 2);
  });
  it('rejects malformed logs', async () => {
    expect(() => unpackPads(Uint8Array.from([2, 1, 1, 0]))).toThrow(InputLogError);
    expect(() => unpackPads(Uint8Array.from([1, 3, 5, 0]))).toThrow(InputLogError); // a run past the log
    expect(() => unpackPads(Uint8Array.from([1, 1, 1, 0, 9]))).toThrow(InputLogError); // bytes after it
    await expect(decodeInputLog('not*base64')).rejects.toThrow(InputLogError);
    await expect(decodeInputLog('AAAA')).rejects.toThrow(InputLogError);
  });
});

describe('submission round trip', () => {
  it('accepts a run whose replay reaches the claim, posts it to its boards and keeps its log for ghosts', async () => {
    const r = await submit(await submission(pads(120)));
    expect(r.status).toBe(201);
    expect(r.body.accepted).toBe(true);
    expect(r.body.boards.map((b: any) => [b.board, b.value, b.rank, b.improved])).toEqual([
      ['race-time.t1.forward', 120 * 1000 + 120, 0, true],
      ['race-lap.t1.forward', Math.floor(120120 / 3), 0, true],
    ]);
    const run = await call('GET', `/api/leaderboards/run/${r.body.runId}`);
    expect(run.status).toBe(200);
    expect(run.body.run.name).toBe('TINA');
    expect([...(await decodeInputLog(run.body.run.log))]).toEqual(pads(120));
    const board = await call('GET', '/api/leaderboards/race-time.t1.forward');
    expect(board.body.entries.map((e: any) => [e.rank, e.name, e.value, e.runId])).toEqual([
      [1, 'TINA', 120120, r.body.runId],
    ]);
  });

  it('rejects a changed time, an edited input and a run on another build', async () => {
    const good = await submission(pads(120));
    const time = await submit({ ...good, claim: { ...good.claim, timeMs: good.claim.timeMs - 1000 } });
    expect([time.status, time.body.error]).toEqual([422, 'result_mismatch']);
    expect(time.body.replayed.timeMs).toBe(good.claim.timeMs);

    const edited = pads(120);
    edited[40] = packInput(A, 90, 0); // one steering byte changed; the claim is the original run's
    const input = await submit({ ...good, log: await encodeInputLog(edited) });
    expect([input.status, input.body.error]).toEqual([422, 'result_mismatch']);

    const build = await submit({ ...good, buildId: 'deadbeefdeadbeef' });
    expect([build.status, build.body.error, build.body.buildId]).toEqual([409, 'build_mismatch', BUILD]);

    const short = await submit({ ...good, log: await encodeInputLog(pads(120).slice(0, 100)), ticks: 100 });
    expect([short.status, short.body.error]).toEqual([422, 'run_not_over']);
    const longer = await submit({
      ...good,
      log: await encodeInputLog([...pads(120), ...pads(5)]),
      ticks: 125,
    });
    expect([longer.status, longer.body.error]).toEqual([422, 'log_after_end']);
    clock.t += 61_000; // every submission counts against the player's limit (6 a minute), malformed ones too
    const practice = await submit({ ...good, setup: { ...race, mode: 'practice' } });
    expect([practice.status, practice.body.error]).toEqual([400, 'not_ranked']);
    const pad = await submit({
      ...good,
      log: await encodeInputLog([packInput(A, 120, 0), ...pads(10)]),
      ticks: 11,
    });
    expect([pad.status, pad.body.error]).toEqual([400, 'bad_log']);
    // nothing reached the boards
    expect((await call('GET', '/api/leaderboards/race-time.t1.forward')).body.total).toBe(0);
  });

  it('rate-limits submissions per player', async () => {
    const good = await submission(pads(30));
    const statuses: number[] = [];
    for (let i = 0; i < 8; i++) statuses.push((await submit(good)).status);
    expect(statuses.slice(0, 6).every((s) => s === 201)).toBe(true);
    expect(statuses.slice(6)).toEqual([429, 429]);
  });

  it('answers 503 when no verifier is configured', async () => {
    ctx = makeContext({ env: {}, store: new MemoryStore(), verifier: null });
    const r = await submit(await submission(pads(30)));
    expect([r.status, r.body.error]).toEqual([503, 'verifier_not_configured']);
  });
});

describe('board ordering', () => {
  it('ranks lower times first, keeps each player best, breaks ties by the earlier run; stunt ranks higher scores first', async () => {
    const post = async (player: number, name: string, ticks: number, setup: RunSetup = race) => {
      const body = await submission(pads(ticks), { secret: secretOf(player), name }, setup);
      clock.t += 1000;
      return submit(body);
    };
    await post(1, 'ANN', 300);
    await post(2, 'BOB', 200);
    await post(3, 'CY', 250);
    await post(4, 'DEE', 200); // ties BOB, later
    const worse = await post(2, 'BOB', 400); // BOB's slower run changes nothing
    expect(worse.body.boards[0].improved).toBe(false);
    expect(worse.body.boards[0].best).toBe(200200);
    expect(worse.body.runId).toBeNull();
    const better = await post(1, 'ANN', 100); // ANN improves to first
    expect(better.body.boards[0]).toMatchObject({ improved: true, rank: 0, best: 100100 });

    const board = await call(
      'GET',
      `/api/leaderboards/${boardId({ metric: 'time', track: 0, direction: 'forward' })}?player=${better.body.playerId}`,
    );
    expect(board.body.entries.map((e: any) => [e.rank, e.name, e.value])).toEqual([
      [1, 'ANN', 100100],
      [2, 'BOB', 200200],
      [3, 'DEE', 200200],
      [4, 'CY', 250250],
    ]);
    expect(board.body.you).toMatchObject({ rank: 1, name: 'ANN', value: 100100 });
    expect(board.body.total).toBe(4);
    // ANN's first run is no board's entry any more: its log is gone
    const old = (await post(5, 'EVE', 500)).body.runId;
    expect((await call('GET', `/api/leaderboards/run/${old}`)).status).toBe(200);

    const stunt: RunSetup = { mode: 'stunt', track: 1, direction: 'forward', car: 4, paint: 0, seed: 9 };
    // stunt score: the ticks with A held (all of them)
    await post(1, 'ANN', 50, stunt);
    await post(2, 'BOB', 80, stunt);
    const s = await call('GET', '/api/leaderboards/stunt.a2');
    expect(s.body.entries.map((e: any) => [e.rank, e.name, e.value])).toEqual([
      [1, 'BOB', 80],
      [2, 'ANN', 50],
    ]);
    // mirror and backward are boards of their own
    await post(3, 'CY', 90, { ...race, direction: 'mirror' });
    expect((await call('GET', '/api/leaderboards/race-time.t1.mirror')).body.total).toBe(1);
    expect((await call('GET', '/api/leaderboards/race-time.t1.backward')).body.total).toBe(0);
    expect((await call('GET', '/api/leaderboards/race-time.t9.forward')).status).toBe(404);
  });

  it('deletes a run once an improvement replaced it on every board', async () => {
    const first = await submit(await submission(pads(300)));
    const second = await submit(await submission(pads(200)));
    expect(second.body.boards.every((b: any) => b.improved)).toBe(true);
    expect((await call('GET', `/api/leaderboards/run/${first.body.runId}`)).status).toBe(404);
    expect((await call('GET', `/api/leaderboards/run/${second.body.runId}`)).status).toBe(200);
  });
});

describe('name ownership', () => {
  it('ties a name to the first secret that uses it; the secret can rename, others cannot take it', async () => {
    const claim = (secret: string, name: string) =>
      call('POST', '/api/leaderboards/player', { secret, name });
    const a = await claim(secretOf(1), 'turbo');
    expect(a.status).toBe(200);
    expect(a.body.name).toBe('TURBO');
    const again = await claim(secretOf(1), 'TURBO');
    expect(again.body.playerId).toBe(a.body.playerId);
    const thief = await claim(secretOf(2), 'turbo');
    expect([thief.status, thief.body.error]).toEqual([409, 'name_taken']);
    // a submission under a held name is refused before any replay
    const stolen = await submit(await submission(pads(30), { secret: secretOf(2), name: 'TURBO' }));
    expect([stolen.status, stolen.body.error]).toEqual([409, 'name_taken']);
    expect(verifier.replays).toBe(0);
    // renaming frees the old name
    expect((await claim(secretOf(1), 'NITRO')).body.name).toBe('NITRO');
    expect((await claim(secretOf(2), 'TURBO')).status).toBe(200);
    // the board shows the current name
    const posted = await submit(await submission(pads(30), { secret: secretOf(1), name: 'NITRO' }));
    expect(posted.status).toBe(201);
    await claim(secretOf(1), 'NITRO X');
    const board = await call('GET', '/api/leaderboards/race-time.t1.forward');
    expect(board.body.entries[0].name).toBe('NITRO X');
    // malformed secrets and names
    expect((await claim('short', 'X')).body.error).toBe('bad_secret');
    expect((await claim(secretOf(3), 'f*ck')).status).toBe(400);
  });
});

describe('admin removal (LEADERBOARD_ADMIN_TOKEN or ADMIN_TOKEN)', () => {
  const TOKEN = 'lb-admin-token-for-tests-0123456789';
  const remove = (body: unknown, token?: string) =>
    handle(
      new Request('http://test/api/leaderboards/admin/remove', {
        method: 'POST',
        headers: {
          'content-type': 'application/json',
          'x-forwarded-for': `10.3.0.${++ipCount}`,
          ...(token ? { authorization: `Bearer ${token}` } : {}),
        },
        body: JSON.stringify(body),
      }),
      ctx,
    ).then(async (r) => ({ status: r.status, body: (await r.json()) as Record<string, any> }));

  it('removes players by id or name from every board, deletes their runs and frees their names; needs the token', async () => {
    const a = await submit(await submission(pads(100), { secret: secretOf(1), name: 'ALPHA' }));
    const b = await submit(await submission(pads(110), { secret: secretOf(2), name: 'BRAVO' }));
    await submit(await submission(pads(120), { secret: secretOf(3), name: 'KESTREL' }));
    expect(a.status).toBe(201);
    expect((await remove({ names: ['ALPHA'] })).status).toBe(503); // no token configured
    ctx.env.LEADERBOARD_ADMIN_TOKEN = TOKEN;
    expect((await remove({ names: ['ALPHA'] })).status).toBe(401);
    expect((await remove({ names: ['ALPHA'] }, 'wrong-token-wrong-token-wrong-token')).status).toBe(401);
    // the invites' admin token works too
    ctx.env.ADMIN_TOKEN = 'invites-admin-token-0123456789abcdef';
    expect((await remove({ players: ['lp00000000000000000000'] }, ctx.env.ADMIN_TOKEN)).status).toBe(200);
    const r = await remove({ names: ['alpha'], players: [b.body.playerId] }, TOKEN);
    expect(r.status).toBe(200);
    const got = r.body.removed.map((x: any) => [x.name, x.entries.length, x.runs.length]);
    expect(got.sort()).toEqual([
      ['ALPHA', 2, 1],
      ['BRAVO', 2, 1],
    ]);
    const board = await call(
      'GET',
      `/api/leaderboards/${boardId({ metric: 'time', track: 0, direction: 'forward' })}`,
    );
    expect(board.body.total).toBe(1);
    expect(board.body.entries.map((e: any) => e.name)).toEqual(['KESTREL']);
    expect((await call('GET', `/api/leaderboards/run/${a.body.runId}`)).status).toBe(404);
    // the names are free again
    expect((await submit(await submission(pads(130), { secret: secretOf(9), name: 'ALPHA' }))).status).toBe(
      201,
    );
    expect((await remove({}, TOKEN)).status).toBe(400);
  });
});
