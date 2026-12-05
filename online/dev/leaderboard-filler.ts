/**
 * online/dev/leaderboard-filler.ts -- the leaderboards' filler entries: real runs, recorded, seeded and removed again.
 *
 * Every filler entry is a run the game played: the match module (web/build.sh match, the verifier's own build) drives a solo run from
 * the board's direct start with the drone pilot's steering (gcb_autopilot_stick_car) and the gas held, varied per run (the car, the
 * steering gain, short lifts off the gas, TIME TRIAL or a race with the drones), and the pads are the run's input log. A seeded entry is
 * posted through POST /api/leaderboards/submit like any player's run: the lobby replays it, so its replay, its ghost and RACE GHOST work
 * as for every other entry.
 *
 *   npx tsx dev/leaderboard-filler.ts reference --module M --out DIR [--families F,...]
 *       the drones' lap ticks on each race track and direction (the player's car parked on the grid): DIR/ai.json
 *   npx tsx dev/leaderboard-filler.ts generate --module M --out DIR [--families F,...]
 *       the candidate runs of each board family (race-t1.forward ... race-t6.backward, stunt-a1 ... stunt-a4): DIR/cand.<family>.json,
 *       each run replayed again by the verifier's code (WasmRunVerifier) before it is kept
 *   npx tsx dev/leaderboard-filler.ts pick --cands DIR --plan PLAN.json [--per 7]
 *       picks the filler from the candidates (the plan: setups, logs, results, names) and prints it next to the references
 *   npx tsx dev/leaderboard-filler.ts seed --lobby URL --plan PLAN.json --secrets FILE [--manifest MANIFEST.json]
 *       posts every planned run (FILE keeps each filler player's secret, outside the repository; re-running posts only what is missing)
 *   npx tsx dev/leaderboard-filler.ts remove --lobby URL (--manifest MANIFEST.json | --names A,B | --players lp..,lp..)
 *       removes those players' entries, runs and names (POST /api/leaderboards/admin/remove, with LEADERBOARD_ADMIN_TOKEN or ADMIN_TOKEN in the env)
 *
 * The module path defaults to web/build/rush2049_match.mjs; the resources to Rush2049-Mac/Resources (run from online/).
 */
import { spawn } from 'node:child_process';
import { mkdirSync, readFileSync, writeFileSync, existsSync } from 'node:fs';
import path from 'node:path';
import { pathToFileURL } from 'node:url';
import {
  formatValue,
  boardInfo,
  type Direction,
  type RunResult,
  type RunSetup,
  DIRECTIONS,
} from '../lib/leaderboards/boards.js';
import { encodeInputLog, decodeInputLog } from '../lib/leaderboards/input-log.js';
import { SoloRun, type SoloModuleExports } from '../lib/leaderboards/solo-run.js';
import { packInput } from '../lib/protocol/types.js';
import { WasmRunVerifier } from '../lib/server/run-verifier.js';

const args = process.argv.slice(2);
const cmd = args[0];
const opt = (name: string, fallback?: string): string | undefined => {
  const i = args.indexOf(`--${name}`);
  return i >= 0 ? args[i + 1] : fallback;
};
const MODULE = path.resolve(opt('module', '../web/build/rush2049_match.mjs')!);
const RES = path.resolve(opt('resources', '../Rush2049-Mac/Resources')!);

type Module = SoloModuleExports & {
  _gcb_web_autopilot_stick(port: number): number;
  _gcb_web_set_view_car(car: number): void;
  _gcb_web_spectate_info(out: number): void;
};

/** A board family: one race track and direction (its race time and best lap boards), or one stunt arena. */
interface Family {
  id: string;
  mode: 'race' | 'stunt';
  track: number;
  direction: Direction;
}

function allFamilies(): Family[] {
  const out: Family[] = [];
  for (let t = 0; t < 6; t++)
    for (const d of DIRECTIONS) out.push({ id: `race-t${t + 1}.${d}`, mode: 'race', track: t, direction: d });
  for (let a = 0; a < 4; a++)
    out.push({ id: `stunt-a${a + 1}`, mode: 'stunt', track: a, direction: 'forward' });
  return out;
}

