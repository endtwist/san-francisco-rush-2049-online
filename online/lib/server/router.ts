/**
 * One router for every endpoint. The Vercel functions in api/ and the local dev server both call handle();
 * vercel.json rewrites /api/rooms/:id/:action to /api/rooms?_id=:id&_action=:action, and handle() accepts
 * either form, so routing does not depend on how the platform passes the path.
 */
import { PROTOCOL_VERSION } from '../protocol/types.js';
import { defaultContext, type Ctx } from './context.js';
import {
  HttpError,
  MAX_SUBMISSION_BODY,
  bad,
  clientIp,
  errorResponse,
  json,
  notFound,
  readJson,
} from './http.js';
import { listBoards, readBoard, readRun, setPlayer, submitRun } from './leaderboards.js';
import { revalidateRequest } from './revalidate-api.js';
import { rateLimit } from './ratelimit.js';
import {
  createRoom,
  currentRoomOf,
  finishRace,
  getRoom,
  heartbeat,
  joinRoom,
  kick,
  leaveRoom,
  listRooms,
  memberView,
  parseListFilter,
  quickMatch,
  readRoom,
  resolveCode,
  setReady,
  startRace,
  transferHost,
  updateSettings,
  voteRematch,
  hostTermView,
  reportHostLost,
} from './rooms.js';
import { createSession, renameSession, requireSession, type Session } from './sessions.js';
import { pollSignals, sendSignal } from './signal.js';
import { mintTurn, turnConfigured } from './turn.js';

export const VERSION = '0.1.0';

function corsHeaders(ctx: Ctx, req: Request): Record<string, string> {
  const origin = req.headers.get('origin');
  const allowed = (ctx.env.ONLINE_ALLOWED_ORIGINS ?? '')
    .split(',')
    .map((s) => s.trim())
    .filter(Boolean);
  if (!origin || !allowed.includes(origin)) return {};
  return {
    'access-control-allow-origin': origin,
    'access-control-allow-methods': 'GET, POST, PUT, OPTIONS',
    'access-control-allow-headers': 'authorization, content-type',
    'access-control-max-age': '600',
    vary: 'origin',
  };
}

function segments(url: URL): string[] {
  const segs = url.pathname.split('/').filter(Boolean);
  if (segs[0] === 'api') segs.shift();
  // rewritten form: /api/rooms?_id=..&_action=..
  if (segs.length === 1 && segs[0] === 'rooms' && url.searchParams.has('_id')) {
    segs.push(url.searchParams.get('_id')!);
    if (url.searchParams.get('_action')) segs.push(url.searchParams.get('_action')!);
  }
  // rewritten form: /api/leaderboards?_a=..&_b=..
  if (segs.length === 1 && segs[0] === 'leaderboards' && url.searchParams.has('_a')) {
    segs.push(url.searchParams.get('_a')!);
    if (url.searchParams.get('_b')) segs.push(url.searchParams.get('_b')!);
  }
  return segs;
}

const room = (r: Parameters<typeof memberView>[0]) => ({ room: memberView(r) });

export async function handle(req: Request, ctx: Ctx = defaultContext()): Promise<Response> {
  const cors = corsHeaders(ctx, req);
  if (req.method === 'OPTIONS') return new Response(null, { status: 204, headers: cors });
  let res: Response;
  try {
    res = await route(req, ctx);
  } catch (e) {
    res = errorResponse(e);
  }
  for (const [k, v] of Object.entries(cors)) res.headers.set(k, v);
  return res;
}

