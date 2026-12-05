/**
 * The invites' remote admin (lib/server/admin.ts): its auth (missing, wrong and right token; off while ADMIN_TOKEN is unset;
 * failed attempts rate limited per IP), create / list / revoke on the in-memory store, the page, no CORS, and
 * scripts/invites.mjs --remote against the dev server.
 */
import { execFile } from 'node:child_process';
import path from 'node:path';
import { promisify } from 'node:util';
import { beforeEach, describe, expect, it } from 'vitest';
import { startDevServer } from '../dev/server.js';
import { makeContext, type Ctx } from '../lib/server/context.js';
import { listInvites } from '../lib/server/invites.js';
import { MemoryStore } from '../lib/server/memory-store.js';
import { handle } from '../lib/server/router.js';

const run = promisify(execFile);
const onlineDir = path.resolve(import.meta.dirname, '..');
const ADMIN_TOKEN = 'k3J9vQ2mX7pL0aZ8wE5rT1yU6iO4sD3fG2hJ9kL0zXc';

let clock: { t: number };
let ctx: Ctx;

function setup(env: Record<string, string> = { ADMIN_TOKEN }) {
  clock = { t: 1_800_000_000_000 };
  const now = () => clock.t;
  ctx = makeContext({
    env: { ONLINE_INVITES: 'on', ...env },
    now,
    store: new MemoryStore(now),
    verifier: null,
  });
}

function admin(
  method: string,
  action: string,
  opts: { token?: string | null; body?: unknown; ip?: string; headers?: Record<string, string> } = {},
) {
  const headers: Record<string, string> = { 'x-forwarded-for': opts.ip ?? '10.9.0.1', ...opts.headers };
  const token = opts.token === undefined ? ADMIN_TOKEN : opts.token;
  if (token !== null) headers.authorization = `Bearer ${token}`;
  if (opts.body !== undefined) headers['content-type'] = 'application/json';
  return handle(
    new Request(`https://rush.example/api/admin/${action}`, {
      method,
      headers,
      body: opts.body === undefined ? undefined : JSON.stringify(opts.body),
    }),
    ctx,
  );
}

beforeEach(() => setup());

describe('auth', () => {
  it('refuses a missing token', async () => {
    const res = await admin('GET', 'list', { token: null });
    expect(res.status).toBe(401);
    expect((await res.json()).error).toBe('unauthorized');
  });

  it('refuses a wrong token, of any length', async () => {
    for (const token of [
      'nope',
      ADMIN_TOKEN.slice(0, -1) + 'x',
      ADMIN_TOKEN + 'x',
      ADMIN_TOKEN.toLowerCase(),
    ]) {
      const res = await admin('GET', 'list', { token, ip: `10.9.1.${token.length}` });
      expect(res.status, token).toBe(401);
    }
    const created = await admin('POST', 'create', { token: 'wrong', body: { label: 'X' } });
    expect(created.status).toBe(401);
    expect(await listInvites(ctx)).toEqual([]);
  });

  it('takes the right token', async () => {
    const res = await admin('GET', 'list');
    expect(res.status).toBe(200);
    expect(await res.json()).toEqual({ invites: [] });
  });

  it('is off (404 everywhere, the page too) while ADMIN_TOKEN is unset', async () => {
    for (const env of [{}, { ADMIN_TOKEN: '' }] as Record<string, string>[]) {
      setup(env);
      for (const [m, a] of [
        ['GET', 'list'],
        ['POST', 'create'],
        ['POST', 'revoke'],
      ]) {
        const res = await admin(m, a, {
          body: m === 'POST' ? { label: 'X', id: 'iabcdefghijk' } : undefined,
        });
        expect(res.status, `${m} ${a}`).toBe(404);
      }
      for (const url of ['https://rush.example/admin', 'https://rush.example/api/admin-page']) {
        const page = await handle(new Request(url), ctx);
        expect(page.status).toBe(404);
        expect(page.headers.get('content-type')).not.toContain('text/html');
      }
      expect(await listInvites(ctx)).toEqual([]);
    }
  });

  it('rate limits failed attempts per IP, then refuses even the right token from that IP', async () => {
    const [max] = ctx.config.limits.adminAuth;
    for (let i = 0; i < max; i++)
      expect((await admin('GET', 'list', { token: 'wrong-token' })).status).toBe(401);
    const blocked = await admin('GET', 'list');
    expect(blocked.status).toBe(429);
    expect(Number(blocked.headers.get('retry-after'))).toBeGreaterThan(0);
    // another IP is unaffected, and right tokens never count
    for (let i = 0; i < max + 2; i++)
      expect((await admin('GET', 'list', { ip: '10.9.0.2' })).status).toBe(200);
    // the window passes
    clock.t += ctx.config.limits.adminAuth[1] * 1000;
    expect((await admin('GET', 'list')).status).toBe(200);
  });

  it('sends no-store and no CORS headers, even to an allowed origin', async () => {
    setup({ ADMIN_TOKEN, ONLINE_ALLOWED_ORIGINS: 'https://evil.example' });
    const headers = { origin: 'https://evil.example' };
    for (const res of [
      await admin('GET', 'list', { headers }),
      await admin('GET', 'list', { headers, token: 'wrong' }),
      await handle(new Request('https://rush.example/api/admin/list', { method: 'OPTIONS', headers }), ctx),
    ]) {
      expect(res.headers.get('cache-control')).toBe('no-store');
      expect(res.headers.get('access-control-allow-origin')).toBeNull();
      expect(res.headers.get('access-control-allow-credentials')).toBeNull();
    }
  });
});

