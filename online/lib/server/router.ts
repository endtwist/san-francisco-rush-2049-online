/**
 * One router for every endpoint. The Vercel functions in api/ and the local dev server both call handle();
 * vercel.json rewrites /api/rooms/:id/:action to /api/rooms?_id=:id&_action=:action, and handle() accepts
 * either form, so routing does not depend on how the platform passes the path.
 */
import { PROTOCOL_HEADER, PROTOCOL_VERSION } from '../protocol/types.js';
import { handleAdmin, isAdminPath } from './admin.js';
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
  unauthorized,
} from './http.js';
import {
  createRoomInvite,
  inviteSessionOf,
  invitesRequired,
  codeFromUrl,
  redeemByLink,
  redeemInvite,
  requireInvite,
} from './invites.js';
import {
  checkLeaderboardAdmin,
  listBoards,
  readBoard,
  readRun,
  removePlayers,
  setPlayer,
  submitRun,
} from './leaderboards.js';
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
import { createSession, renameSession, requireSession, sessionOfToken, type Session } from './sessions.js';
import { pollSignals, sendSignal } from './signal.js';
import { mintTurn, turnConfigured } from './turn.js';
import { MAX_NETSTATS_BODY, submitNetStats } from './netstats.js';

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
    'access-control-allow-headers': `authorization, content-type, ${PROTOCOL_HEADER}`,
    'access-control-allow-credentials': 'true', // the invite session cookie (invites.ts)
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
  // the admin (admin.ts) answers on its own: no CORS headers, ever
  if (isAdminPath(new URL(req.url))) return handleAdmin(req, ctx);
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

/** 426 outdated_client: the page plays another protocol version than this lobby's peers (the beacon's leave, which carries no
 *  headers, is let through: it only frees the seat). */
