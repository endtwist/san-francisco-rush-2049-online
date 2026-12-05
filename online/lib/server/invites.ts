/**
 * Invite links: the private preview's gate, off since online play went public (owner decision 2026-12-05; invitesRequired: on only with
 * ONLINE_INVITES=on). With the gate off, an old invite link (/i/<code>, ?invite=<code>) just opens the page. With it on, a tester opens a link
 * (`https://<host>/i/<code>`, or the page with `?invite=<code>` / `#invite=<code>`), which sets a browser session cookie, and
 * everything that costs or matters checks that session:
 *  - POST /api/session (so every bearer-token call: rooms, quick match, signalling, TURN credentials) and the anonymous room
 *    reads (the browser list, a room's state);
 *  - the leaderboards' writes (claiming a name, submitting a run).
 * The page, the leaderboards' reads, the ghosts' runs and /api/health stay public, so the game itself and offline play load
 * without an invite.
 *
 * Storage (no TTL unless said):
 *  - `invite:<id>`        the invite: label, created, optional max uses and expiry, revoked flag (InviteRecord);
 *  - `invcode:<sha256>`   the invite id, by the SHA-256 of its code (the code itself is never stored: it is shown once, at
 *                         creation);
 *  - `invuses:<id>`       how many browsers redeemed it;
 *  - `invites:index`      a sorted set of every invite id by creation time (the admin list);
 *  - `isess:<sha256>`     a browser's invite session, by the SHA-256 of its cookie value, with a TTL (inviteSessionTtlSec, capped
 *                         at the invite's expiry).
 * A lobby session (sessions.ts) carries the invite it was made under; revoking or expiring that invite ends the browser
 * sessions and the lobby sessions made under it (each instance re-reads an invite at most every inviteCacheMs).
 *
 * Codes and session ids never appear in logs or error messages, and are never compared as strings: each is looked up by its
 * SHA-256, so the time a lookup takes says nothing about the secret.
 */
import { createHash } from 'node:crypto';
import type { Ctx } from './context.js';
import { HttpError, clientIp } from './http.js';
import { inviteId as newInviteId } from './ids.js';
import { rateLimit } from './ratelimit.js';

/** 24 random bytes: 192 bits, 32 base64url characters. */
const INVITE_CODE_BYTES = 24;
export const INVITE_CODE_RE = /^[A-Za-z0-9_-]{32}$/;
const SESSION_ID_BYTES = 32;
const SESSION_ID_RE = /^[A-Za-z0-9_-]{43}$/;
export const INVITE_ID_RE = /^i[a-z2-9]{11}$/;
export const INVITE_COOKIE = 'rush_invite';
const LABEL_MAX = 80;
const INDEX_KEY = 'invites:index';

export interface InviteRecord {
  id: string;
  label: string;
  createdAt: number;
  /** null: any number of browsers may redeem it. */
  maxUses: number | null;
  /** ms; null: no expiry. Sessions made under it end at this time too. */
  expiresAt: number | null;
  revoked: boolean;
  revokedAt: number | null;
  /**
   * A room invite's (createRoomInvite): the invite of the player who asked for it. Its sessions last only while that invite's do, so
   * revoking a tester's invite also ends the sessions of the friends they brought in. Absent on the admin's invites.
   */
  parentId?: string | null;
}

export interface InviteSummary extends InviteRecord {
  uses: number;
  status: 'active' | 'revoked' | 'expired' | 'used up';
}

export interface InviteSession {
  inviteId: string;
  /** The `isess:` key's hash part (the SHA-256 of the cookie value). */
  sessionHash: string;
}

const sha256 = (s: string) => createHash('sha256').update(s).digest('hex');

function randomToken(bytes: number): string {
  return Buffer.from(crypto.getRandomValues(new Uint8Array(bytes))).toString('base64url');
}

export const newInviteCode = () => randomToken(INVITE_CODE_BYTES);

/**
 * Whether online play needs an invite. Online play is public (owner decision 2026-12-05): no invite is needed anywhere, on Vercel or
 * off it. ONLINE_INVITES=on turns the gate back on (an operator's switch; the tests of the gate use it).
 */
export function invitesRequired(env: Ctx['env']): boolean {
  return env.ONLINE_INVITES === 'on';
}

