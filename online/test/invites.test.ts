/**
 * Invite links (lib/server/invites.ts): the codes, the browser session cookie, the gate on everything that costs or matters,
 * revocation, limits, and the admin script (scripts/invites.mjs) against a stand-in for Upstash's REST API.
 */
import { execFile } from 'node:child_process';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { promisify } from 'node:util';
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest';
import { makeContext, type Ctx } from '../lib/server/context.js';
import {
  INVITE_CODE_RE,
  createInvite,
  invitesRequired,
  listInvites,
  newInviteCode,
  revokeInvite,
} from '../lib/server/invites.js';
import { MemoryStore } from '../lib/server/memory-store.js';
import { handle } from '../lib/server/router.js';
import { UpstashStore } from '../lib/server/upstash-store.js';
import { Player, cookieOf, inProcess } from './helpers/client.js';
import { startFakeUpstash } from './helpers/fake-upstash.js';

const run = promisify(execFile);
const onlineDir = path.resolve(import.meta.dirname, '..');

let clock: { t: number };
let ctx: Ctx;
let turnCalls: number;
let ipCount = 0;

function setup(env: Record<string, string> = {}) {
  clock = { t: 1_800_000_000_000 };
  turnCalls = 0;
  const now = () => clock.t;
  const turnFetch = (async () => {
    turnCalls++;
    return new Response(
      JSON.stringify({ iceServers: [{ urls: ['turn:turn.example:3478'], username: 'u', credential: 'c' }] }),
    );
  }) as typeof fetch;
  ctx = makeContext({
    env: {
      CLOUDFLARE_TURN_KEY_ID: 'key',
      CLOUDFLARE_TURN_KEY_API_TOKEN: 'token',
      ONLINE_INVITES: 'on',
      ...env,
    },
    now,
    store: new MemoryStore(now),
    fetch: turnFetch,
    verifier: null,
    configOverrides: { listCacheMs: 0 },
  });
}

/** A browser on its own IP. */
const browser = (name = 'RACER') =>
  new Player(name, 'http://test', inProcess(ctx), `10.7.${ipCount >> 8}.${++ipCount & 255}`);

/** Every string the in-memory store holds, keys and values. */
function storeText(store: MemoryStore): string {
  const data = (store as unknown as { data: Map<string, { value: unknown }> }).data;
  return [...data]
    .map(([k, e]) => `${k}=${JSON.stringify(e.value instanceof Map ? [...e.value] : e.value)}`)
    .join('\n');
}

beforeEach(() => setup());

describe('codes', () => {
  it('are 192 random bits in 32 URL-safe characters, never repeated', () => {
    const seen = new Set<string>();
    for (let i = 0; i < 2000; i++) {
      const c = newInviteCode();
      expect(c).toMatch(INVITE_CODE_RE);
      expect(Buffer.from(c, 'base64url')).toHaveLength(24);
      seen.add(c);
    }
    expect(seen.size).toBe(2000);
  });

  it('are kept only as a hash: the store never holds a code or a session id', async () => {
    const { code } = await createInvite(ctx, { label: 'ALEX' });
    const b = browser();
    await b.openInvite(code);
    const sid = b.cookie.split('=')[1];
    const text = storeText(ctx.store as MemoryStore);
    expect(text).toContain('ALEX');
    expect(text).not.toContain(code);
    expect(text).not.toContain(sid);
  });

  it('checks labels, max uses and expiry', async () => {
    await expect(createInvite(ctx, { label: '' })).rejects.toMatchObject({ code: 'bad_label' });
    await expect(createInvite(ctx, { label: 'A\nB' })).rejects.toMatchObject({ code: 'bad_label' });
    await expect(createInvite(ctx, { label: 'A', maxUses: 0 })).rejects.toMatchObject({
      code: 'bad_max_uses',
    });
    await expect(createInvite(ctx, { label: 'A', expiresAt: clock.t - 1 })).rejects.toMatchObject({
      code: 'bad_expiry',
    });
    await expect(createInvite(ctx, { label: 'A', code: 'short' })).rejects.toMatchObject({
      code: 'bad_code',
    });
  });
});