function familiesOpt(): Family[] {
  const want = opt('families');
  const all = allFamilies();
  return want ? all.filter((f) => want.split(',').includes(f.id)) : all;
}

let factory: ((o: Record<string, unknown>) => Promise<Module>) | null = null;
async function newModule(): Promise<Module> {
  factory ??= ((await import(pathToFileURL(MODULE).href)) as { default: typeof factory }).default;
  return factory!({ print: () => {}, printErr: () => {} });
}

/** How a candidate run is driven. */
interface Driver {
  /** Steering: the drone pilot's stick times this. */
  gain: number;
  /** Every `liftEvery` ticks the gas is released for `liftFor` ticks (0: never). */
  liftEvery: number;
  liftFor: number;
  /** Ticks the car waits on the grid before it drives. */
  holdTicks: number;
}

const STICK = 80;
const A = 0x8000;

/** Drive one run; the pads and the game's result, or null when the run is not over within the verifier's limit. */
async function drive(setup: RunSetup, d: Driver): Promise<{ pads: number[]; result: RunResult } | null> {
  const m = await newModule();
  const run = new SoloRun(m, setup, { resources: RES, frameRecording: false });
  const sign = setup.direction === 'mirror' ? -1 : 1;
  const pads: number[] = [];
  for (let n = 0; n < 15 * 60 * 60; n++) {
    let pad = 0;
    if (n >= d.holdTicks) {
      const s = Math.round(Math.max(-STICK, Math.min(STICK, sign * m._gcb_web_autopilot_stick(0) * d.gain)));
      const lifted = d.liftEvery > 0 && (n - d.holdTicks) % d.liftEvery < d.liftFor;
      pad = packInput(lifted ? 0 : A, s, 0);
    }
    pads.push(pad);
    if (run.advance(pad)) return { pads, result: run.result() };
  }
  return null;
}

/** A small deterministic generator (mulberry32). */
function rng(seed: number) {
  let a = seed >>> 0;
  return () => {
    a = (a + 0x6d2b79f5) >>> 0;
    let t = a;
    t = Math.imul(t ^ (t >>> 15), t | 1);
    t ^= t + Math.imul(t ^ (t >>> 7), t | 61);
    return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
  };
}

function hashText(s: string): number {
  let h = 2166136261;
  for (const c of s) h = Math.imul(h ^ c.charCodeAt(0), 16777619);
  return h >>> 0;
}

export interface Candidate {
  family: string;
  setup: RunSetup;
  driver: Driver;
  ticks: number;
  log: string;
  result: RunResult;
}

/** The candidates of a family: every car with the plain pilot, then varied drivers on random cars. */
function candidateSpecs(f: Family): { setup: RunSetup; driver: Driver }[] {
  const r = rng(hashText(f.id));
  const specs: { setup: RunSetup; driver: Driver }[] = [];
  const base = (car: number, i: number): RunSetup => ({
    mode: f.mode,
    track: f.track,
    direction: f.direction,
    car,
    paint: Math.floor(r() * 4) - 1,
    seed: Math.floor(r() * 0xffffffff),
    // a race track's runs: half TIME TRIAL (the car alone), half a race with the drones (RACE GHOST's setup)
    ...(f.mode === 'race' && i % 2 === 0 ? { drones: false } : {}),
  });
  for (let car = 0; car < 13; car++)
    specs.push({ setup: base(car, car), driver: { gain: 1, liftEvery: 0, liftFor: 0, holdTicks: 0 } });
  for (let i = 0; i < 12; i++) {
    const car = Math.floor(r() * 13);
    specs.push({
      setup: base(car, i + 1),
      driver: {
        gain: [0.85, 1, 1.15, 1.3][Math.floor(r() * 4)],
        liftEvery: [0, 180, 240, 300][Math.floor(r() * 4)],
        liftFor: [6, 10, 14][Math.floor(r() * 3)],
        holdTicks: [0, 0, 30, 60][Math.floor(r() * 4)],
      },
    });
  }
  return specs;
}

