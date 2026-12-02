/**
 * The invites' remote admin: the same create / list / revoke as scripts/invites.mjs (lib/server/invites.ts), over HTTP, for an
 * operator who cannot read the deployment's Redis credentials (Vercel "sensitive" env vars come back blank from `vercel env pull`).
 *
 *   GET  /api/admin/list                               → {invites}: every invite's record, uses and status (never a code)
 *   POST /api/admin/create {label, maxUses?, expires?} → 201 {id, code, link, invite}: the code is shown only here
 *   POST /api/admin/revoke {id}                        → {invite}; 404 invite_not_found
 *   GET  /admin                                        → the admin page (adminPage below): HTML and script only, no secrets
 *
 * vercel.json rewrites /api/admin/:action to /api/admin?_action=:action, and /admin to /api/admin-page.
 *
 * Auth: `Authorization: Bearer <ADMIN_TOKEN>`. Both sides are hashed with SHA-256 and compared with timingSafeEqual, so the
 * time taken says nothing about the token or its length. ADMIN_TOKEN unset: every admin path (the page too) answers 404, as if
 * it did not exist. Failed auth is rate limited per IP (`adminAuth`): once over the limit, an IP gets 429 without its token
 * being checked. The responses are `no-store` and carry no CORS headers (the router's CORS is not applied here), so only a
 * same-origin page or a non-browser client can call it. No token or code is ever logged.
 */
import { createHash, timingSafeEqual } from 'node:crypto';
import type { Ctx } from './context.js';
import { HttpError, bad, clientIp, errorResponse, json, notFound, readJson } from './http.js';
import { INVITE_ID_RE, createInvite, listInvites, revokeInvite } from './invites.js';
import { rateLimit } from './ratelimit.js';
import { ADMIN_PAGE_HTML } from './admin-page.js';
import { listNetStats } from './netstats.js';

const ADMIN_HEADERS = {
  'cache-control': 'no-store',
  'referrer-policy': 'no-referrer',
  'x-content-type-options': 'nosniff',
  'x-robots-tag': 'noindex, nofollow',
};

const sha256 = (s: string) => createHash('sha256').update(s).digest();

/** Whether the request is for the admin (the API or its page); the router hands these to handleAdmin before anything else. */
export function isAdminPath(url: URL): boolean {
  const p = url.pathname.replace(/\/+$/, '');
  return p === '/admin' || p === '/api/admin-page' || p === '/api/admin' || p.startsWith('/api/admin/');
}

/** The action of /api/admin/<action> or its rewritten form /api/admin?_action=<action>. */
function actionOf(url: URL): string | undefined {
  const segs = url.pathname.split('/').filter(Boolean);
  if (segs[0] === 'api' && segs[1] === 'admin' && segs.length === 3) return segs[2];
  if (segs.length === 2) return url.searchParams.get('_action') ?? undefined;
  return undefined;
}

/** The failed-auth counter of this IP's current window (the same fixed windows as rateLimit). */
function failureKey(ctx: Ctx, ip: string): { key: string; windowSec: number; max: number } {
  const [max, windowSec] = ctx.config.limits.adminAuth;
  const win = Math.floor(ctx.now() / 1000 / windowSec);
  return { key: `rl:adminAuth:${ip}:${win}`, windowSec, max };
}

/** Checks the bearer token; a wrong or missing one counts against the IP. */
async function authorize(ctx: Ctx, req: Request, adminToken: string): Promise<void> {
  const ip = clientIp(req);
  const { key, windowSec, max } = failureKey(ctx, ip);
  if (Number((await ctx.store.get(key)) ?? 0) >= max) {
    const retry = Math.max(
      1,
      Math.ceil((Math.floor(ctx.now() / 1000 / windowSec) + 1) * windowSec - ctx.now() / 1000),
    );
    throw new HttpError(429, 'rate_limited', `too many failed attempts; retry in ${retry}s`, {
      'retry-after': String(retry),
    });
  }
  const m = /^Bearer\s+(\S+)\s*$/i.exec(req.headers.get('authorization') ?? '');
  if (m && timingSafeEqual(sha256(m[1]), sha256(adminToken))) return;
  await ctx.store.incr(key, windowSec + 1);
  throw new HttpError(401, 'unauthorized', 'the admin token is missing or wrong', {
    'www-authenticate': 'Bearer',
  });
}

