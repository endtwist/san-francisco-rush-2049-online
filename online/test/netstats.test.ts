/**
 * Net stats (lib/server/netstats.ts): a session posts its race's record, the admin lists the newest first, bad bodies are refused,
 * and the records expire after 14 days.
 */
import { beforeEach, describe, expect, it } from 'vitest';
import { makeContext, type Ctx } from '../lib/server/context.js';
import { MemoryStore } from '../lib/server/memory-store.js';
import { NETSTATS_TTL_SEC } from '../lib/server/netstats.js';
import { handle } from '../lib/server/router.js';

const ADMIN_TOKEN = 'k3J9vQ2mX7pL0aZ8wE5rT1yU6iO4sD3fG2hJ9kL0zXc';
let clock: { t: number };
let ctx: Ctx;

beforeEach(() => {
  clock = { t: 1_800_000_000_000 };
  const now = () => clock.t;
  ctx = makeContext({
    env: { ADMIN_TOKEN, ONLINE_INVITES: 'off' },
    now,
    store: new MemoryStore(now),
    verifier: null,
  });
});

async function call(method: string, path: string, body?: unknown, token?: string) {
  const headers: Record<string, string> = { 'x-forwarded-for': '10.1.2.3' };
  if (token) headers.authorization = `Bearer ${token}`;
  if (body !== undefined) headers['content-type'] = 'application/json';
  const res = await handle(
    new Request(`https://rush.example${path}`, {
      method,
      headers,
      body: body === undefined ? undefined : JSON.stringify(body),
    }),
    ctx,
  );
  return { status: res.status, body: (await res.json()) as Record<string, unknown> };
}

async function session(name: string): Promise<string> {
  const r = await call('POST', '/api/session', { name });
  expect(r.status).toBe(201);
  return r.body.token as string;
}

describe('net stats', () => {
  it('stores a race record from a session and lists the newest first to the admin', async () => {
    const a = await session('ALPHA');
    const b = await session('BRAVO');
    const summary = { frames: 4000, rollbacks: 120, jitterFt: { local: { rms: 0.4 } } };
    expect(
      (await call('POST', '/api/netstats', { matchId: 'mabcdefghijk', seat: 0, summary }, a)).status,
    ).toBe(201);
    clock.t += 1000;
    expect(
      (
        await call(
          'POST',
          '/api/netstats',
          { matchId: 'mabcdefghijk', seat: 1, summary: { frames: 3000 } },
          b,
        )
      ).status,
    ).toBe(201);
    const list = await call('GET', '/api/admin/netstats?limit=10', undefined, ADMIN_TOKEN);
    expect(list.status).toBe(200);
    const reports = list.body.reports as {
      seat: number;
      summary: Record<string, unknown>;
      playerId: string;
    }[];
    expect(reports.map((r) => r.seat)).toEqual([1, 0]);
    expect(reports[1].summary).toEqual(summary);
    expect(JSON.stringify(reports)).not.toContain('ALPHA'); // no names
  });

  it('refuses no session, a bad match id, a bad seat, a non-object summary and an oversized body', async () => {
    const a = await session('ALPHA');
    expect(
      (await call('POST', '/api/netstats', { matchId: 'mabcdefghijk', seat: 0, summary: {} })).status,
    ).toBe(401);
    expect((await call('POST', '/api/netstats', { matchId: 'x', seat: 0, summary: {} }, a)).body.error).toBe(
      'bad_match_id',
    );
    expect(
      (await call('POST', '/api/netstats', { matchId: 'mabcdefghijk', seat: 16, summary: {} }, a)).body.error,
    ).toBe('bad_seat');
    expect(
      (await call('POST', '/api/netstats', { matchId: 'mabcdefghijk', seat: 0, summary: [] }, a)).body.error,
    ).toBe('bad_summary');
    const big = { matchId: 'mabcdefghijk', seat: 0, summary: { pad: 'x'.repeat(30_000) } };
    expect((await call('POST', '/api/netstats', big, a)).status).toBe(413);
    expect((await call('GET', '/api/admin/netstats', undefined, 'wrong')).status).toBe(401);
  });

  it('forgets the records after 14 days', async () => {
    const a = await session('ALPHA');
    await call('POST', '/api/netstats', { matchId: 'mabcdefghijk', seat: 0, summary: {} }, a);
    clock.t += NETSTATS_TTL_SEC * 1000 + 1000;
    const list = await call('GET', '/api/admin/netstats', undefined, ADMIN_TOKEN);
    expect(list.body.reports).toEqual([]);
  });
});