/**
 * More candidates for a family (generate --extra N, added to its file): the drone pilot with longer and more frequent lifts off the gas
 * and a wider steering gain, so the field also has the runs of a driver a little off the pace (the plain pilot's runs bunch up on some
 * tracks). A stunt arena's extras vary the car and the steering only.
 */
function extraSpecs(f: Family, n: number): { setup: RunSetup; driver: Driver }[] {
  const r = rng(hashText(`${f.id}:extra`));
  const out: { setup: RunSetup; driver: Driver }[] = [];
  for (let i = 0; i < n; i++) {
    const car = Math.floor(r() * 13);
    out.push({
      setup: {
        mode: f.mode,
        track: f.track,
        direction: f.direction,
        car,
        paint: Math.floor(r() * 4) - 1,
        seed: Math.floor(r() * 0xffffffff),
        ...(f.mode === 'race' && i % 2 === 0 ? { drones: false } : {}),
      },
      driver:
        f.mode === 'race'
          ? {
              gain: [0.8, 0.9, 1, 1.1, 1.2][Math.floor(r() * 5)],
              liftEvery: [90, 120, 150, 180][Math.floor(r() * 4)],
              liftFor: [12, 18, 24, 30][Math.floor(r() * 4)],
              holdTicks: [0, 30, 60, 120][Math.floor(r() * 4)],
            }
          : {
              gain: [0.7, 0.8, 0.85, 0.9, 1, 1.1, 1.2][Math.floor(r() * 7)],
              liftEvery: [0, 0, 240, 300][Math.floor(r() * 4)],
              liftFor: [6, 10][Math.floor(r() * 2)],
              holdTicks: [0, 30, 60][Math.floor(r() * 3)],
            },
    });
  }
  return out;
}

async function generateFamily(f: Family, outDir: string) {
  const file = path.join(outDir, `cand.${f.id}.json`);
  const verifier = new WasmRunVerifier(MODULE, RES);
  const extra = Number(opt('extra', '0'));
  const kept: Candidate[] =
    extra > 0 && existsSync(file) ? (JSON.parse(readFileSync(file, 'utf8')) as Candidate[]) : [];
  for (const { setup, driver } of extra > 0 ? extraSpecs(f, extra) : candidateSpecs(f)) {
    const t0 = Date.now();
    const d = await drive(setup, driver);
    if (!d) {
      console.log(`${f.id} car ${setup.car}: not over`);
      continue;
    }
    if (f.mode === 'race' && (d.result.timeMs < 0 || d.result.bestLapMs < 0)) continue;
    // the verifier's replay must reach the same end tick and result (what the lobby checks)
    const log = await encodeInputLog(d.pads);
    const pads = await decodeInputLog(log);
    const o = await verifier.replay(setup, pads);
    const same =
      o.ticks === pads.length &&
      o.overTick !== null &&
      o.timeMs === d.result.timeMs &&
      o.bestLapMs === d.result.bestLapMs &&
      o.stuntScore === d.result.stuntScore;
    if (!same) {
      console.log(
        `${f.id} car ${setup.car}: the replay differs: ${JSON.stringify(o)} vs ${JSON.stringify(d.result)}`,
      );
      continue;
    }
    kept.push({ family: f.id, setup, driver, ticks: pads.length, log, result: d.result });
    console.log(
      `${f.id} car ${setup.car} ${JSON.stringify(driver)} drones=${setup.drones !== false}: ` +
        `${f.mode === 'race' ? `${d.result.timeMs} lap ${d.result.bestLapMs}` : `score ${d.result.stuntScore}`} (${Date.now() - t0} ms)`,
    );
  }
  writeFileSync(file, JSON.stringify(kept));
}