describe('opening a link', () => {
  it('/i/<code> sets an HttpOnly, Secure, SameSite=Lax session cookie and redirects to the page without the code', async () => {
    const { code } = await createInvite(ctx, { label: 'ALEX' });
    const res = await handle(
      new Request(`http://test/i/${code}`, { headers: { 'x-forwarded-for': '10.0.0.1' } }),
      ctx,
    );
    expect(res.status).toBe(303);
    expect(res.headers.get('location')).toBe('/');
    expect(res.headers.get('referrer-policy')).toBe('no-referrer');
    expect(res.headers.get('cache-control')).toBe('no-store');
    const cookie = res.headers.get('set-cookie')!;
    expect(cookie).toMatch(/^rush_invite=[A-Za-z0-9_-]{43}; /);
    for (const attr of ['HttpOnly', 'Secure', 'SameSite=Lax', 'Path=/', `Max-Age=${30 * 24 * 3600}`])
      expect(cookie.split('; ')).toContain(attr);
    const status = await handle(
      new Request('http://test/api/invite', { headers: { cookie: cookieOf(cookie) } }),
      ctx,
    );
    expect(await status.json()).toEqual({ required: true, invited: true });
  });

  it('?invite=<code> (rewritten to /api/invite) and POST /api/invite {code} work the same way', async () => {
    const { code } = await createInvite(ctx, { label: 'ALEX' });
    const viaQuery = await handle(new Request(`http://test/api/invite?code=${code}&invite=${code}`), ctx);
    expect(viaQuery.status).toBe(303);
    expect(viaQuery.headers.get('location')).toBe('/');
    expect(viaQuery.headers.get('set-cookie')).toMatch(/^rush_invite=/);
    const viaPost = await handle(
      new Request('http://test/api/invite', {
        method: 'POST',
        headers: { 'content-type': 'application/json', 'x-forwarded-for': '10.0.0.2' },
        body: JSON.stringify({ code }),
      }),
      ctx,
    );
    expect(viaPost.status).toBe(200);
    expect(await viaPost.json()).toEqual({ invited: true });
    expect(viaPost.headers.get('set-cookie')).toMatch(/^rush_invite=/);
  });

  it('a bad link sets no cookie and says why on the page', async () => {
    const b = browser();
    expect(await b.openInvite('x'.repeat(32))).toBe('/?invite_status=invite_invalid');
    expect(await b.openInvite('not-a-code')).toBe('/?invite_status=invite_invalid');
    expect(b.cookie).toBe('');
    const post = await b.call('POST', '/api/invite', { code: 'x'.repeat(32) });
    expect(post.status).toBe(404);
    expect(post.body.error).toBe('invite_invalid');
  });

  it('is rate limited per IP, failed attempts included, then even a good code waits', async () => {
    const { code } = await createInvite(ctx, { label: 'ALEX' });
    const b = browser();
    for (let i = 0; i < 10; i++)
      expect(await b.openInvite(newInviteCode())).toBe('/?invite_status=invite_invalid');
    expect(await b.openInvite(code)).toBe('/?invite_status=rate_limited');
    expect(b.cookie).toBe('');
    expect(await browser().openInvite(code)).toBe('/'); // another IP is not held up
    clock.t += 300_000;
    expect(await b.openInvite(code)).toBe('/');
  });

  it('honours max uses; the same browser opening its link again costs no use', async () => {
    const { code, invite } = await createInvite(ctx, { label: 'PAIR', maxUses: 2 });
    const [a, b, c] = [browser(), browser(), browser()];
    expect(await a.openInvite(code)).toBe('/');
    const first = a.cookie;
    expect(await a.openInvite(code)).toBe('/');
    expect(a.cookie).toBe(first);
    expect(await b.openInvite(code)).toBe('/');
    expect(await c.openInvite(code)).toBe('/?invite_status=invite_used_up');
    const [listed] = await listInvites(ctx);
    expect(listed).toMatchObject({ id: invite.id, label: 'PAIR', maxUses: 2, status: 'used up' });
    // the browsers already in keep playing
    await a.login();
    expect((await a.call('POST', '/api/rooms', {})).status).toBe(201);
  });

  it('expires: no new browsers, and the sessions made under it end; the cookie lives no longer than the invite', async () => {
    const { code } = await createInvite(ctx, { label: 'WEEKEND', expiresAt: clock.t + 3600_000 });
    const a = browser();
    const res = await handle(
      new Request(`http://test/i/${code}`, { headers: { 'x-forwarded-for': '10.0.9.1' } }),
      ctx,
    );
    expect(res.headers.get('set-cookie')).toContain('Max-Age=3600;');
    await a.login({}, code);
    expect((await a.call('POST', '/api/rooms', {})).status).toBe(201);
    clock.t += 3600_000;
    expect(await browser().openInvite(code)).toBe('/?invite_status=invite_expired');
    expect((await a.call('GET', '/api/session')).body.error).toBe('invite_required');
    expect((await listInvites(ctx))[0].status).toBe('expired');
  });
});