export const inviteRequired = () =>
  new HttpError(403, 'invite_required', 'online play is closed on this lobby (ONLINE_INVITES=on)');

function inviteStatus(inv: InviteRecord, uses: number, now: number): InviteSummary['status'] {
  if (inv.revoked) return 'revoked';
  if (inv.expiresAt !== null && now >= inv.expiresAt) return 'expired';
  if (inv.maxUses !== null && uses >= inv.maxUses) return 'used up';
  return 'active';
}

/** An invite whose sessions are still good: not revoked, not expired (a used-up invite's existing sessions are). */
const sessionsLive = (inv: InviteRecord | null, now: number) =>
  !!inv && !inv.revoked && (inv.expiresAt === null || now < inv.expiresAt);

// ------------------------------------------------------------------ admin: create, list, revoke

export interface CreateInviteOptions {
  label: string;
  maxUses?: number | null;
  /** ms */
  expiresAt?: number | null;
  /** A chosen code (32 base64url characters) instead of a random one: the dev server's fixed local invite (ONLINE_DEV_INVITE). */
  code?: string;
  /** A room invite's parent invite (InviteRecord.parentId). */
  parentId?: string | null;
}

/** Create an invite. The code is returned here only: the store keeps its hash. */
export async function createInvite(
  ctx: Ctx,
  opts: CreateInviteOptions,
): Promise<{ code: string; invite: InviteRecord }> {
  const label = String(opts.label ?? '').trim();
  const printable = [...label].every((ch) => ch >= ' ' && ch !== '\u007f');
  if (!label || label.length > LABEL_MAX || !printable)
    throw new HttpError(400, 'bad_label', `the label must be 1-${LABEL_MAX} printable characters`);
  const maxUses = opts.maxUses ?? null;
  if (maxUses !== null && (!Number.isInteger(maxUses) || maxUses < 1))
    throw new HttpError(400, 'bad_max_uses', 'max uses must be a positive whole number');
  const expiresAt = opts.expiresAt ?? null;
  if (expiresAt !== null && (!Number.isFinite(expiresAt) || expiresAt <= ctx.now()))
    throw new HttpError(400, 'bad_expiry', 'the expiry must be in the future');
  const invite: InviteRecord = {
    id: newInviteId(),
    label,
    createdAt: ctx.now(),
    maxUses,
    expiresAt,
    revoked: false,
    revokedAt: null,
    ...(opts.parentId ? { parentId: opts.parentId } : {}),
  };
  if (opts.code !== undefined && !INVITE_CODE_RE.test(opts.code))
    throw new HttpError(400, 'bad_code', 'an invite code is 32 base64url characters');
  const code = opts.code ?? newInviteCode();
  await ctx.store.setPermanent(`invite:${invite.id}`, JSON.stringify(invite));
  if (!(await ctx.store.setPermanent(`invcode:${sha256(code)}`, invite.id, { nx: true })))
    throw new Error('invite code collision'); // 192 random bits: not expected to happen
  await ctx.store.zaddLower(INDEX_KEY, invite.id, invite.createdAt);
  return { code, invite };
}

async function readInvite(ctx: Ctx, id: string): Promise<InviteRecord | null> {
  if (!INVITE_ID_RE.test(id)) return null;
  const raw = await ctx.store.get(`invite:${id}`);
  return raw ? (JSON.parse(raw) as InviteRecord) : null;
}

export async function listInvites(ctx: Ctx): Promise<InviteSummary[]> {
  const count = await ctx.store.zcard(INDEX_KEY);
  const ids = (await ctx.store.zrangeAsc(INDEX_KEY, 0, count - 1)).map((e) => e.member);
  if (ids.length === 0) return [];
  const records = await ctx.store.mget(ids.map((id) => `invite:${id}`));
  const uses = await ctx.store.mget(ids.map((id) => `invuses:${id}`));
  const now = ctx.now();
  const out: InviteSummary[] = [];
  records.forEach((raw, i) => {
    if (!raw) return;
    const inv = JSON.parse(raw) as InviteRecord;
    const n = Number(uses[i] ?? 0);
    out.push({ ...inv, uses: n, status: inviteStatus(inv, n, now) });
  });
  return out;
}