/** The drones' lap ticks with the player's car parked: their race time is estimated as lap 3's start plus lap 2's length. */
async function referenceFamily(f: Family) {
  const m = await newModule();
  const run = new SoloRun(
    m,
    { mode: 'race', track: f.track, direction: f.direction, car: 2, paint: -1, seed: 0x2049 },
    {
      resources: RES,
      frameRecording: false,
    },
  );
  const info = m._malloc(64);
  const lapStart: number[][] = [[], [], [], [], [], []];
  const last = [0, 0, 0, 0, 0, 0];
  for (let n = 0; n < 30000; n++) {
    run.advance(0);
    if (n % 2 !== 0) continue;
    for (let c = 1; c < 6; c++) {
      m._gcb_web_set_view_car(c);
      m._gcb_web_spectate_info(info);
      const lap = new Int32Array(m.memory.buffer, info, 6)[3];
      if (lap !== last[c]) {
        lapStart[c][lap] = n;
        last[c] = lap;
      }
    }
    if (lapStart.slice(1).every((l) => l[3] !== undefined)) break;
  }
  m._gcb_web_set_view_car(-1);
  // the race clock starts at the green light: lap 1's start tick in the game's timer is the countdown's end
  const GREEN = 152;
  const drones = lapStart.slice(1).map((l) => {
    const lap2 = l[3] - l[2];
    return {
      estTimeMs: Math.round(((l[3] + lap2 - GREEN) / 60) * 1000),
      lap2Ms: Math.round((lap2 / 60) * 1000),
    };
  });
  return { family: f.id, drones };
}

/** Plausible names in the game's own form: upper case, A-Z, at most 12 characters (the game's handles: SKYLINE, TURBO TINA). */
const NAME_POOL = [
  'KESTREL',
  'DUSTDEVIL',
  'MOJO',
  'REDLINE',
  'TAILWIND',
  'BIG SUR',
  'NOB HILL',
  'LOMBARD',
  'FOGHORN',
  'CABLE CAR',
  'PRESIDIO',
  'TWIN PEAKS',
  'SPARKY',
  'GEARHEAD',
  'NOVA',
  'RAZOR',
  'HOTROD',
  'SIDEWINDER',
  'MAGPIE',
  'BANDIT',
  'DYNAMO',
  'TORQUE',
  'ROCKET',
  'NEON',
  'ZEPHYR',
  'MANTA',
  'GHOSTRIDER',
  'BOLT',
  'HAYWIRE',
  'OUTLAW',
  'VIPER',
  'CHROME',
  'SLIPSTREAM',
  'JINX',
  'RUMBLE',
  'FLASH',
  'TURBO TED',
  'NITRO NINA',
  'SPEEDY',
  'BULLET',
  'CYCLONE',
  'WILDCARD',
  'FIREBIRD',
  'MAVEN',
  'DRIFTER',
  'SKIDS',
  'PISTON',
  'HOLLY',
  'BLUE MAX',
  'DEEPBLUE',
  'SUNSET',
  'EMBARCADERO',
  'MARINA',
  'MISSION',
  'SOMA',
  'HAIGHT',
  'CASTRO',
  'RICHMOND',
  'SUNNY',
  'ACE',
  'DUKE',
  'LUCKY',
  'ROOKIE',
  'MIDNIGHT',
  'STORM',
  'BLITZ',
  'COMET RIDER',
  'HURRICANE',
  'QUASAR',
  'ORBIT',
  'LASER',
  'TAZ',
  'JOLT',
  'FURY',
  'SHADOW',
  'PHANTOM',
  'GLIDER',
  'HAWK',
  'FALCON',
  'RAVEN',
  'OSPREY',
  'CONDOR',
  'PELICAN',
  'SEAGULL',
  'BAYBRIDGE',
  'ALCATRAZ',
  'TREASURE',
  'GOLDENGATE',
  'POTRERO',
  'DOGPATCH',
  'BERNAL',
  'NOE VALLEY',
  'GLEN PARK',
  'EXCELSIOR',
  'MAX POWER',
  'RED BARON',
  'IRONSIDE',
  'STEELY',
  'RUSTY',
  'COPPER',
  'BRONCO',
  'MUSTANG',
  'STALLION',
  'COBRA',
  'PYTHON',
  'GECKO',
];

