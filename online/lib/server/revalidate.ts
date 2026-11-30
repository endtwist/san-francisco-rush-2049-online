/**
 * Ghost carry-over across builds: the re-validation of the kept runs on a new build (online/README.md "Leaderboards", "Builds").
 *
 * A ghost replays only on a build whose game turns its input log into the same run. After a deploy, the new build's verifier
 * (run-verifier.ts: the new match module) replays every kept run's log from the board's direct start. A run whose replay is over
 * at the same end tick with the same result (race time and best lap, or stunt score) is valid on the new build: the build joins
 * the run's validBuilds and those of every board entry naming it, so its ghost stays available there. A run that does not
 * reproduce keeps its entries and their values on the boards, but its ghost is not offered on the new build; it is reported.
 *
 * The job is a series of steps (POST /api/leaderboards/revalidate, dev/revalidate-ghosts.ts drives them): each replays at most
 * `maxRuns` runs within a time budget, so it fits a function's limit, and records every outcome under lbreval:<build> (a hash,
 * run id -> outcome). A step skips the runs already recorded or already valid for the build, so the job is idempotent, and
 * stopping it anywhere loses nothing: the next step resumes with the runs left. Replays share the instance's replay slots with
 * submissions (leaderboards.ts takeReplaySlot).
 */
import { allBoards, type RunResult } from '../leaderboards/boards.js';
import { decodeInputLog } from '../leaderboards/input-log.js';
import type { Ctx } from './context.js';
import { HttpError } from './http.js';
import { key, takeReplaySlot, validBuildsOf, type BoardEntryRecord, type RunRecord } from './leaderboards.js';

/** The outcome of one run's re-validation on a build (lbreval:<build>). */
export interface RevalidationOutcome {
  ok: boolean;
  /** Why it does not carry over: result_mismatch, end_mismatch, bad_log, missing. */
  reason?: string;
  /** The replay's values on the new build. */
  replayed?: RunResult & { ticks: number };
  at: number;
}

export interface FlaggedRun {
  runId: string;
  boards: string[];
  reason: string;
  stored: RunResult & { ticks: number };
  replayed: (RunResult & { ticks: number }) | null;
}

export interface RevalidationReport {
  buildId: string;
  /** The kept runs (the boards' entries). */
  runs: number;
  /** Runs whose outcome on this build is known (valid before the job, carried over, or flagged). */
  checked: number;
  /** Valid on this build: their ghosts are offered on it. */
  valid: number;
  /** Replayed alike in this job (a subset of valid). */
  carried: number;
  flagged: FlaggedRun[];
  remaining: number;
  done: boolean;
  /** Runs replayed by this step, and its time. */
  replayedNow: number;
  stepMs: number;
}

const jobKey = (buildId: string) => `lbreval:${buildId}`;

/** Every kept run with the board entries naming it. */
async function keptRuns(ctx: Ctx): Promise<Map<string, { board: string; playerId: string }[]>> {
  const runs = new Map<string, { board: string; playerId: string }[]>();
  for (const board of allBoards()) {
    const n = await ctx.store.zcard(key.board(board.id));
    if (n === 0) continue;
    const members = await ctx.store.zrangeAsc(key.board(board.id), 0, n - 1);
    const ids = members.map((m) => m.member);
    const entries = await ctx.store.hmget(key.entries(board.id), ids);
    entries.forEach((raw, i) => {
      if (!raw) return;
      const e = JSON.parse(raw) as BoardEntryRecord;
      const list = runs.get(e.runId) ?? [];
      list.push({ board: board.id, playerId: ids[i] });
      runs.set(e.runId, list);
    });
  }
  return runs;
}

function resultEqual(mode: string, a: RunResult, b: RunResult): boolean {
  return mode === 'stunt'
    ? a.stuntScore === b.stuntScore
    : a.timeMs === b.timeMs && a.bestLapMs === b.bestLapMs;
}

/** Replay one run on the verifier's build; its outcome. */
async function replayRun(ctx: Ctx, run: RunRecord): Promise<RevalidationOutcome> {
  const at = ctx.now();
  let pads: Uint32Array;
  try {
    pads = await decodeInputLog(run.log);
  } catch {
    return { ok: false, reason: 'bad_log', at };
  }
  const release = takeReplaySlot(ctx);
  let outcome;
  try {
    outcome = await ctx.verifier!.replay(run.setup, pads);
  } finally {
    release();
  }
  const replayed = {
    overTick: outcome.overTick,
    timeMs: outcome.timeMs,
    bestLapMs: outcome.bestLapMs,
    laps: outcome.laps,
    stuntScore: outcome.stuntScore,
    ticks: outcome.ticks,
  };
  if (outcome.overTick !== run.result.overTick || outcome.ticks !== run.ticks)
    return { ok: false, reason: 'end_mismatch', replayed, at };
  if (!resultEqual(run.setup.mode, outcome, run.result))
    return { ok: false, reason: 'result_mismatch', replayed, at };
  return { ok: true, replayed, at };
}

