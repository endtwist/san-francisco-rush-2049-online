/**
 * Leaderboards: solo runs played in the browser, verified by replaying their input logs on the same game build
 * (run-verifier.ts), ranked per board (lib/leaderboards/boards.ts).
 *
 * Identity: no accounts. The browser keeps a random secret (32 bytes, base64url) and the player's name in its storage; the
 * player id is a hash of the secret, so only the holder of the secret posts as that player. A name is claimed by the first
 * player who uses it (`lbname:<NAME>`), and nobody else can post under it.
 *
 * Storage (Store, no TTL: Upstash Redis in production, the in-memory store locally):
 *   lb:<board>        sorted set: member the player id, score the player's best on the board (lower first; a stunt score is
 *                     negated), plus a fraction of the submission time so the earlier of two equal results ranks first
 *   lbent:<board>     hash: player id -> the entry (game value, run id, car, paint, build, time)
 *   lbplayer:<id>     the player's name;  lbname:<NAME>  the player id that holds the name
 *   lbrun:<runId>     a kept run: its setup, its input log (lib/leaderboards/input-log.ts), its result, its build. Only runs that
 *                     are some board's entry are kept; a run that an improvement replaced on every board is deleted.
 *
 * Builds: a run is played on one build (buildId), and its ghost replays alike on every build in validBuilds: that one, and each
 * later build whose re-validation (revalidate.ts) replayed its log to exactly the same end tick and result. An entry keeps its
 * place on the board on every build; the pages offer its ghost on the builds in its validBuilds only.
 */
import { createHash, timingSafeEqual } from 'node:crypto';
import {
  MAX_RUN_TICKS,
  allBoards,
  boardsOfRun,
  gameValue,
  parseBoardId,
  storedScore,
  type BoardInfo,
  type Direction,
  type RunResult,
  type RunSetup,
  CAR_COUNT,
  RACE_TRACKS,
  STUNT_ARENAS,
  DIRECTIONS,
} from '../leaderboards/boards.js';
import { InputLogError, decodeInputLog } from '../leaderboards/input-log.js';
import { isValidInput } from '../protocol/types.js';
import type { Ctx } from './context.js';
import { HttpError, bad, clientIp, conflict, notFound } from './http.js';
import { PLAYER_NAME_MAX, cleanName } from './names.js';
import { rateLimit } from './ratelimit.js';

const SECRET_RE = /^[A-Za-z0-9_-]{32,128}$/;
export const LB_PLAYER_RE = /^lp[0-9a-f]{20}$/;
const RUN_ID_RE = /^run[0-9a-f]{16}$/;
const BUILD_RE = /^[0-9a-f]{8,64}$/;
/** Board reads: at most this many rows. */
const MAX_LIMIT = 50;
/** Submission time as a fraction of a rank's score: seconds since 2026-01-01 over 1e9 (stays below 1 for 31 years). */
const TIE_EPOCH_S = 1767225600;

export interface BoardEntryRecord {
  value: number;
  runId: string;
  car: number;
  paint: number;
  /** The build that played the run. */
  buildId: string;
  /** The builds its ghost replays on alike (absent in records from before re-validation: [buildId]). */
  validBuilds?: string[];
  at: number;
}

export interface RunRecord {
  runId: string;
  playerId: string;
  setup: RunSetup;
  ticks: number;
  log: string;
  result: RunResult;
  buildId: string;
  validBuilds?: string[];
  at: number;
}

/** The builds a run's (or an entry's) ghost replays on. */
export function validBuildsOf(r: { buildId: string; validBuilds?: string[] }): string[] {
  return r.validBuilds && r.validBuilds.length > 0 ? r.validBuilds : [r.buildId];
}

export const key = {
  board: (id: string) => `lb:${id}`,
  entries: (id: string) => `lbent:${id}`,
  player: (id: string) => `lbplayer:${id}`,
  name: (name: string) => `lbname:${name}`,
  run: (id: string) => `lbrun:${id}`,
};

async function sha256Hex(text: string): Promise<string> {
  const d = await crypto.subtle.digest('SHA-256', new TextEncoder().encode(text));
  return Buffer.from(d).toString('hex');
}

/** The player id of a secret (throws 400 on a malformed secret). */
export async function playerIdOfSecret(secret: unknown): Promise<string> {
  if (typeof secret !== 'string' || !SECRET_RE.test(secret))
    throw bad('bad_secret', 'secret must be 32-128 base64url characters');
  return 'lp' + (await sha256Hex(`rush2049-leaderboards:${secret}`)).slice(0, 20);
}

