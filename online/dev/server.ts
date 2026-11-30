/**
 * Local dev server: serves every /api/* endpoint from the same router the Vercel functions use, on plain
 * node:http. With UPSTASH_REDIS_REST_URL/TOKEN unset it runs on the in-memory store. `vercel dev` works too;
 * this needs no Vercel account.
 *
 *   npm run dev            # http://localhost:8787/api/health
 *   PORT=9000 npm run dev
 *   ONLINE_DEV_LIMIT_SCALE=1 npm run dev    # the production rate limits (default here: 20 times higher, since every local
 *                                           # browser tab, page and test run comes from one IP, 127.0.0.1)
 *   ONLINE_DEV_INVITE=<32 base64url chars> npm run dev   # the local invite's code (default: a random one)
 *   ONLINE_INVITES=off npm run dev          # no invites needed (never honoured on Vercel)
 *
 * Online play needs an invite (lib/server/invites.ts). The in-memory store starts empty, so the dev server makes one invite at
 * start and prints its link: open it in the browser (or pass the code to web/test/online_e2e.mjs --invite) before playing.
 */
import { createServer, type IncomingMessage, type Server, type ServerResponse } from 'node:http';
import type { AddressInfo } from 'node:net';
import { DEFAULT_SERVER_CONFIG, makeContext, type Ctx, type ServerConfig } from '../lib/server/context.js';
import { createInvite, invitesRequired } from '../lib/server/invites.js';
import { handle } from '../lib/server/router.js';

async function toRequest(req: IncomingMessage, base: string): Promise<Request> {
  const chunks: Buffer[] = [];
  for await (const c of req) chunks.push(c as Buffer);
  const headers = new Headers();
  for (const [k, v] of Object.entries(req.headers)) {
    if (v === undefined) continue;
    headers.set(k, Array.isArray(v) ? v.join(', ') : v);
  }
  // Behave like Vercel's edge: the client IP header comes from the platform (here: the socket), unless the
  // caller is a local test harness simulating many clients via x-forwarded-for.
  if (!headers.has('x-forwarded-for')) headers.set('x-forwarded-for', req.socket.remoteAddress ?? 'local');
  const body =
    chunks.length && req.method !== 'GET' && req.method !== 'HEAD' ? Buffer.concat(chunks) : undefined;
  return new Request(new URL(req.url ?? '/', base), { method: req.method, headers, body });
}

async function send(res: ServerResponse, r: Response) {
  res.statusCode = r.status;
  r.headers.forEach((v, k) => res.setHeader(k, v));
  res.end(Buffer.from(await r.arrayBuffer()));
}

export function startDevServer(
  port = 0,
  ctx: Ctx = makeContext(),
): Promise<{ server: Server; url: string; ctx: Ctx }> {
  const server = createServer((req, res) => {
    void (async () => {
      try {
        const base = `http://${req.headers.host ?? 'localhost'}`;
        await send(res, await handle(await toRequest(req, base), ctx));
      } catch (e) {
        res.statusCode = 500;
        res.end(String(e));
      }
    })();
  });
  return new Promise((resolve) => {
    server.listen(port, '127.0.0.1', () => {
      const { port: p } = server.address() as AddressInfo;
      resolve({ server, url: `http://127.0.0.1:${p}`, ctx });
    });
  });
}

/** The dev server's rate limits are this many times the production ones unless ONLINE_DEV_LIMIT_SCALE says otherwise: local
 * end-to-end runs open many tabs from 127.0.0.1, and a lane running match after match met the production per-IP limits. */
export const DEV_LIMIT_SCALE = 20;

/** The rate limits times `scale` (local end-to-end runs: every tab comes from 127.0.0.1). */
export function scaledLimits(scale: number): ServerConfig['limits'] {
  const out = { ...DEFAULT_SERVER_CONFIG.limits };
  for (const k of Object.keys(out) as (keyof ServerConfig['limits'])[])
    out[k] = [out[k][0] * scale, out[k][1]];
  return out;
}

if (import.meta.url === `file://${process.argv[1]}`) {
  const port = Number(process.env.PORT ?? 8787);
  const scale = Number(process.env.ONLINE_DEV_LIMIT_SCALE ?? DEV_LIMIT_SCALE);
  const ctx = makeContext(scale > 1 ? { configOverrides: { limits: scaledLimits(scale) } } : {});
  void startDevServer(port, ctx).then(async ({ url, ctx }) => {
    console.log(`[online] dev server on ${url}  (store: ${ctx.store.kind})`);
    if (!invitesRequired(ctx.env)) {
      console.log('[online] invites are off (ONLINE_INVITES=off)');
      return;
    }
    if (ctx.store.kind !== 'memory') {
      console.log('[online] invites are on: make one with scripts/invites.mjs create');
      return;
    }
    // a local, throwaway store: printing this one local link is how a developer gets in
    const { code } = await createInvite(ctx, {
      label: 'local dev',
      code: process.env.ONLINE_DEV_INVITE || undefined,
    });
    // localhost, not 127.0.0.1: the cookie belongs to the host name, and the pages call the lobby as localhost
    console.log(`[online] local invite: ${url.replace('127.0.0.1', 'localhost')}/i/${code}`);
  });
}