describe('the gate', () => {
  it('without an invite: no session, no room list or room, no TURN; health, board reads and board writes stay open', async () => {
    const b = browser();
    expect((await b.call('POST', '/api/session', { name: 'RACER' })).body.error).toBe('invite_required');
    expect((await b.call('GET', '/api/rooms')).status).toBe(403);
    expect((await b.call('GET', '/api/rooms/rabcdefghijk')).status).toBe(403);
    expect((await b.call('POST', '/api/rooms/quick', {})).status).toBe(401);
    expect((await b.call('POST', '/api/signal', {})).status).toBe(401);
    expect((await b.call('POST', '/api/turn', {})).status).toBe(401);
    expect(turnCalls).toBe(0);
    const secret = 'secret-0001-abcdefghijklmnopqrstuvwxyz';
    // TIME TRIAL posting is open to everyone: a name and a run need no invite
    const named = await b.call('POST', '/api/leaderboards/player', { secret, name: 'RACER' });
    expect(named.status).toBe(200);
    expect(named.body).toMatchObject({ name: 'RACER' });
    const submitted = await b.call('POST', '/api/leaderboards/submit', { secret });
    expect(submitted.body.error).not.toBe('invite_required');
    expect((await b.call('GET', '/api/health')).body).toMatchObject({ ok: true, invitesRequired: true });
    expect((await b.call('GET', '/api/leaderboards')).status).toBe(200);
    expect((await b.call('GET', '/api/leaderboards/race-time.t1.forward')).status).toBe(200);
    expect((await b.call('GET', '/api/invite')).body).toEqual({ required: true, invited: false });
  });

  it('with an invite: the session works, TURN is minted, the room list is not cached by the CDN', async () => {
    const { code } = await createInvite(ctx, { label: 'ALEX' });
    const b = await browser().login({}, code);
    const turn = await b.call('POST', '/api/turn', {});
    expect(turn.status).toBe(200);
    expect(turnCalls).toBe(1);
    const list = await b.call('GET', '/api/rooms');
    expect(list.status).toBe(200);
    expect(list.headers.get('cache-control')).toBe('private, no-store');
    expect(
      (
        await b.call('POST', '/api/leaderboards/player', {
          secret: 'secret-0002-abcdefghijklmnopqrstuvwxyz',
          name: 'ALEX',
        })
      ).status,
    ).toBe(200);
  });

  it('a bearer token alone (no cookie) still needs its invite to be live', async () => {
    const { code, invite } = await createInvite(ctx, { label: 'ALEX' });
    const b = await browser().login({}, code);
    b.cookie = ''; // e.g. the cookie was cleared: the token still carries the invite
    expect((await b.call('GET', '/api/rooms')).status).toBe(200);
    await revokeInvite(ctx, invite.id);
    expect((await b.call('GET', '/api/rooms')).body.error).toBe('invite_required');
  });

  it('revoking ends every session made under the invite: cookie, lobby token, TURN; other invites are untouched', async () => {
    const { code, invite } = await createInvite(ctx, { label: 'ALEX' });
    clock.t += 1000; // the list is in creation order
    const other = await createInvite(ctx, { label: 'BLAKE' });
    const a = await browser('ALEX').login({}, code);
    const b = await browser('BLAKE').login({}, other.code);
    const { room } = await b.ok('POST', '/api/rooms', {});
    await a.ok('POST', `/api/rooms/${room.id}/join`);
    expect(await revokeInvite(ctx, invite.id)).toMatchObject({ revoked: true });
    turnCalls = 0;
    expect((await a.call('POST', '/api/turn', {})).body.error).toBe('invite_required');
    expect(
      (await a.call('POST', '/api/signal', { roomId: room.id, to: b.playerId, kind: 'bye', data: null }))
        .status,
    ).toBe(403);
    expect((await a.call('POST', `/api/rooms/${room.id}/ready`, { ready: true })).status).toBe(403);
    expect((await a.call('POST', '/api/session', { name: 'ALEX' })).body.error).toBe('invite_required');
    expect((await a.call('GET', '/api/invite')).body.invited).toBe(false);
    expect(turnCalls).toBe(0);
    expect(await browser().openInvite(code)).toBe('/?invite_status=invite_revoked');
    expect((await b.call('POST', '/api/turn', {})).status).toBe(200);
    expect((await listInvites(ctx)).map((i) => [i.label, i.status])).toEqual([
      ['ALEX', 'revoked'],
      ['BLAKE', 'active'],
    ]);
  });

  it("a room link: a member's room invite lets a browser with no cookie in and join by the code; it ends with the member's invite", async () => {
    const { code, invite } = await createInvite(ctx, { label: 'ALEX' });
    const host = await browser('ALEX').login({}, code);
    const { room } = await host.ok('POST', '/api/rooms', { visibility: 'private' });
    const outsider = await browser('DREW').login({}, code);
    expect((await outsider.call('POST', `/api/rooms/${room.id}/invite`, {})).body.error).toBe('not_member');
    const link = await host.ok('POST', `/api/rooms/${room.id}/invite`, {});
    expect(link.roomCode).toBe(room.code);
    expect(link.invite).toMatch(INVITE_CODE_RE);
    expect(link.invite).not.toBe(code);
    const friend = await browser('BLAKE').login({}, link.invite);
    const joined = await friend.ok('POST', '/api/rooms/join', { code: room.code.toLowerCase() });
    expect(joined.room.id).toBe(room.id);
    // a friend's own room link does not make another one
    expect((await friend.call('POST', `/api/rooms/${room.id}/invite`, {})).body.error).toBe(
      'invite_required',
    );
    // the room code alone opens nothing
    expect(await browser().openInvite(room.code)).toBe('/?invite_status=invite_invalid');
    await revokeInvite(ctx, invite.id);
    clock.t += ctx.config.inviteCacheMs + 1;
    expect((await friend.call('GET', '/api/rooms')).body.error).toBe('invite_required');
    expect(await browser().openInvite(link.invite)).toBe('/?invite_status=invite_revoked');
  });

  it('a room link expires after a day', async () => {
    const { code } = await createInvite(ctx, { label: 'ALEX' });
    const host = await browser('ALEX').login({}, code);
    const { room } = await host.ok('POST', '/api/rooms', {});
    const link = await host.ok('POST', `/api/rooms/${room.id}/invite`, {});
    clock.t += 24 * 3600 * 1000 + 1;
    expect(await browser().openInvite(link.invite)).toBe('/?invite_status=invite_expired');
  });

  it('another instance sees a revocation within inviteCacheMs', async () => {
    const { code, invite } = await createInvite(ctx, { label: 'ALEX' });
    const a = await browser().login({}, code);
    const otherInstance = makeContext({ env: ctx.env, now: ctx.now, store: ctx.store, verifier: null });
    const viaOther = (p: Player) => new Player(p.name, 'http://test', inProcess(otherInstance), p.ip);
    const a2 = Object.assign(viaOther(a), { token: a.token, cookie: a.cookie });
    expect((await a2.call('GET', '/api/session')).status).toBe(200); // the other instance now holds the invite
    await revokeInvite(ctx, invite.id);
    expect((await a2.call('GET', '/api/session')).status).toBe(200); // its copy is still fresh
    clock.t += otherInstance.config.inviteCacheMs;
    expect((await a2.call('GET', '/api/session')).body.error).toBe('invite_required');
  });

  it('online play is public by default, on Vercel too; ONLINE_INVITES=on turns the gate on', async () => {
    expect(invitesRequired({})).toBe(false);
    expect(invitesRequired({ VERCEL: '1' })).toBe(false);
    expect(invitesRequired({ ONLINE_INVITES: 'off' })).toBe(false);
    expect(invitesRequired({ ONLINE_INVITES: 'on', VERCEL: '1' })).toBe(true);
    setup({ ONLINE_INVITES: '', VERCEL: '1' });
    const b = await browser().login();
    expect((await b.call('GET', '/api/rooms')).headers.get('cache-control')).toContain('s-maxage');
    expect((await b.call('POST', '/api/turn')).status).toBe(200);
    expect((await b.call('GET', '/api/health')).body).toMatchObject({
      onlinePublic: true,
      invitesRequired: false,
    });
    // an old invite link just opens the page: no cookie, no failure status
    const link = await handle(
      new Request(`http://test/i/${'A'.repeat(32)}`, { headers: { 'x-forwarded-for': '10.9.9.9' } }),
      ctx,
    );
    expect(link.status).toBe(303);
    expect(link.headers.get('location')).toBe('/');
    expect(link.headers.get('set-cookie')).toBeNull();
  });

  it('lets an allowed origin send the cookie (CORS with credentials)', async () => {
    setup({ ONLINE_ALLOWED_ORIGINS: 'http://localhost:8049' });
    const res = await handle(
      new Request('http://test/api/session', {
        method: 'OPTIONS',
        headers: { origin: 'http://localhost:8049' },
      }),
      ctx,
    );
    expect(res.headers.get('access-control-allow-origin')).toBe('http://localhost:8049');
    expect(res.headers.get('access-control-allow-credentials')).toBe('true');
  });
});