function runId(): string {
  return 'run' + Buffer.from(crypto.getRandomValues(new Uint8Array(8))).toString('hex');
}

async function nameOf(ctx: Ctx, playerId: string): Promise<string | null> {
  const raw = await ctx.store.get(key.player(playerId));
  return raw ? (JSON.parse(raw) as { name: string }).name : null;
}

/** The player's name becomes `name`: claimed if free, kept if already theirs; 409 name_taken when another player holds it. */
export async function claimName(ctx: Ctx, playerId: string, rawName: unknown): Promise<string> {
  const name = cleanName(rawName, PLAYER_NAME_MAX);
  const current = await nameOf(ctx, playerId);
  if (current === name) return name;
  if (!(await ctx.store.setPermanent(key.name(name), playerId, { nx: true }))) {
    const holder = await ctx.store.get(key.name(name));
    if (holder !== playerId) throw conflict('name_taken', `the name ${name} belongs to another player`);
  }
  if (current && (await ctx.store.get(key.name(current))) === playerId)
    await ctx.store.del(key.name(current));
  await ctx.store.setPermanent(key.player(playerId), JSON.stringify({ name }));
  return name;
}

/** POST /api/leaderboards/player {secret, name}: claim or change the player's name. */
export async function setPlayer(ctx: Ctx, req: Request, body: Record<string, unknown>) {
  await rateLimit(ctx, 'mutate', clientIp(req));
  const playerId = await playerIdOfSecret(body.secret);
  const name = await claimName(ctx, playerId, body.name);
  return { playerId, name };
}

function intIn(v: unknown, lo: number, hi: number, what: string): number {
  if (typeof v !== 'number' || !Number.isInteger(v) || v < lo || v > hi)
    throw bad(`bad_${what}`, `${what} must be an integer ${lo}..${hi}`);
  return v;
}

function parseSetup(raw: unknown): RunSetup {
  if (typeof raw !== 'object' || raw === null) throw bad('bad_setup', 'setup must be an object');
  const r = raw as Record<string, unknown>;
  const mode = r.mode;
  if (mode !== 'race' && mode !== 'practice' && mode !== 'stunt')
    throw bad('bad_mode', 'mode must be race, practice or stunt');
  const direction = (r.direction ?? 'forward') as Direction;
  if (!DIRECTIONS.includes(direction))
    throw bad('bad_direction', 'direction must be forward, mirror or backward');
  if (mode === 'stunt' && direction !== 'forward')
    throw bad('bad_direction', 'a stunt arena has one direction');
  if (r.drones !== undefined && typeof r.drones !== 'boolean')
    throw bad('bad_drones', 'drones must be true or false');
  if (r.drones === false && mode !== 'race') throw bad('bad_drones', 'only a race has drones to leave out');
  return {
    mode: mode,
    track: intIn(r.track, 0, (mode === 'stunt' ? STUNT_ARENAS : RACE_TRACKS) - 1, 'track'),
    direction,
    car: intIn(r.car, 0, CAR_COUNT - 1, 'car'),
    paint: intIn(r.paint ?? -1, -1, 2, 'paint'),
    seed: intIn(r.seed, 0, 0xffffffff, 'seed'),
    // a TIME TRIAL race (the player's car alone) is replayed alone; the drones' race keeps the setup it always had
    ...(r.drones === false ? { drones: false } : {}),
  };
}

function parseClaim(raw: unknown): { timeMs: number; bestLapMs: number; stuntScore: number } {
  if (typeof raw !== 'object' || raw === null) throw bad('bad_claim', 'claim must be an object');
  const r = raw as Record<string, unknown>;
  return {
    timeMs: intIn(r.timeMs ?? -1, -1, 0x7fffffff, 'claim_time'),
    bestLapMs: intIn(r.bestLapMs ?? -1, -1, 0x7fffffff, 'claim_lap'),
    stuntScore: intIn(r.stuntScore ?? 0, -0x7fffffff, 0x7fffffff, 'claim_score'),
  };
}

/** Replays running now in this instance (each one costs seconds of CPU): submissions and re-validation share them. */
let replaysRunning = 0;