/** `expires`: ms since the epoch, a relative 14d / 48h / 90m, or a date / date-time; null for none. */
export function parseExpiry(value: unknown, now: number): number | null {
  if (value === undefined || value === null || value === '') return null;
  if (typeof value === 'number') return value;
  if (typeof value !== 'string')
    throw bad('bad_expiry', 'expires is 14d, 48h, 90m, a date, or ms since the epoch');
  const relative = /^(\d+)\s*([dhm])$/.exec(value.trim());
  if (relative)
    return (
      now + Number(relative[1]) * { d: 86_400_000, h: 3_600_000, m: 60_000 }[relative[2] as 'd' | 'h' | 'm']
    );
  const t = Date.parse(value);
  if (Number.isNaN(t)) throw bad('bad_expiry', 'expires is 14d, 48h, 90m, a date, or ms since the epoch');
  return t;
}

function parseMaxUses(value: unknown): number | null {
  if (value === undefined || value === null || value === '') return null;
  const n = typeof value === 'string' ? Number(value) : value;
  if (typeof n !== 'number') throw bad('bad_max_uses', 'max uses must be a positive whole number');
  return n;
}

/** The links' origin: INVITE_BASE_URL, else the origin the request came to. */
function linkBase(ctx: Ctx, url: URL): string {
  return (ctx.env.INVITE_BASE_URL || url.origin).replace(/\/+$/, '');
}

async function route(req: Request, ctx: Ctx, adminToken: string): Promise<Response> {
  const url = new URL(req.url);
  const path = url.pathname.replace(/\/+$/, '');
  const m = req.method;

  if (path === '/admin' || path === '/api/admin-page') {
    if (m !== 'GET' && m !== 'HEAD') throw notFound('no_route');
    return adminPage();
  }

  await rateLimit(ctx, 'ip', clientIp(req));
  await authorize(ctx, req, adminToken);
  const action = actionOf(url);

  if (action === 'list' && m === 'GET') return json({ invites: await listInvites(ctx) });

  // the players' net stats of their races (netstats.ts), newest first
  if (action === 'netstats' && m === 'GET')
    return json({ reports: await listNetStats(ctx, Number(url.searchParams.get('limit') ?? 50)) });

  if (action === 'create' && m === 'POST') {
    const body = await readJson(req);
    const { code, invite } = await createInvite(ctx, {
      label: typeof body.label === 'string' ? body.label : '',
      maxUses: parseMaxUses(body.maxUses),
      expiresAt: parseExpiry(body.expires, ctx.now()),
    });
    return json({ id: invite.id, code, link: `${linkBase(ctx, url)}/i/${code}`, invite }, 201);
  }

  if (action === 'revoke' && m === 'POST') {
    const { id } = await readJson(req);
    if (typeof id !== 'string' || !INVITE_ID_RE.test(id))
      throw bad('bad_id', 'id is an invite id (see list)');
    const invite = await revokeInvite(ctx, id);
    if (!invite) throw notFound('invite_not_found', 'no such invite');
    return json({ invite });
  }

  throw notFound('no_route', `${m} ${url.pathname} is not an admin endpoint`);
}

/** Every admin request: the API (/api/admin/...) and the page (/admin). 404 throughout while ADMIN_TOKEN is unset. */
export async function handleAdmin(req: Request, ctx: Ctx): Promise<Response> {
  const adminToken = ctx.env.ADMIN_TOKEN;
  let res: Response;
  try {
    if (!adminToken) throw notFound('no_route', 'not an endpoint');
    res = await route(req, ctx, adminToken);
  } catch (e) {
    res = errorResponse(e);
  }
  for (const [k, v] of Object.entries(ADMIN_HEADERS)) res.headers.set(k, v);
  return res;
}

/** The page: static HTML whose one script and style run under a per-response nonce (CSP allows nothing else). */
function adminPage(): Response {
  const nonce = Buffer.from(crypto.getRandomValues(new Uint8Array(16))).toString('base64');
  const csp = [
    "default-src 'none'",
    `script-src 'nonce-${nonce}'`,
    `style-src 'nonce-${nonce}'`,
    "connect-src 'self'",
    "img-src 'self'",
    "base-uri 'none'",
    "form-action 'none'",
    "frame-ancestors 'none'",
  ].join('; ');
  return new Response(ADMIN_PAGE_HTML.replaceAll('{{NONCE}}', nonce), {
    status: 200,
    headers: {
      'content-type': 'text/html; charset=utf-8',
      'content-security-policy': csp,
      'x-frame-options': 'DENY',
    },
  });
}