interface PlanEntry {
  family: string;
  name: string;
  setup: RunSetup;
  ticks: number;
  log: string;
  result: RunResult;
}

/**
 * The filler of a family: `per` runs spread evenly over a window well behind the references, so no filler entry is near the top.
 *  race:  the reference R is the faster of the search's best run (the skilled reference) and the fastest drone (the AI reference); the
 *         window is 6% to 30% slower than R and at least 4% slower than the skilled run, and each run's best lap is at least 3%
 *         slower than the best lap of either reference (2% than the skilled run's).
 *  stunt: the reference S is the search's best score, unless it stands alone (more than twice the next best: a lucky run, not a level
 *         of play), when the next best is S; the window is 12% to 65% of S, and at least 300 points.
 * Returns the picked runs and the references.
 */
function pickFamily(
  cands: Candidate[],
  per: number,
  ai: { estTimeMs: number; lap2Ms: number }[],
): { picked: Candidate[]; ref: number; lapRef: number } {
  if (cands.length === 0) return { picked: [], ref: 0, lapRef: 0 };
  const isStunt = cands[0].setup.mode === 'stunt';
  let pool: Candidate[];
  let ref: number;
  let lapRef = 0;
  if (isStunt) {
    const scores = cands.map((c) => c.result.stuntScore).sort((a, b) => b - a);
    ref = scores.length > 1 && scores[0] > 2 * scores[1] ? scores[1] : scores[0];
    pool = cands
      .filter((c) => c.result.stuntScore >= Math.max(300, ref * 0.12) && c.result.stuntScore <= ref * 0.65)
      .sort((a, b) => b.result.stuntScore - a.result.stuntScore);
  } else {
    const skilled = Math.min(...cands.map((c) => c.result.timeMs));
    const skilledLap = Math.min(...cands.map((c) => c.result.bestLapMs));
    ref = Math.min(skilled, ...ai.map((d) => d.estTimeMs));
    lapRef = Math.min(skilledLap, ...ai.map((d) => d.lap2Ms));
    // never the skilled run itself, nor a run within 4% of it (2% on the lap), even when a drone is faster still
    const lo = Math.max(ref * 1.06, skilled * 1.04);
    const lapLo = Math.max(lapRef * 1.03, skilledLap * 1.02);
    pool = cands
      .filter((c) => c.result.timeMs >= lo && c.result.timeMs <= ref * 1.3 && c.result.bestLapMs >= lapLo)
      .sort((a, b) => a.result.timeMs - b.result.timeMs);
  }
  const picked: Candidate[] = [];
  const used = new Set<number>();
  for (let i = 0; i < per && i < pool.length; i++) {
    let k = Math.round((i * (pool.length - 1)) / Math.max(1, per - 1));
    while (used.has(k) && k < pool.length - 1) k++;
    used.add(k);
    picked.push(pool[k]);
  }
  return { picked, ref, lapRef };
}