/** Take a replay slot, or answer 503 verifier_busy when this instance runs maxConcurrentReplays already. */
export function takeReplaySlot(ctx: Ctx): () => void {
  if (replaysRunning >= ctx.config.maxConcurrentReplays)
    throw new HttpError(503, 'verifier_busy', 'runs are being verified; retry shortly', {
      'retry-after': '5',
    });
  replaysRunning++;
  let released = false;
  return () => {
    if (!released) replaysRunning--;
    released = true;
  };
}

export interface SubmitResponse {
  accepted: true;
  playerId: string;
  name: string;
  runId: string | null;
  result: RunResult;
  boards: { board: string; value: number; rank: number | null; improved: boolean; best: number }[];
  replayMs: number;
}

/**
 * POST /api/leaderboards/submit {secret, name, buildId, setup, ticks, log, claim}: the run is replayed and posted when the
 * replay is over exactly at the log's last tick with exactly the claimed result.
 *   409 build_mismatch   the run was played on another build than the verifier's
 *   422 run_not_over     the log ends before the run does;  422 log_after_end  the log goes on after the run was over
 *   422 result_mismatch  the replay's result is not the claim (its values in `replayed`)
 *   400 not_ranked       a practice run (the game times no laps in practice)
 */
export async function submitRun(
  ctx: Ctx,
  req: Request,
  body: Record<string, unknown>,
): Promise<SubmitResponse> {
  await rateLimit(ctx, 'submit', clientIp(req));
  const verifier = ctx.verifier;
  if (!verifier)
    throw new HttpError(
      503,
      'verifier_not_configured',
      'this lobby verifies no runs (RUSH_MATCH_MODULE unset)',
    );
  const playerId = await playerIdOfSecret(body.secret);
  await rateLimit(ctx, 'submit', playerId);
  const setup = parseSetup(body.setup);
  if (setup.mode === 'practice')
    throw bad('not_ranked', 'practice runs have no time to rank (the game counts no laps in practice)');
  const claim = parseClaim(body.claim);
  if (typeof body.buildId !== 'string' || !BUILD_RE.test(body.buildId))
    throw bad('bad_build', 'buildId must be hex');
  const buildId = await verifier.buildId();
  if (body.buildId !== buildId)
    throw new HttpError(
      409,
      'build_mismatch',
      `the run was played on build ${body.buildId}; this lobby verifies build ${buildId}`,
      {},
      { buildId },
    );
  if (typeof body.log !== 'string' || body.log.length === 0)
    throw bad('bad_log', 'log must be the encoded input log');
  let pads: Uint32Array;
  try {
    pads = await decodeInputLog(body.log);
  } catch (e) {
    if (e instanceof InputLogError) throw bad('bad_log', e.message);
    throw e;
  }
  if (pads.length < 1 || pads.length > MAX_RUN_TICKS)
    throw bad('bad_log', `a run is 1..${MAX_RUN_TICKS} ticks`);
  if (body.ticks !== undefined && body.ticks !== pads.length)
    throw bad('bad_log', 'ticks does not match the log');
  for (let t = 0; t < pads.length; t++)
    if (!isValidInput(pads[t]) || pads[t] > 0xffffffff) throw bad('bad_log', `tick ${t}: not a pad`);
  const name = await claimName(ctx, playerId, body.name);

  const release = takeReplaySlot(ctx);
  let outcome;
  try {
    outcome = await verifier.replay(setup, pads);
  } finally {
    release();
  }
  const replayed: RunResult = {
    overTick: outcome.overTick,
    timeMs: outcome.timeMs,
    bestLapMs: outcome.bestLapMs,
    laps: outcome.laps,
    stuntScore: outcome.stuntScore,
  };
  if (outcome.overTick === null)
    throw new HttpError(422, 'run_not_over', 'the input log ends before the run is over', {}, { replayed });
  if (outcome.ticks !== pads.length)
    throw new HttpError(
      422,
      'log_after_end',
      `the run was over at tick ${outcome.overTick}; the log goes on`,
      {},
      { replayed },
    );
  const matches =
    setup.mode === 'race'
      ? claim.timeMs === outcome.timeMs && claim.bestLapMs === outcome.bestLapMs
      : claim.stuntScore === outcome.stuntScore;
  if (!matches)
    throw new HttpError(
      422,
      'result_mismatch',
      'the replay does not reach the claimed result',
      {},
      { replayed },
    );

  const at = ctx.now();
  const id = runId();
  const tie = Math.max(0, Math.min(0.999999, (at / 1000 - TIE_EPOCH_S) / 1e9));
  const posted: SubmitResponse['boards'] = [];
  const replaced = new Set<string>();
  for (const { board, value } of boardsOfRun(setup, replayed)) {
    const improved = await ctx.store.zaddLower(
      key.board(board.id),
      playerId,
      storedScore(board, value) + tie,
    );
    if (improved) {
      const [old] = await ctx.store.hmget(key.entries(board.id), [playerId]);
      if (old) replaced.add((JSON.parse(old) as BoardEntryRecord).runId);
      const entry: BoardEntryRecord = {
        value,
        runId: id,
        car: setup.car,
        paint: setup.paint,
        buildId,
        validBuilds: [buildId],
        at,
      };
      await ctx.store.hset(key.entries(board.id), playerId, JSON.stringify(entry));
    }
    const best = await ctx.store.zscore(key.board(board.id), playerId);
    posted.push({
      board: board.id,
      value,
      rank: await ctx.store.zrank(key.board(board.id), playerId),
      improved,
      best: best === null ? value : gameValue(board, Math.floor(best)), // the stored score less its tie fraction
    });
  }
  const kept = posted.some((p) => p.improved);
  if (kept) {
    const record: RunRecord = {
      runId: id,
      playerId,
      setup,
      ticks: pads.length,
      log: body.log,
      result: replayed,
      buildId,
      validBuilds: [buildId],
      at,
    };
    await ctx.store.setPermanent(key.run(id), JSON.stringify(record));
  }
  // a replaced run is dropped once no board of this run's family still names it as this player's entry
  for (const old of replaced) {
    const family = boardsOfRun(setup, { ...replayed, timeMs: 0, bestLapMs: 0 }).map((b) => b.board.id);
    const still = await Promise.all(
      family.map(async (b) => {
        const [e] = await ctx.store.hmget(key.entries(b), [playerId]);
        return e !== null && (JSON.parse(e) as BoardEntryRecord).runId === old;
      }),
    );
    if (!still.some(Boolean)) await ctx.store.del(key.run(old));
  }
  return {
    accepted: true,
    playerId,
    name,
    runId: kept ? id : null,
    result: replayed,
    boards: posted,
    replayMs: outcome.replayMs,
  };
}

