/**
 * TURN credentials (owner decision: Cloudflare Realtime TURN). The account's TURN key id and API token live
 * only in the function's env; a signed-in player gets short-lived ICE server credentials minted per request.
 * https://developers.cloudflare.com/realtime/turn/generate-credentials/
 */
import type { Ctx } from './context.js';
import { HttpError } from './http.js';
import { rateLimit } from './ratelimit.js';
import type { Session } from './sessions.js';

export interface IceServer {
  urls: string[];
  username?: string;
  credential?: string;
}

/** Public STUN: enough for most peers; returned on its own when TURN is not configured. */
export const FALLBACK_STUN: IceServer[] = [{ urls: ['stun:stun.cloudflare.com:3478'] }];

export function turnConfigured(env: Ctx['env']): boolean {
  return !!(env.CLOUDFLARE_TURN_KEY_ID && env.CLOUDFLARE_TURN_KEY_API_TOKEN);
}

function normalise(raw: unknown): IceServer[] {
  // generate-ice-servers returns {iceServers: [...]}; the older /generate returns {iceServers: {...}}
  const v = (raw as { iceServers?: unknown })?.iceServers;
  const list = Array.isArray(v) ? v : v ? [v] : [];
  const out: IceServer[] = [];
  for (const s of list as { urls?: unknown; username?: unknown; credential?: unknown }[]) {
    const urls = (Array.isArray(s.urls) ? s.urls : [s.urls])
      .filter((u): u is string => typeof u === 'string')
      // Cloudflare's docs advise dropping the port-53 variants: browsers time out on them and slow ICE down.
      .filter((u) => !/:53(\?|$)/.test(u));
    if (urls.length === 0) continue;
    const e: IceServer = { urls };
    if (typeof s.username === 'string') e.username = s.username;
    if (typeof s.credential === 'string') e.credential = s.credential;
    out.push(e);
  }
  return out;
}

export async function mintTurn(ctx: Ctx, s: Session, ip?: string) {
  await rateLimit(ctx, 'turn', s.playerId);
  if (ip) await rateLimit(ctx, 'turnIp', ip);
  await rateLimit(ctx, 'turnAll', 'all');
  const keyId = ctx.env.CLOUDFLARE_TURN_KEY_ID;
  const token = ctx.env.CLOUDFLARE_TURN_KEY_API_TOKEN;
  if (!keyId || !token) {
    throw new HttpError(
      503,
      'turn_not_configured',
      'TURN is not configured: set CLOUDFLARE_TURN_KEY_ID and CLOUDFLARE_TURN_KEY_API_TOKEN in the Vercel project. ' +
        'The iceServers in this response are STUN only; peers behind strict NATs will not connect.',
      {},
      { iceServers: FALLBACK_STUN },
    );
  }
  const ttl = ctx.config.turnTtlSec;
  let res: Response;
  try {
    res = await ctx.fetch(
      `https://rtc.live.cloudflare.com/v1/turn/keys/${encodeURIComponent(keyId)}/credentials/generate-ice-servers`,
      {
        method: 'POST',
        headers: { Authorization: `Bearer ${token}`, 'Content-Type': 'application/json' },
        body: JSON.stringify({ ttl }),
        signal: AbortSignal.timeout(5000),
      },
    );
  } catch (e) {
    throw new HttpError(502, 'turn_upstream', `TURN service unreachable: ${(e as Error).message}`);
  }
  if (!res.ok) throw new HttpError(502, 'turn_upstream', `TURN service answered ${res.status}`);
  const iceServers = normalise(await res.json().catch(() => null));
  if (iceServers.length === 0)
    throw new HttpError(502, 'turn_upstream', 'TURN service returned no ICE servers');
  return { iceServers, ttl, expiresAt: ctx.now() + ttl * 1000 };
}