/** Revoke an invite: no new redemptions, and every session made under it ends. Returns the record, or null if unknown. */
export async function revokeInvite(ctx: Ctx, id: string): Promise<InviteRecord | null> {
  const inv = await readInvite(ctx, id);
  if (!inv) return null;
  if (!inv.revoked) {
    inv.revoked = true;
    inv.revokedAt = ctx.now();
    await ctx.store.setPermanent(`invite:${id}`, JSON.stringify(inv));
  }
  ctx.cache.delete(`invite:${id}`);
  return inv;
}

// ------------------------------------------------------------------ checking sessions

/** The invite record, cached per instance for inviteCacheMs (revocation reaches every instance within that time). */
async function cachedInvite(ctx: Ctx, id: string): Promise<InviteRecord | null> {
  const key = `invite:${id}`;
  const hit = ctx.cache.get(key);
  if (hit && ctx.now() - hit.at < ctx.config.inviteCacheMs) return hit.value as InviteRecord | null;
  const inv = await readInvite(ctx, id);
  ctx.cache.set(key, { at: ctx.now(), value: inv });
  return inv;
}

/** Whether a lobby session's invite still lets it play: a room invite only while its parent invite does too. */
export async function inviteStillValid(ctx: Ctx, inviteId: string): Promise<boolean> {
  const inv = await cachedInvite(ctx, inviteId);
  if (!sessionsLive(inv, ctx.now())) return false;
  return !inv!.parentId || sessionsLive(await cachedInvite(ctx, inv!.parentId), ctx.now());
}

// ------------------------------------------------------------------ room invites

/** A room invite lets this many browsers in, for this long (capped at the parent invite's expiry). */
export const ROOM_INVITE_MAX_USES = 32;
export const ROOM_INVITE_TTL_MS = 24 * 3600 * 1000;

/**
 * A room invite: an invite code for the link a player in a room copies for a friend (the page's "Copy invite":
 * `/?invite=<code>&room=<room code>`). It is an ordinary invite (a random 192-bit code, redeemed through /api/invite) whose parent is the
 * asking player's own invite: at most ROOM_INVITE_MAX_USES browsers, for a day, and only while the parent invite is live. The room code
 * alone (6 characters) never opens the gate.
 */
export async function createRoomInvite(
  ctx: Ctx,
  parentInviteId: string,
  roomCode: string,
): Promise<{ code: string; invite: InviteRecord }> {
  const parent = await readInvite(ctx, parentInviteId);
  if (!sessionsLive(parent, ctx.now()) || parent!.parentId) throw inviteRequired(); // one level: a friend's link does not breed
  const day = ctx.now() + ROOM_INVITE_TTL_MS;
  return createInvite(ctx, {
    label: `room ${roomCode}`,
    maxUses: ROOM_INVITE_MAX_USES,
    expiresAt: parent!.expiresAt === null ? day : Math.min(day, parent!.expiresAt),
    parentId: parent!.id,
  });
}

function cookieValue(req: Request, name: string): string | null {
  const header = req.headers.get('cookie');
  if (!header) return null;
  for (const part of header.split(';')) {
    const eq = part.indexOf('=');
    if (eq < 0) continue;
    if (part.slice(0, eq).trim() === name) return part.slice(eq + 1).trim();
  }
  return null;
}

/** The request's invite session (its cookie), if it holds a live one. */
export async function inviteSessionOf(ctx: Ctx, req: Request): Promise<InviteSession | null> {
  const sid = cookieValue(req, INVITE_COOKIE);
  if (!sid || !SESSION_ID_RE.test(sid)) return null;
  const sessionHash = sha256(sid);
  const raw = await ctx.store.get(`isess:${sessionHash}`);
  if (!raw) return null;
  const { inviteId } = JSON.parse(raw) as { inviteId: string };
  if (!(await inviteStillValid(ctx, inviteId))) return null;
  return { inviteId, sessionHash };
}

/** The request's invite session; throws 403 invite_required without one. Null when invites are off. */
export async function requireInvite(ctx: Ctx, req: Request): Promise<InviteSession | null> {
  if (!invitesRequired(ctx.env)) return null;
  const s = await inviteSessionOf(ctx, req);
  if (!s) throw inviteRequired();
  return s;
}

// ------------------------------------------------------------------ redeeming a link

export type RedeemFailure = 'invite_invalid' | 'invite_revoked' | 'invite_expired' | 'invite_used_up';