export interface BoardRow {
  rank: number;
  playerId: string;
  name: string;
  value: number;
  runId: string;
  car: number;
  paint: number;
  buildId: string;
  /** The builds the entry's ghost replays on (re-validation, revalidate.ts). */
  validBuilds: string[];
  at: number;
}

async function rowsOf(
  ctx: Ctx,
  board: BoardInfo,
  members: { member: string; rank: number }[],
): Promise<BoardRow[]> {
  if (members.length === 0) return [];
  const ids = members.map((m) => m.member);
  const [entries, players] = await Promise.all([
    ctx.store.hmget(key.entries(board.id), ids),
    ctx.store.mget(ids.map(key.player)),
  ]);
  const rows: BoardRow[] = [];
  members.forEach((m, i) => {
    if (!entries[i]) return;
    const e = JSON.parse(entries[i]) as BoardEntryRecord;
    const name = players[i] ? (JSON.parse(players[i]) as { name: string }).name : '?';
    rows.push({ rank: m.rank, playerId: m.member, name, ...e, validBuilds: validBuildsOf(e) });
  });
  return rows;
}

/** GET /api/leaderboards/<board>?limit=&player=: the top rows, and the player's own row and rank. Ranks count from 1. */
export async function readBoard(ctx: Ctx, boardIdText: string, params: URLSearchParams) {
  const board = parseBoardId(boardIdText);
  if (!board) throw notFound('no_board', `no board ${boardIdText}`);
  const limit = Math.max(1, Math.min(MAX_LIMIT, Number(params.get('limit') ?? 10) || 10));
  const top = await ctx.store.zrangeAsc(key.board(board.id), 0, limit - 1);
  const entries = await rowsOf(
    ctx,
    board,
    top.map((t, i) => ({ member: t.member, rank: i + 1 })),
  );
  const player = params.get('player');
  let you: BoardRow | null = null;
  if (player && LB_PLAYER_RE.test(player)) {
    const rank = await ctx.store.zrank(key.board(board.id), player);
    if (rank !== null) [you] = await rowsOf(ctx, board, [{ member: player, rank: rank + 1 }]);
  }
  const total = await ctx.store.zcard(key.board(board.id));
  return { board, total, entries, you, buildId: ctx.verifier ? await ctx.verifier.buildId() : null };
}