describe('logs', () => {
  const spies: ReturnType<typeof vi.spyOn>[] = [];
  afterEach(() => spies.splice(0).forEach((s) => s.mockRestore()));

  it('never carry a code or a session id', async () => {
    const lines: string[] = [];
    for (const level of ['log', 'info', 'warn', 'error', 'debug'] as const)
      spies.push(
        vi
          .spyOn(console, level)
          .mockImplementation((...a: unknown[]) => void lines.push(a.map(String).join(' '))),
      );
    const { code, invite } = await createInvite(ctx, { label: 'ALEX', maxUses: 1 });
    const a = await browser().login({}, code);
    await browser().openInvite(code); // used up
    await revokeInvite(ctx, invite.id);
    await browser().openInvite(code); // revoked
    await a.call('GET', '/api/rooms');
    // an internal error on the way (the store failing) is logged; the request's secrets must not be in it
    const failing = makeContext({
      env: { ONLINE_INVITES: 'on' },
      store: Object.assign(new MemoryStore(), {
        get: () => Promise.reject(new Error('store down')),
      }),
      verifier: null,
    });
    await handle(new Request(`http://test/i/${code}`), failing);
    await handle(new Request('http://test/api/rooms', { headers: { cookie: a.cookie } }), failing);
    const sid = a.cookie.split('=')[1];
    expect(lines.length).toBeGreaterThan(0);
    for (const l of lines) {
      expect(l).not.toContain(code);
      expect(l).not.toContain(sid);
    }
  });
});

