/**
 * POST /api/leaderboards/revalidate {maxRuns?, budgetMs?}: one step of the ghost re-validation on this deployment's build
 * (revalidate.ts); GET: its report without replaying. A deploy step drives it (dev/revalidate-ghosts.ts).
 *
 * Admin only: `authorization: Bearer <LEADERBOARD_ADMIN_TOKEN>` (no token configured: 503 revalidate_not_configured; another
 * token: 401). Rate limited per IP (`revalidate`); a step replays at most 50 runs and stops after 40 s, inside the function's
 * 60 s limit (vercel.json).
 */
import { timingSafeEqual } from 'node:crypto';
import type { Ctx } from './context.js';
import { HttpError, clientIp } from './http.js';
import { rateLimit } from './ratelimit.js';
import { revalidateStep, type RevalidationReport } from './revalidate.js';

const MAX_RUNS_PER_STEP = 50;
const DEFAULT_RUNS_PER_STEP = 20;
const MAX_BUDGET_MS = 40_000;

function authorized(ctx: Ctx, req: Request): void {
  const token = ctx.env.LEADERBOARD_ADMIN_TOKEN;
  if (!token) throw new HttpError(503, 'revalidate_not_configured', 'LEADERBOARD_ADMIN_TOKEN is not set');
  const given = (req.headers.get('authorization') ?? '').replace(/^Bearer\s+/i, '');
  const a = Buffer.from(given);
  const b = Buffer.from(token);
  if (a.length !== b.length || !timingSafeEqual(a, b))
    throw new HttpError(401, 'unauthorized', 'the re-validation needs the admin token');
}

function clampInt(v: unknown, lo: number, hi: number, fallback: number): number {
  return typeof v === 'number' && Number.isFinite(v) ? Math.max(lo, Math.min(hi, Math.floor(v))) : fallback;
}

export async function revalidateRequest(
  ctx: Ctx,
  req: Request,
  body: Record<string, unknown>,
): Promise<RevalidationReport> {
  await rateLimit(ctx, 'revalidate', clientIp(req));
  authorized(ctx, req);
  if (req.method === 'GET') return revalidateStep(ctx, { maxRuns: 0, budgetMs: 0 });
  return revalidateStep(ctx, {
    maxRuns: clampInt(body.maxRuns, 0, MAX_RUNS_PER_STEP, DEFAULT_RUNS_PER_STEP),
    budgetMs: clampInt(body.budgetMs, 0, MAX_BUDGET_MS, MAX_BUDGET_MS),
  });
}
