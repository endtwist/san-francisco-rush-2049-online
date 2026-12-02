/**
 * Net stats: each player's measured record of a race (web/online/src/net-stats.ts NetStats.summary: frame times, rollbacks,
 * stalls, input and canonical arrival times, the link's path and round trip, the sound's queue, the cars' on-screen jitter), sent
 * once at the race's end. Kept 14 days for diagnosing how real matches played; read through the admin API
 * (GET /api/admin/netstats).
 *
 *   POST /api/netstats {matchId, seat, summary}   (a session)       -> 201 {id}
 *   GET  /api/admin/netstats?limit=N             (the admin token) -> {reports: [{id, at, playerId, matchId, seat, summary}]}
 *
 * The record holds no name: the player id, the match id and the seat only.
 */
import type { Ctx } from './context.js';
import { bad } from './http.js';
import { msgId } from './ids.js';
import type { Session } from './sessions.js';

export const NETSTATS_TTL_SEC = 14 * 86_400;
/** A summary is a few KB; this leaves room and refuses anything else. */
export const MAX_NETSTATS_BODY = 24 * 1024;
const INDEX = 'netstats:index';
const MATCH_ID_RE = /^m[a-z2-9]{11}$/;

export interface NetStatsReport {
  id: string;
  at: number;
  playerId: string;
  matchId: string;
  seat: number;
  summary: Record<string, unknown>;
}

export async function submitNetStats(
  ctx: Ctx,
  s: Session,
  body: Record<string, unknown>,
): Promise<{ id: string }> {
  const { matchId, seat, summary } = body;
  if (typeof matchId !== 'string' || !MATCH_ID_RE.test(matchId))
    throw bad('bad_match_id', 'matchId is a match id');
  if (typeof seat !== 'number' || !Number.isInteger(seat) || seat < 0 || seat > 15)
    throw bad('bad_seat', 'seat is 0-15');
  if (typeof summary !== 'object' || summary === null || Array.isArray(summary))
    throw bad('bad_summary', 'summary is an object');
  const at = ctx.now();
  const id = `${matchId}.${seat}.${msgId()}`;
  const report: NetStatsReport = {
    id,
    at,
    playerId: s.playerId,
    matchId,
    seat,
    summary: summary as Record<string, unknown>,
  };
  await ctx.store.set(`netstats:r:${id}`, JSON.stringify(report), NETSTATS_TTL_SEC);
  await ctx.store.batch([
    { op: 'zadd', key: INDEX, score: at, member: id },
    { op: 'expire', key: INDEX, ttlSec: NETSTATS_TTL_SEC },
  ]);
  await ctx.store.zremBelow(INDEX, at - NETSTATS_TTL_SEC * 1000);
  return { id };
}

/** The newest reports first, at most `limit` (1-200). */
export async function listNetStats(ctx: Ctx, limit: number): Promise<NetStatsReport[]> {
  const n = Math.min(Math.max(Math.floor(Number.isFinite(limit) ? limit : 50), 1), 200);
  const now = ctx.now();
  const ids = await ctx.store.zrangeDesc(INDEX, now - NETSTATS_TTL_SEC * 1000, now, n);
  if (!ids.length) return [];
  const raws = await ctx.store.mget(ids.map((id) => `netstats:r:${id}`));
  return raws.filter((r): r is string => r !== null).map((r) => JSON.parse(r) as NetStatsReport);
}