function cmdPick() {
  const dir = opt('cands')!;
  const per = Number(opt('per', '7'));
  const plan: PlanEntry[] = [];
  const r = rng(0x2049f111);
  const names = [...NAME_POOL];
  for (let i = names.length - 1; i > 0; i--) {
    const j = Math.floor(r() * (i + 1));
    [names[i], names[j]] = [names[j], names[i]];
  }
  let ni = 0;
  const ai = existsSync(path.join(dir, 'ai.json'))
    ? (JSON.parse(readFileSync(path.join(dir, 'ai.json'), 'utf8')) as Awaited<
        ReturnType<typeof referenceFamily>
      >[])
    : [];
  const report: string[] = [];
  for (const f of allFamilies()) {
    const file = path.join(dir, `cand.${f.id}.json`);
    if (!existsSync(file)) continue;
    const cands = JSON.parse(readFileSync(file, 'utf8')) as Candidate[];
    const a = ai.find((x) => x.family === f.id);
    const { picked, ref, lapRef } = pickFamily(cands, per, a ? a.drones : []);
    // a family's names: no name twice on one board; a name may come back on another track
    const famNames = new Set<string>();
    for (const c of picked) {
      let name = names[ni++ % names.length];
      while (famNames.has(name)) name = names[ni++ % names.length];
      famNames.add(name);
      plan.push({ family: f.id, name, setup: c.setup, ticks: c.ticks, log: c.log, result: c.result });
    }
    if (f.mode === 'race') {
      const time = boardInfo({ metric: 'time', track: f.track, direction: f.direction });
      const fmt = (v: number) => formatValue(time, v);
      const bestTime = Math.min(...cands.map((c) => c.result.timeMs));
      const bestLap = Math.min(...cands.map((c) => c.result.bestLapMs));
      const aiTimes = a ? a.drones.map((d) => d.estTimeMs).sort((x, y) => x - y) : [];
      const aiLap = a ? Math.min(...a.drones.map((d) => d.lap2Ms)) : 0;
      report.push(
        `${f.id}: skilled ${fmt(bestTime)} lap ${fmt(bestLap)}; AI ${aiTimes.length ? `${fmt(aiTimes[0])}..${fmt(aiTimes[aiTimes.length - 1])} lap ${fmt(aiLap)}` : '-'}` +
          `; ref ${fmt(ref)} lap ${fmt(lapRef)}; filler (${picked.length}) ` +
          picked.map((c) => `${fmt(c.result.timeMs)}/${fmt(c.result.bestLapMs)}`).join(' '),
      );
    } else {
      const best = Math.max(...cands.map((c) => c.result.stuntScore));
      report.push(
        `${f.id}: skilled ${best}; ref ${ref}; filler (${picked.length}) ${picked.map((c) => c.result.stuntScore).join(' ')}`,
      );
    }
  }
  writeFileSync(opt('plan')!, JSON.stringify(plan, null, 1) + '\n');
  console.log(report.join('\n'));
  console.log(`${plan.length} runs planned`);
}

const randomSecret = () => Buffer.from(crypto.getRandomValues(new Uint8Array(32))).toString('base64url');

async function api(
  lobby: string,
  p: string,
  init: RequestInit = {},
): Promise<{ status: number; body: Record<string, unknown> }> {
  for (let attempt = 0; ; attempt++) {
    const res = await fetch(lobby.replace(/\/+$/, '') + p, {
      ...init,
      headers: { 'content-type': 'application/json', ...(init.headers ?? {}) },
    });
    const body = (await res.json().catch(() => ({}))) as Record<string, unknown>;
    if ((res.status === 429 || res.status === 503) && attempt < 30) {
      const wait = Number(res.headers.get('retry-after') ?? '5');
      await new Promise((r) => setTimeout(r, (wait + 1) * 1000));
      continue;
    }
    return { status: res.status, body };
  }
}

