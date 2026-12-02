/**
 * Anonymous player sessions. No accounts: POST /api/session with a name gives a random player id and an
 * opaque bearer token (stored in Redis with a sliding TTL). The client keeps the token in browser storage.
 * The optional build / ROM hashes (hashes only, never ROM data) are kept so rooms only mix compatible peers.
 *
 * With invites required (invites.ts), a session is made only for a browser holding an invite session, and carries that
 * invite: every call made with the token stops working once the invite is revoked or expires.
 *
 * A browser's player id is stable: the page sends its stored identity secret (the one the leaderboards use, kept in the browser's
 * storage) and the player id is a hash of it, so a reloaded page, or a second tab, is the same player and takes back the same room
 * seat instead of a second one. The newest session of a player is its live connection (`conn:{playerId}`): calls made with an older
 * token of that player fail with 409 superseded, so the tab the player left behind stops acting for them.
 */
import type { Ctx } from './context.js';
import { HttpError, bad, bearer, clientIp, unauthorized } from './http.js';
import { inviteRequired, inviteStillValid, invitesRequired, requireInvite } from './invites.js';
import { playerId, sessionToken } from './ids.js';
import { PLAYER_NAME_MAX, cleanName } from './names.js';
import { rateLimit } from './ratelimit.js';

export interface Session {
  playerId: string;
  name: string;
  /** `${buildHash}:${romHash}`; peers in one room must match. 'dev' when not given. */
  compat: string;
  refreshedAt: number;
  /** The invite this session was made under; absent when invites were off. */
  inviteId?: string;
  /** The player id comes from the browser's identity secret: only the player's newest session may act (conn:{playerId}). */
  browserBound?: boolean;
}

const BROWSER_SECRET_RE = /^[A-Za-z0-9_-]{32,128}$/;
const PLAYER_ID_ALPHABET = 'abcdefghijkmnpqrstuvwxyz23456789';
const connKey = (playerId: string) => `conn:${playerId}`;

/** The lobby player id of a browser's identity secret: 'p' and 11 characters of its hash (the shape of a random player id). */
export async function playerIdOfBrowserSecret(secret: string): Promise<string> {
  const digest = new Uint8Array(
    await crypto.subtle.digest('SHA-256', new TextEncoder().encode(`rush2049-lobby-player:${secret}`)),
  );
  let id = 'p';
  for (let i = 0; i < 11; i++) id += PLAYER_ID_ALPHABET[digest[i] % PLAYER_ID_ALPHABET.length];
  return id;
}

function browserSecretOf(body: Record<string, unknown>): string | null {
  const secret = body.secret;
  if (secret === undefined) return null;
  if (typeof secret !== 'string' || !BROWSER_SECRET_RE.test(secret))
    throw bad('bad_secret', 'secret must be 32-128 base64url characters');
  return secret;
}

const HEX = /^[0-9a-f]{8,64}$/;

export function compatOf(body: Record<string, unknown>): string {
  const b = body.buildHash,
    r = body.romHash;
  if (b === undefined && r === undefined) return 'dev';
  if (typeof b !== 'string' || !HEX.test(b))
    throw bad('bad_build_hash', 'buildHash must be 8-64 lower-case hex digits');
  if (r !== undefined && (typeof r !== 'string' || !/^[0-9a-f]{40}$/.test(r)))
    throw bad('bad_rom_hash', 'romHash must be a SHA-1 (40 hex digits)');
  return `${b}:${r ?? '-'}`;
}

export async function createSession(ctx: Ctx, req: Request, body: Record<string, unknown>) {
  await rateLimit(ctx, 'session', clientIp(req));
  const invite = await requireInvite(ctx, req);
  const name = cleanName(body.name, PLAYER_NAME_MAX);
  const secret = browserSecretOf(body);
  const s: Session = {
    playerId: secret ? await playerIdOfBrowserSecret(secret) : playerId(),
    name,
    compat: compatOf(body),
    refreshedAt: ctx.now(),
  };
  if (invite) s.inviteId = invite.inviteId;
  if (secret) s.browserBound = true;
  const token = sessionToken();
  await ctx.store.batch([
    { op: 'set', key: `sess:${token}`, value: JSON.stringify(s), ttlSec: ctx.config.sessionTtlSec },
    // this session is now the player's live connection: an older tab's token stops acting for the player
    ...(secret
      ? [{ op: 'set' as const, key: connKey(s.playerId), value: token, ttlSec: ctx.config.sessionTtlSec }]
      : []),
  ]);
  return { token, playerId: s.playerId, name: s.name };
}

export function superseded(): HttpError {
  return new HttpError(409, 'superseded', 'this player opened the game in another tab');
}

/** Resolve the bearer token; refreshes the session's TTL. Throws 401, or 403 invite_required when its invite has ended. */
export async function requireSession(ctx: Ctx, req: Request): Promise<Session & { token: string }> {
  const token = bearer(req);
  if (!token) throw unauthorized();
  return sessionOfToken(ctx, token);
}

/**
 * The session of a token (requireSession's bearer, or the token in a page's unload beacon, which can carry no header). Throws 401,
 * 403 invite_required, or 409 superseded when a newer session of the same browser player has replaced it.
 */
export async function sessionOfToken(ctx: Ctx, token: string): Promise<Session & { token: string }> {
  const raw = await ctx.store.get(`sess:${token}`);
  if (!raw) throw unauthorized('session expired or unknown');
  const s = JSON.parse(raw) as Session;
  if (invitesRequired(ctx.env) && !(s.inviteId && (await inviteStillValid(ctx, s.inviteId))))
    throw inviteRequired();
  if (s.browserBound && (await ctx.store.get(connKey(s.playerId))) !== token) throw superseded();
  // sliding expiry without an extra round trip on the hot path: refresh only after a quarter of the TTL
  if (ctx.now() - s.refreshedAt > (ctx.config.sessionTtlSec * 1000) / 4) {
    s.refreshedAt = ctx.now();
    await ctx.store.batch([
      { op: 'set', key: `sess:${token}`, value: JSON.stringify(s), ttlSec: ctx.config.sessionTtlSec },
      ...(s.browserBound
        ? [{ op: 'expire' as const, key: connKey(s.playerId), ttlSec: ctx.config.sessionTtlSec }]
        : []),
    ]);
  }
  return { ...s, token };
}

export async function renameSession(
  ctx: Ctx,
  s: Session & { token: string },
  rawName: unknown,
): Promise<Session> {
  const name = cleanName(rawName, PLAYER_NAME_MAX);
  const next: Session = { ...s, name };
  delete (next as Partial<Session & { token: string }>).token;
  await ctx.store.set(`sess:${s.token}`, JSON.stringify(next), ctx.config.sessionTtlSec);
  return next;
}