async function route(req: Request, ctx: Ctx): Promise<Response> {
  const url = new URL(req.url);
  const segs = segments(url);
  const m = req.method;
  const [area, a, b] = segs;

  if (area === 'health' && m === 'GET') {
    return json({
      ok: await ctx.store.ping(),
      version: VERSION,
      protocolVersion: PROTOCOL_VERSION,
      store: ctx.store.kind,
      turnConfigured: turnConfigured(ctx.env),
      time: ctx.now(),
    });
  }

  await rateLimit(ctx, 'ip', clientIp(req));
  const auth = () => requireSession(ctx, req);
  const body = () => readJson(req);

  if (area === 'session' && a === undefined) {
    if (m === 'POST') return json(await createSession(ctx, req, await body()), 201);
    const s = await auth();
    if (m === 'GET')
      return json({ playerId: s.playerId, name: s.name, roomId: await currentRoomOf(ctx, s.playerId) });
    if (m === 'PUT') {
      const next = await renameSession(ctx, s, (await body()).name);
      const rid = await currentRoomOf(ctx, s.playerId);
      if (rid) await joinRoom(ctx, next, rid).catch(() => undefined); // refreshes the name shown in the lobby
      return json({ playerId: next.playerId, name: next.name });
    }
  }

  if (area === 'rooms') {
    if (a === undefined) {
      if (m === 'GET') {
        const rooms = await listRooms(ctx, parseListFilter(url.searchParams));
        // Browser lists are shared by everyone: let Vercel's CDN absorb refresh storms for a couple of seconds.
        return json({ rooms }, 200, {
          'cache-control': 'public, max-age=0, s-maxage=2, stale-while-revalidate=5',
        });
      }
      if (m === 'POST') return json(room(await createRoom(ctx, await auth(), await body())), 201);
    }
    if (a === 'join' && b === undefined && m === 'POST') {
      const s = await auth();
      const bd = await body();
      const id = await resolveCode(ctx, bd.code);
      return json(room(await joinRoom(ctx, s, id, { code: bd.code })));
    }
    if (a === 'quick' && b === undefined && m === 'POST') {
      const r = await quickMatch(ctx, await auth(), await body());
      return json({ ...room(r.room), created: r.created }, r.created ? 201 : 200);
    }
    if (a !== undefined) {
      if (b === undefined && m === 'GET') {
        const s: Session | null = req.headers.has('authorization') ? await auth() : null;
        return json(room(await readRoom(ctx, s, a, url.searchParams.get('code'))));
      }
      if (b === 'match' && m === 'GET') {
        const s = await auth();
        const r = await getRoom(ctx, a);
        if (!r.members.some((x) => x.playerId === s.playerId))
          throw new HttpError(403, 'not_member', 'you are not in this room');
        return json({ phase: r.phase, raceNo: r.raceNo, match: r.match, hostTerm: hostTermView(r) });
      }
      if (m === 'POST') {
        const s = await auth();
        switch (b) {
          case 'join':
            return json(room(await joinRoom(ctx, s, a, { code: (await body()).code })));
          case 'leave':
            return json(await leaveRoom(ctx, s, a));
          case 'ready':
            return json(room(await setReady(ctx, s, a, await body())));
          case 'settings':
            return json(room(await updateSettings(ctx, s, a, await body())));
          case 'kick':
            return json(room(await kick(ctx, s, a, await body())));
          case 'host':
            return json(room(await transferHost(ctx, s, a, await body())));
          case 'start':
            return json(room(await startRace(ctx, s, a)));
          case 'finish':
            return json(room(await finishRace(ctx, s, a, await body())));
          case 'rematch':
            return json(room(await voteRematch(ctx, s, a)));
          case 'heartbeat':
            return json(await heartbeat(ctx, s, a));
          case 'host-lost':
            return json(await reportHostLost(ctx, s, a, await body()));
        }
      }
    }
  }

  if (area === 'signal' && a === undefined) {
    const s = await auth();
    if (m === 'POST') return json(await sendSignal(ctx, s, await body()), 201);
    if (m === 'GET') {
      const roomId = url.searchParams.get('roomId');
      if (!roomId) throw bad('bad_signal', 'roomId required');
      const wait = Number(url.searchParams.get('wait') ?? '0');
      return json(await pollSignals(ctx, s, roomId, Number.isFinite(wait) ? wait : 0));
    }
  }

  if (area === 'leaderboards') {
    if (a === undefined && m === 'GET') return json(await listBoards(ctx));
    if (a === 'player' && b === undefined && m === 'POST')
      return json(await setPlayer(ctx, req, await body()));
    if (a === 'submit' && b === undefined && m === 'POST')
      return json(await submitRun(ctx, req, await readJson(req, MAX_SUBMISSION_BODY)), 201);
    if (a === 'run' && b !== undefined && m === 'GET') return json(await readRun(ctx, b));
    if (a === 'revalidate' && b === undefined && (m === 'POST' || m === 'GET'))
      return json(await revalidateRequest(ctx, req, m === 'POST' ? await body() : {}));
    if (a !== undefined && b === undefined && m === 'GET')
      return json(await readBoard(ctx, a, url.searchParams), 200, {
        'cache-control': 'public, max-age=0, s-maxage=2, stale-while-revalidate=5',
      });
  }

  if (area === 'turn' && a === undefined && m === 'POST') {
    return json(await mintTurn(ctx, await auth()));
  }

  throw notFound('no_route', `${m} ${url.pathname} is not an endpoint`);
}