function checkProtocol(req: Request) {
  const v = Number(req.headers.get(PROTOCOL_HEADER) ?? '1');
  if (v === PROTOCOL_VERSION) return;
  if (
    req.method === 'POST' &&
    !req.headers.has('authorization') &&
    new URL(req.url).pathname.endsWith('/leave')
  )
    return;
  throw new HttpError(
    426,
    'outdated_client',
    `this page plays protocol ${v}, the lobby ${PROTOCOL_VERSION}: reload the page`,
  );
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
      // online play is public (owner decision 2026-12-05): no invite needed (invitesRequired is true only with ONLINE_INVITES=on)
      onlinePublic: !invitesRequired(ctx.env),
      invitesRequired: invitesRequired(ctx.env),
      time: ctx.now(),
    });
  }

  await rateLimit(ctx, 'ip', clientIp(req));
  const auth = () => requireSession(ctx, req);
  const body = () => readJson(req);
  /** The lobby's anonymous reads: a bearer session (made under an invite) or the invite cookie. */
  const invited = async () => {
    if (req.headers.has('authorization')) await auth();
    else await requireInvite(ctx, req);
  };

  // invite links (invites.ts): /i/<code> and /api/invite?code=<code> redeem and redirect; POST /api/invite {code} redeems for
  // the page's script (?invite= / #invite= links); GET /api/invite says whether this browser holds an invite
  if (area === 'i' && a !== undefined && b === undefined && m === 'GET') return redeemByLink(ctx, req, a);
  if (area === 'invite' && a === undefined) {
    const code = codeFromUrl(url, undefined);
    if (m === 'GET' && code !== null) return redeemByLink(ctx, req, code);
    if (m === 'GET')
      return json({ required: invitesRequired(ctx.env), invited: !!(await inviteSessionOf(ctx, req)) });
    if (m === 'POST') {
      const { setCookie } = await redeemInvite(ctx, req, (await body()).code);
      return json({ invited: true }, 200, { 'set-cookie': setCookie, 'referrer-policy': 'no-referrer' });
    }
  }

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

  // the rooms and the signalling are for a page that plays this protocol: a page of another build (an old tab after a deploy) is told
  // to reload before it joins a race it could not play (its peers would drop every datagram of it)
  if (area === 'rooms' || area === 'signal') checkProtocol(req);

  if (area === 'rooms') {
    if (a === undefined) {
      if (m === 'GET') {
        await invited();
        const rooms = await listRooms(ctx, parseListFilter(url.searchParams));
        // Browser lists are shared by everyone: without invites, let Vercel's CDN absorb refresh storms for a couple of seconds.
        // With invites the list is only for invited browsers, so no shared cache may keep it (the per-instance cache still does).
        return json({ rooms }, 200, {
          'cache-control': invitesRequired(ctx.env)
            ? 'private, no-store'
            : 'public, max-age=0, s-maxage=2, stale-while-revalidate=5',
        });
      }
      if (m === 'POST')
        return json(room(await createRoom(ctx, await auth(), await body(), clientIp(req))), 201);
    }
    if (a === 'join' && b === undefined && m === 'POST') {
      const s = await auth();
      const bd = await body();
      const id = await resolveCode(ctx, bd.code);
      return json(room(await joinRoom(ctx, s, id, { code: bd.code })));
    }
    if (a === 'quick' && b === undefined && m === 'POST') {
      const r = await quickMatch(ctx, await auth(), await body(), clientIp(req));
      return json({ ...room(r.room), created: r.created }, r.created ? 201 : 200);
    }
    if (a !== undefined) {
      if (b === undefined && m === 'GET') {
        let s: Session | null = null;
        if (req.headers.has('authorization')) s = await auth();
        else await requireInvite(ctx, req);
        return json(room(await readRoom(ctx, s, a, url.searchParams.get('code'))));
      }
      if (b === 'invite' && m === 'POST') {
        // a member's link for a friend (the page's "Copy invite"): a room invite under the member's own invite, or none when the lobby
        // needs no invites; the page puts it and the room code in the link
        const s = await auth();
        await rateLimit(ctx, 'mutate', s.playerId);
        const r = await getRoom(ctx, a);
        if (!r.members.some((x) => x.playerId === s.playerId))
          throw new HttpError(403, 'not_member', 'you are not in this room');
        if (!invitesRequired(ctx.env)) return json({ roomCode: r.code, invite: null });
        if (!s.inviteId) throw new HttpError(403, 'invite_required', 'your session has no invite to share');
        return json({ roomCode: r.code, invite: (await createRoomInvite(ctx, s.inviteId, r.code)).code });
      }
      if (b === 'match' && m === 'GET') {
        const s = await auth();
        const r = await getRoom(ctx, a);
        if (!r.members.some((x) => x.playerId === s.playerId))
          throw new HttpError(403, 'not_member', 'you are not in this room');
        return json({ phase: r.phase, raceNo: r.raceNo, match: r.match, hostTerm: hostTermView(r) });
      }
      if (m === 'POST' && b === 'leave' && !req.headers.has('authorization')) {
        // a closing page's beacon (navigator.sendBeacon sends no headers): the session token is in the body
        const token = (await body()).token;
        if (typeof token !== 'string' || !/^[A-Za-z0-9_-]{20,128}$/.test(token)) throw unauthorized();
        return json(await leaveRoom(ctx, await sessionOfToken(ctx, token), a));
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
    // the boards are open to everyone, invite or not (TIME TRIAL posting, owner decision 2026-12-05): reads, the ghosts' runs, and
    // the writes (a name, a run), which are rate limited per IP and per player and verified by a replay (leaderboards.ts)
    if (a === 'player' && b === undefined && m === 'POST')
      return json(await setPlayer(ctx, req, await body()));
    if (a === 'submit' && b === undefined && m === 'POST')
      return json(await submitRun(ctx, req, await readJson(req, MAX_SUBMISSION_BODY)), 201);
    if (a === 'run' && b !== undefined && m === 'GET') return json(await readRun(ctx, b));
    // the boards' admin (LEADERBOARD_ADMIN_TOKEN or ADMIN_TOKEN): remove players' entries, runs and names (test entries, dev/leaderboard-filler.ts)
    if (a === 'admin' && b === 'remove' && m === 'POST') {
      await rateLimit(ctx, 'revalidate', clientIp(req));
      checkLeaderboardAdmin(ctx, req);
      return json(await removePlayers(ctx, await body()), 200, { 'cache-control': 'no-store' });
    }
    if (a === 'revalidate' && b === undefined && (m === 'POST' || m === 'GET'))
      return json(await revalidateRequest(ctx, req, m === 'POST' ? await body() : {}));
    if (a !== undefined && b === undefined && m === 'GET')
      return json(await readBoard(ctx, a, url.searchParams), 200, {
        'cache-control': 'public, max-age=0, s-maxage=2, stale-while-revalidate=5',
      });
  }

  // a player's measured record of a race (netstats.ts), once at its end
  if (area === 'netstats' && a === undefined && m === 'POST') {
    return json(await submitNetStats(ctx, await auth(), await readJson(req, MAX_NETSTATS_BODY)), 201);
  }

  if (area === 'turn' && a === undefined && m === 'POST') {
    return json(await mintTurn(ctx, await auth(), clientIp(req)));
  }

  throw notFound('no_route', `${m} ${url.pathname} is not an endpoint`);
}