describe('create, list, revoke', () => {
  it('creates an invite and answers its code and link once; the list never holds a code', async () => {
    const res = await admin('POST', 'create', { body: { label: 'ALEX', maxUses: 2, expires: '7d' } });
    expect(res.status).toBe(201);
    const made = await res.json();
    expect(made.code).toMatch(/^[A-Za-z0-9_-]{32}$/);
    expect(made.link).toBe(`https://rush.example/i/${made.code}`);
    expect(made.invite).toMatchObject({ id: made.id, label: 'ALEX', maxUses: 2, revoked: false });
    expect(made.invite.expiresAt).toBe(clock.t + 7 * 86_400_000);

    const listText = await (await admin('GET', 'list')).text();
    expect(listText).not.toContain(made.code);
    const { invites } = JSON.parse(listText);
    expect(invites).toHaveLength(1);
    expect(invites[0]).toMatchObject({ id: made.id, label: 'ALEX', uses: 0, status: 'active' });

    // the link works in the lobby
    const opened = await handle(new Request(made.link, { headers: { 'x-forwarded-for': '10.9.5.5' } }), ctx);
    expect(opened.headers.get('location')).toBe('/');
    expect(opened.headers.get('set-cookie')).toContain('rush_invite=');
  });

  it('takes INVITE_BASE_URL for the link, a date or ms for the expiry, and no limits', async () => {
    setup({ ADMIN_TOKEN, INVITE_BASE_URL: 'https://play.example/' });
    const a = await (await admin('POST', 'create', { body: { label: 'BLAKE' } })).json();
    expect(a.link).toBe(`https://play.example/i/${a.code}`);
    expect(a.invite).toMatchObject({ maxUses: null, expiresAt: null });
    const b = await (await admin('POST', 'create', { body: { label: 'C', expires: '2030-01-01' } })).json();
    expect(b.invite.expiresAt).toBe(Date.parse('2030-01-01'));
    const c = await (await admin('POST', 'create', { body: { label: 'D', expires: clock.t + 1000 } })).json();
    expect(c.invite.expiresAt).toBe(clock.t + 1000);
  });

  it('refuses bad input', async () => {
    const cases: [unknown, string][] = [
      [{}, 'bad_label'],
      [{ label: '' }, 'bad_label'],
      [{ label: 'X', maxUses: 0 }, 'bad_max_uses'],
      [{ label: 'X', maxUses: 1.5 }, 'bad_max_uses'],
      [{ label: 'X', expires: 'soon' }, 'bad_expiry'],
      [{ label: 'X', expires: '2001-01-01' }, 'bad_expiry'],
    ];
    for (const [body, error] of cases) {
      const res = await admin('POST', 'create', { body });
      expect(res.status, JSON.stringify(body)).toBe(400);
      expect((await res.json()).error).toBe(error);
    }
    expect(await listInvites(ctx)).toEqual([]);
  });

  it('revokes: the link stops working; unknown and malformed ids are refused', async () => {
    const made = await (await admin('POST', 'create', { body: { label: 'ALEX' } })).json();
    const res = await admin('POST', 'revoke', { body: { id: made.id } });
    expect(res.status).toBe(200);
    expect((await res.json()).invite).toMatchObject({ id: made.id, revoked: true });
    const { invites } = await (await admin('GET', 'list')).json();
    expect(invites[0].status).toBe('revoked');
    const opened = await handle(new Request(made.link, { headers: { 'x-forwarded-for': '10.9.5.6' } }), ctx);
    expect(opened.headers.get('location')).toBe('/?invite_status=invite_revoked');

    expect((await admin('POST', 'revoke', { body: { id: 'inothere2345' } })).status).toBe(404);
    expect((await admin('POST', 'revoke', { body: { id: '../x' } })).status).toBe(400);
  });

  it('answers 404 for other actions and methods', async () => {
    expect((await admin('GET', 'create')).status).toBe(404);
    expect((await admin('POST', 'list')).status).toBe(404);
    expect((await admin('GET', 'secrets')).status).toBe(404);
  });

  it('takes the rewritten form /api/admin?_action=', async () => {
    const res = await handle(
      new Request('https://rush.example/api/admin?_action=list', {
        headers: { authorization: `Bearer ${ADMIN_TOKEN}`, 'x-forwarded-for': '10.9.0.1' },
      }),
      ctx,
    );
    expect(res.status).toBe(200);
  });
});