/** GET /api/leaderboards: the boards and the build the lobby verifies. */
export async function listBoards(ctx: Ctx) {
  return { boards: allBoards(), buildId: ctx.verifier ? await ctx.verifier.buildId() : null };
}

/** GET /api/leaderboards/run/<runId>: a board entry's run, to race its ghost (its input log replayed in the page). */
export async function readRun(ctx: Ctx, id: string) {
  if (!RUN_ID_RE.test(id)) throw bad('bad_run', 'not a run id');
  const raw = await ctx.store.get(key.run(id));
  if (!raw) throw notFound('no_run', `no run ${id}`);
  const r = JSON.parse(raw) as RunRecord;
  return { run: { ...r, validBuilds: validBuildsOf(r), name: (await nameOf(ctx, r.playerId)) ?? '?' } };
}

/**
 * The boards' admin check (removePlayers): `authorization: Bearer <token>` with LEADERBOARD_ADMIN_TOKEN (the re-validation's token) or
 * ADMIN_TOKEN (the invites' admin, admin.ts). Both sides are hashed and compared with timingSafeEqual. No token configured: 503; another
 * token: 401.
 */
export function checkLeaderboardAdmin(ctx: Ctx, req: Request): void {
  const tokens = [ctx.env.LEADERBOARD_ADMIN_TOKEN, ctx.env.ADMIN_TOKEN].filter((t): t is string => !!t);
  if (tokens.length === 0)
    throw new HttpError(
      503,
      'admin_not_configured',
      'neither LEADERBOARD_ADMIN_TOKEN nor ADMIN_TOKEN is set',
    );
  const m = /^Bearer\s+(\S+)\s*$/i.exec(req.headers.get('authorization') ?? '');
  const given = createHash('sha256')
    .update(m ? m[1] : '')
    .digest();
  const ok = tokens.some((t) => timingSafeEqual(given, createHash('sha256').update(t).digest()));
  if (!m || !ok) throw new HttpError(401, 'unauthorized', 'the leaderboards admin needs the admin token');
}

/** At most this many players in one removal. */
const MAX_REMOVE = 200;

/**
 * POST /api/leaderboards/admin/remove {players?: [player id], names?: [NAME]} (admin only, checkLeaderboardAdmin: the router checks it):
 * the players' entries leave every board, their kept runs are deleted (so no ghost of theirs is offered any more), and their names are
 * freed. Test entries and the filler (dev/leaderboard-filler.ts) go this way. Returns what it removed.
 */
export async function removePlayers(ctx: Ctx, body: Record<string, unknown>) {
  const ids = new Set<string>();
  const players = body.players ?? [];
  const names = body.names ?? [];
  if (!Array.isArray(players) || !Array.isArray(names))
    throw bad('bad_remove', 'players and names must be arrays');
  if (players.length + names.length === 0 || players.length + names.length > MAX_REMOVE)
    throw bad('bad_remove', `name 1..${MAX_REMOVE} players`);
  for (const p of players) {
    if (typeof p !== 'string' || !LB_PLAYER_RE.test(p))
      throw bad('bad_player', 'not a leaderboard player id');
    ids.add(p);
  }
  for (const n of names) {
    const holder = await ctx.store.get(key.name(cleanName(n, PLAYER_NAME_MAX)));
    if (holder) ids.add(holder);
  }
  const removed: { playerId: string; name: string | null; entries: string[]; runs: string[] }[] = [];
  for (const playerId of ids) {
    const name = await nameOf(ctx, playerId);
    const entries: string[] = [];
    const runs = new Set<string>();
    for (const board of allBoards()) {
      const [e] = await ctx.store.hmget(key.entries(board.id), [playerId]);
      const ranked = (await ctx.store.zscore(key.board(board.id), playerId)) !== null;
      if (!e && !ranked) continue;
      if (e) runs.add((JSON.parse(e) as BoardEntryRecord).runId);
      await ctx.store.batch([{ op: 'zrem', key: key.board(board.id), member: playerId }]);
      await ctx.store.hdel(key.entries(board.id), [playerId]);
      entries.push(board.id);
    }
    for (const r of runs) await ctx.store.del(key.run(r));
    if (name && (await ctx.store.get(key.name(name))) === playerId) await ctx.store.del(key.name(name));
    await ctx.store.del(key.player(playerId));
    removed.push({ playerId, name, entries, runs: [...runs] });
  }
  return { removed };
}