export class RedeemError extends HttpError {
  constructor(readonly reason: RedeemFailure) {
    super(reason === 'invite_invalid' ? 404 : 410, reason, 'this invite link does not work');
  }
}

/**
 * Redeem an invite code for this browser: a new invite session (or the one the browser already holds under the same invite,
 * which costs no use). Rate limited per IP. Returns the Set-Cookie header value.
 */
export async function redeemInvite(ctx: Ctx, req: Request, code: unknown): Promise<{ setCookie: string }> {
  await rateLimit(ctx, 'invite', clientIp(req));
  if (typeof code !== 'string' || !INVITE_CODE_RE.test(code)) throw new RedeemError('invite_invalid');
  const id = await ctx.store.get(`invcode:${sha256(code)}`);
  const inv = id ? await readInvite(ctx, id) : null;
  if (!inv) throw new RedeemError('invite_invalid');
  const now = ctx.now();
  if (inv.revoked) throw new RedeemError('invite_revoked');
  if (inv.expiresAt !== null && now >= inv.expiresAt) throw new RedeemError('invite_expired');
  if (inv.parentId && !(await inviteStillValid(ctx, inv.id))) throw new RedeemError('invite_revoked'); // the parent's ended

  const held = await inviteSessionOf(ctx, req);
  if (held && held.inviteId === inv.id) {
    // the same browser again: renew its session (cookie and store alike) without counting a use
    const ttl = sessionTtlSec(ctx, inv);
    await ctx.store.batch([{ op: 'expire', key: `isess:${held.sessionHash}`, ttlSec: ttl }]);
    return { setCookie: sessionCookie(cookieValue(req, INVITE_COOKIE)!, ttl) };
  }
  if (inv.maxUses !== null) {
    const n = await ctx.store.incrPermanent(`invuses:${inv.id}`);
    if (n > inv.maxUses) throw new RedeemError('invite_used_up');
  } else {
    await ctx.store.incrPermanent(`invuses:${inv.id}`);
  }
  const sid = randomToken(SESSION_ID_BYTES);
  const ttl = sessionTtlSec(ctx, inv);
  await ctx.store.set(`isess:${sha256(sid)}`, JSON.stringify({ inviteId: inv.id, createdAt: now }), ttl);
  return { setCookie: sessionCookie(sid, ttl) };
}

function sessionTtlSec(ctx: Ctx, inv: InviteRecord): number {
  const untilExpiry = inv.expiresAt === null ? Infinity : Math.ceil((inv.expiresAt - ctx.now()) / 1000);
  return Math.max(1, Math.min(ctx.config.inviteSessionTtlSec, untilExpiry));
}

function sessionCookie(sid: string, maxAgeSec: number): string {
  // Secure: browsers also accept it from http://localhost, so local runs work the same way
  return `${INVITE_COOKIE}=${sid}; Max-Age=${maxAgeSec}; Path=/; HttpOnly; Secure; SameSite=Lax`;
}

/** The invite code of a redemption request: /i/<code>, /api/invite?code=<code> or ?invite=<code>. */
export function codeFromUrl(url: URL, pathCode: string | undefined): string | null {
  return pathCode ?? url.searchParams.get('code') ?? url.searchParams.get('invite');
}

/**
 * GET /i/<code>: redeem and redirect to the page with the code gone from the address bar (303 to `/`; on failure to
 * `/?invite_status=<reason>`). No-referrer, so the code does not leak to the page's requests either.
 */
export async function redeemByLink(ctx: Ctx, req: Request, code: string | null): Promise<Response> {
  const headers = new Headers({ 'cache-control': 'no-store', 'referrer-policy': 'no-referrer' });
  if (!invitesRequired(ctx.env)) {
    // online play is public: an old invite link opens the page, and nothing is redeemed
    headers.set('location', '/');
    return new Response(null, { status: 303, headers });
  }
  try {
    const { setCookie } = await redeemInvite(ctx, req, code);
    headers.set('set-cookie', setCookie);
    headers.set('location', '/');
  } catch (e) {
    if (!(e instanceof HttpError)) throw e;
    const reason = e.status === 429 ? 'rate_limited' : e.code;
    headers.set('location', `/?invite_status=${encodeURIComponent(reason)}`);
    if (e.headers['retry-after']) headers.set('retry-after', e.headers['retry-after']);
  }
  return new Response(null, { status: 303, headers });
}