describe('the admin script (scripts/invites.mjs) on Redis', () => {
  it('creates, lists and revokes through the REST API, reading the env file `vercel env pull` writes', async () => {
    const redis = await startFakeUpstash();
    const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'invites-cli-'));
    try {
      const envFile = path.join(dir, '.env.local');
      fs.writeFileSync(
        envFile,
        `# Created by Vercel CLI\nKV_REST_API_URL="${redis.url}"\nKV_REST_API_TOKEN="${redis.token}"\n`,
      );
      const cli = (...args: string[]) =>
        run(process.execPath, ['scripts/invites.mjs', ...args, '--env-file', envFile], {
          cwd: onlineDir,
          timeout: 30_000,
          env: { PATH: process.env.PATH },
        });

      const created = await cli(
        'create',
        '--label',
        'ALEX',
        '--max-uses',
        '3',
        '--expires',
        '7d',
        '--host',
        'https://rush.example/',
      );
      const link = /link: (https:\/\/rush\.example\/i\/([A-Za-z0-9_-]{32}))$/m.exec(created.stdout);
      expect(link, created.stdout).not.toBeNull();
      const code = link![2];
      expect([...redis.strings].join('\n')).not.toContain(code);

      // the lobby on the same Redis takes the link
      const lobby = makeContext({
        env: { ONLINE_INVITES: 'on' },
        store: new UpstashStore(redis.url, redis.token),
        verifier: null,
      });
      const opened = await handle(
        new Request(`http://test/i/${code}`, { headers: { 'x-forwarded-for': '10.0.0.1' } }),
        lobby,
      );
      expect(opened.headers.get('location')).toBe('/');
      const cookie = cookieOf(opened.headers.get('set-cookie'));

      const listed = JSON.parse((await cli('list', '--json')).stdout) as Record<string, unknown>[];
      expect(listed).toHaveLength(1);
      expect(listed[0]).toMatchObject({
        label: 'ALEX',
        maxUses: 3,
        uses: 1,
        status: 'active',
        revoked: false,
      });
      expect((await cli('list')).stdout).toMatch(/ALEX/);

      const revoked = await cli('revoke', String(listed[0].id));
      expect(revoked.stdout).toContain('revoked');
      lobby.cache.clear(); // the lobby's instance would re-read the invite within inviteCacheMs
      const status = await handle(new Request('http://test/api/invite', { headers: { cookie } }), lobby);
      expect(await status.json()).toEqual({ required: true, invited: false });

      await expect(cli('revoke', 'inothere2345')).rejects.toMatchObject({ code: 1 });
      const emptyEnv = path.join(dir, 'empty.env');
      fs.writeFileSync(emptyEnv, '');
      await expect(
        run(process.execPath, ['scripts/invites.mjs', 'list', '--env-file', emptyEnv], {
          cwd: onlineDir,
          timeout: 30_000,
          env: { PATH: process.env.PATH },
        }),
      ).rejects.toMatchObject({ stderr: expect.stringContaining('no Redis configured') });
    } finally {
      fs.rmSync(dir, { recursive: true, force: true });
      await redis.close();
    }
  });
});