async function cmdSeed() {
  const lobby = opt('lobby')!;
  const plan = JSON.parse(readFileSync(opt('plan')!, 'utf8')) as PlanEntry[];
  const secretsFile = opt('secrets')!;
  const manifestFile = opt('manifest');
  // one secret per name: a name posts all of its runs as one player
  const secrets: Record<string, string> = existsSync(secretsFile)
    ? (JSON.parse(readFileSync(secretsFile, 'utf8')) as Record<string, string>)
    : {};
  const { body: lb } = await api(lobby, '/api/leaderboards');
  const buildId = lb.buildId as string;
  if (!buildId) throw new Error('the lobby verifies no runs');
  const manifest: { name: string; playerId: string; family: string; runId: string | null }[] = [];
  for (const e of plan) {
    secrets[e.name] ??= randomSecret();
    writeFileSync(secretsFile, JSON.stringify(secrets, null, 1), { mode: 0o600 });
    const claim =
      e.setup.mode === 'race'
        ? { timeMs: e.result.timeMs, bestLapMs: e.result.bestLapMs }
        : { stuntScore: e.result.stuntScore };
    const { status, body } = await api(lobby, '/api/leaderboards/submit', {
      method: 'POST',
      body: JSON.stringify({
        secret: secrets[e.name],
        name: e.name,
        buildId,
        setup: e.setup,
        ticks: e.ticks,
        log: e.log,
        claim,
      }),
    });
    if (status !== 201) {
      console.log(`${e.family} ${e.name}: ${status} ${JSON.stringify(body)}`);
      continue;
    }
    manifest.push({
      name: e.name,
      playerId: body.playerId as string,
      family: e.family,
      runId: body.runId as string | null,
    });
    console.log(
      `${e.family} ${e.name}: ${(body.boards as { board: string; value: number; rank: number }[]).map((b) => `${b.board} ${b.value} #${(b.rank ?? -1) + 1}`).join(', ')}`,
    );
  }
  if (manifestFile) writeFileSync(manifestFile, JSON.stringify(manifest, null, 1) + '\n');
}

async function cmdRemove() {
  const lobby = opt('lobby')!;
  const token = process.env.LEADERBOARD_ADMIN_TOKEN || process.env.ADMIN_TOKEN;
  if (!token) throw new Error("set LEADERBOARD_ADMIN_TOKEN or ADMIN_TOKEN (the deployment's admin token)");
  const body: Record<string, unknown> = {};
  const manifest = opt('manifest');
  if (manifest)
    body.players = [
      ...new Set(
        (JSON.parse(readFileSync(manifest, 'utf8')) as { playerId: string }[]).map((m) => m.playerId),
      ),
    ];
  if (opt('players')) body.players = opt('players')!.split(',');
  if (opt('names')) body.names = opt('names')!.split(',');
  const { status, body: out } = await api(lobby, '/api/leaderboards/admin/remove', {
    method: 'POST',
    headers: { authorization: `Bearer ${token}` },
    body: JSON.stringify(body),
  });
  console.log(status, JSON.stringify(out));
  if (status !== 200) process.exit(1);
}

/** Run the families in parallel child processes (at most --jobs at once). */
async function fanOut(sub: string, outDir: string) {
  const jobs = Number(opt('jobs', '1'));
  const fams = familiesOpt();
  if (jobs <= 1 || fams.length <= 1) return false;
  const queue = [...fams];
  const self = process.argv[1];
  const extra = ['--module', MODULE, '--resources', RES, '--out', outDir, '--extra', opt('extra', '0')!];
  await Promise.all(
    Array.from({ length: jobs }, async () => {
      while (queue.length) {
        const f = queue.shift()!;
        await new Promise<void>((resolve) => {
          const p = spawn(process.execPath, [...process.execArgv, self, sub, ...extra, '--families', f.id], {
            stdio: 'inherit',
          });
          p.on('exit', () => resolve());
        });
      }
    }),
  );
  return true;
}

if (cmd === 'generate') {
  const outDir = opt('out')!;
  mkdirSync(outDir, { recursive: true });
  if (!(await fanOut('generate', outDir))) for (const f of familiesOpt()) await generateFamily(f, outDir);
} else if (cmd === 'reference') {
  const outDir = opt('out')!;
  mkdirSync(outDir, { recursive: true });
  const out = [];
  for (const f of familiesOpt().filter((x) => x.mode === 'race')) {
    const r = await referenceFamily(f);
    console.log(JSON.stringify(r));
    out.push(r);
  }
  writeFileSync(path.join(outDir, 'ai.json'), JSON.stringify(out, null, 1));
} else if (cmd === 'pick') cmdPick();
else if (cmd === 'seed') await cmdSeed();
else if (cmd === 'remove') await cmdRemove();
else {
  console.log(
    readFileSync(new URL(import.meta.url), 'utf8')
      .split('\n')
      .slice(1, 24)
      .join('\n'),
  );
  process.exit(cmd ? 1 : 0);
}