/** The build joins the run's validBuilds and those of every entry naming it. */
async function markValid(
  ctx: Ctx,
  run: RunRecord,
  entries: { board: string; playerId: string }[],
  buildId: string,
): Promise<void> {
  const builds = validBuildsOf(run);
  if (!builds.includes(buildId))
    await ctx.store.setPermanent(
      key.run(run.runId),
      JSON.stringify({ ...run, validBuilds: [...builds, buildId] }),
    );
  for (const { board, playerId } of entries) {
    const [raw] = await ctx.store.hmget(key.entries(board), [playerId]);
    if (!raw) continue;
    const e = JSON.parse(raw) as BoardEntryRecord;
    if (e.runId !== run.runId) continue; // replaced by a newer run meanwhile
    const eb = validBuildsOf(e);
    if (!eb.includes(buildId))
      await ctx.store.hset(
        key.entries(board),
        playerId,
        JSON.stringify({ ...e, validBuilds: [...eb, buildId] }),
      );
  }
}

export interface RevalidateOptions {
  /** Runs replayed at most by this step (0: none, a report only). */
  maxRuns: number;
  /** Stop replaying once this much time has passed in the step (the next run is left for the next step). */
  budgetMs: number;
}

/** One step of the re-validation on the verifier's build: replay up to maxRuns unchecked runs, then report. */
export async function revalidateStep(ctx: Ctx, opts: RevalidateOptions): Promise<RevalidationReport> {
  if (!ctx.verifier)
    throw new HttpError(
      503,
      'verifier_not_configured',
      'this lobby has no match module (RUSH_MATCH_MODULE unset)',
    );
  const t0 = Date.now();
  const buildId = await ctx.verifier.buildId();
  const runs = await keptRuns(ctx);
  const ids = [...runs.keys()].sort();
  const recorded = ids.length ? await ctx.store.hmget(jobKey(buildId), ids) : [];
  const outcomes = new Map<string, RevalidationOutcome>();
  ids.forEach((id, i) => {
    if (recorded[i]) outcomes.set(id, JSON.parse(recorded[i]) as RevalidationOutcome);
  });
  const records = new Map<string, RunRecord | null>();
  const record = async (id: string) => {
    if (!records.has(id)) {
      const raw = await ctx.store.get(key.run(id));
      records.set(id, raw ? (JSON.parse(raw) as RunRecord) : null);
    }
    return records.get(id)!;
  };

  let replayedNow = 0;
  for (const id of ids) {
    if (outcomes.has(id)) continue;
    const run = await record(id);
    if (run && validBuildsOf(run).includes(buildId)) continue; // played on this build, or carried over before
    if (replayedNow >= opts.maxRuns || Date.now() - t0 > opts.budgetMs) break;
    const outcome: RevalidationOutcome = run
      ? await replayRun(ctx, run)
      : { ok: false, reason: 'missing', at: ctx.now() };
    replayedNow++;
    if (outcome.ok && run) await markValid(ctx, run, runs.get(id)!, buildId);
    await ctx.store.hset(jobKey(buildId), id, JSON.stringify(outcome));
    outcomes.set(id, outcome);
  }

  let valid = 0;
  let carried = 0;
  let remaining = 0;
  const flagged: FlaggedRun[] = [];
  for (const id of ids) {
    const o = outcomes.get(id);
    const run = await record(id);
    if (o?.ok) {
      valid++;
      carried++;
    } else if (o) {
      flagged.push({
        runId: id,
        boards: runs.get(id)!.map((e) => e.board),
        reason: o.reason ?? 'unknown',
        stored: run
          ? { ...run.result, ticks: run.ticks }
          : { overTick: null, timeMs: -1, bestLapMs: -1, laps: 0, stuntScore: 0, ticks: 0 },
        replayed: o.replayed ?? null,
      });
    } else if (run && validBuildsOf(run).includes(buildId)) valid++;
    else remaining++;
  }
  return {
    buildId,
    runs: ids.length,
    checked: ids.length - remaining,
    valid,
    carried,
    flagged,
    remaining,
    done: remaining === 0,
    replayedNow,
    stepMs: Date.now() - t0,
  };
}
