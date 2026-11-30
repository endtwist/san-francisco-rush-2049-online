/**
 * Anonymous player sessions. No accounts: POST /api/session with a name gives a random player id and an
 * opaque bearer token (stored in Redis with a sliding TTL). The client keeps the token in browser storage.
 * The optional build / ROM hashes (hashes only, never ROM data) are kept so rooms only mix compatible peers.
 *
 * With invites required (invites.ts), a session is made only for a browser holding an invite session, and carries that
 * invite: every call made with the token stops working once the invite is revoked or expires.
 */
import type { Ctx } from './context.js';
import { bad, bearer, clientIp, unauthorized } from './http.js';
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
  const s: Session = { playerId: playerId(), name, compat: compatOf(body), refreshedAt: ctx.now() };
  if (invite) s.inviteId = invite.inviteId;
  const token = sessionToken();
  await ctx.store.set(`sess:${token}`, JSON.stringify(s), ctx.config.sessionTtlSec);
  return { token, playerId: s.playerId, name: s.name };
}

/** Resolve the bearer token; refreshes the session's TTL. Throws 401, or 403 invite_required when its invite has ended. */
export async function requireSession(ctx: Ctx, req: Request): Promise<Session & { token: string }> {
  const token = bearer(req);
  if (!token) throw unauthorized();
  const raw = await ctx.store.get(`sess:${token}`);
  if (!raw) throw unauthorized('session expired or unknown');
  const s = JSON.parse(raw) as Session;
  if (invitesRequired(ctx.env) && !(s.inviteId && (await inviteStillValid(ctx, s.inviteId))))
    throw inviteRequired();
  // sliding expiry without an extra round trip on the hot path: refresh only after a quarter of the TTL
  if (ctx.now() - s.refreshedAt > (ctx.config.sessionTtlSec * 1000) / 4) {
    s.refreshedAt = ctx.now();
    await ctx.store.set(`sess:${token}`, JSON.stringify(s), ctx.config.sessionTtlSec);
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