describe('the page', () => {
  it('is served at /admin and its rewrite, with a nonce CSP and no secrets', async () => {
    for (const url of ['https://rush.example/admin', 'https://rush.example/api/admin-page']) {
      const res = await handle(new Request(url), ctx);
      expect(res.status).toBe(200);
      expect(res.headers.get('content-type')).toContain('text/html');
      expect(res.headers.get('cache-control')).toBe('no-store');
      expect(res.headers.get('x-frame-options')).toBe('DENY');
      const csp = res.headers.get('content-security-policy')!;
      const nonce = /script-src 'nonce-([^']+)'/.exec(csp)![1];
      const html = await res.text();
      expect(html).toContain(`<script nonce="${nonce}">`);
      expect(html).not.toContain('{{NONCE}}');
      expect(html).not.toContain(ADMIN_TOKEN);
      expect(html).toContain('sessionStorage');
      expect(html).not.toContain('localStorage');
    }
  });
});

describe('scripts/invites.mjs --remote', () => {
  it('creates, lists and revokes through the admin API', async () => {
    const dev = await startDevServer(0, ctx);
    try {
      const cli = (...args: string[]) =>
        run(process.execPath, ['scripts/invites.mjs', ...args], {
          cwd: onlineDir,
          timeout: 30_000,
          env: { PATH: process.env.PATH, ADMIN_TOKEN },
        });
      const created = await cli(
        'create',
        '--label',
        'ALEX',
        '--max-uses',
        '3',
        '--expires',
        '7d',
        '--remote',
        dev.url,
      );
      const link = /link: (http:\/\/127\.0\.0\.1:\d+\/i\/([A-Za-z0-9_-]{32}))$/m.exec(created.stdout);
      expect(link, created.stdout).not.toBeNull();

      const listed = JSON.parse((await cli('list', '--json', '--remote', dev.url)).stdout);
      expect(listed).toHaveLength(1);
      expect(listed[0]).toMatchObject({ label: 'ALEX', maxUses: 3, status: 'active' });
      expect(JSON.stringify(listed)).not.toContain(link![2]);

      expect((await cli('revoke', listed[0].id, '--remote', dev.url)).stdout).toContain('revoked');
      expect((await listInvites(ctx))[0].status).toBe('revoked');
      await expect(cli('revoke', 'inothere2345', '--remote', dev.url)).rejects.toMatchObject({ code: 1 });

      // a wrong token, via --token (which wins over ADMIN_TOKEN)
      await expect(cli('list', '--remote', dev.url, '--token', 'wrong-token')).rejects.toMatchObject({
        stderr: expect.stringContaining('401'),
      });
    } finally {
      await new Promise((r) => dev.server.close(r));
    }
  });
});
