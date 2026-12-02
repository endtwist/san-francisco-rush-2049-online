/**
 * The page's side of the lobby's leaderboards (online/lib/server/leaderboards.ts): the player's identity and the HTTP calls.
 *
 * Identity: a random secret (32 bytes, base64url) and the player's name, kept in the browser's storage under
 * `rush2049.leaderboards`. The secret is made on first use and never shown; the lobby derives the player id from it, so
 * the name the player claimed can only be posted with this browser's secret. The name is editable (setName claims it).
 *
 * The first name is a random adjective + animal (online/lib/names/racer-names.ts), made once and stored with the secret; the
 * player's own choice replaces it and is stored the same way. The name is kept as typed (CamelCase); the lobby and the game show
 * it upper-cased.
 */
import type { BoardInfo, RunResult, RunSetup } from '../../../online/lib/leaderboards/boards.js';
import { randomRacerName, type RandomSource } from '../../../online/lib/names/racer-names.js';

export interface Identity {
  secret: string;
  name: string;
}

export interface KeyValueStorage {
  getItem(key: string): string | null;
  setItem(key: string, value: string): void;
}

const STORAGE_KEY = 'rush2049.leaderboards';
/** The fixed first name before random names: a stored RACER is that default, not a choice, and gets a random name instead. */
const OLD_DEFAULT_NAME = 'RACER';

function newSecret(): string {
  const bytes = crypto.getRandomValues(new Uint8Array(32));
  let s = '';
  for (const b of bytes) s += String.fromCharCode(b);
  return btoa(s).replace(/\+/g, '-').replace(/\//g, '_').replace(/=+$/, '');
}

/**
 * The identity in storage, made (and stored) on first use. Without a stored name the name is `defaultName`, or else a random racer
 * name. Without storage (blocked, a private window) the identity is made fresh and lasts for this page.
 */
export function loadIdentity(
  storage: KeyValueStorage | null,
  defaultName?: string,
  random: RandomSource = Math.random,
): Identity {
  let stored: Partial<Identity> = {};
  try {
    stored = JSON.parse(storage?.getItem(STORAGE_KEY) ?? '{}') as Partial<Identity>;
  } catch {
    stored = {};
  }
  const id: Identity = {
    secret: typeof stored.secret === 'string' && stored.secret.length >= 32 ? stored.secret : newSecret(),
    name:
      typeof stored.name === 'string' && stored.name && stored.name !== OLD_DEFAULT_NAME
        ? stored.name
        : defaultName || randomRacerName(random),
  };
  saveIdentity(storage, id);
  return id;
}

export function saveIdentity(storage: KeyValueStorage | null, id: Identity): void {
  try {
    storage?.setItem(STORAGE_KEY, JSON.stringify(id));
  } catch {
    // storage blocked (a private window): the identity lasts for this page only
  }
}

export interface BoardRow {
  rank: number;
  playerId: string;
  name: string;
  value: number;
  runId: string;
  car: number;
  paint: number;
  /** The build that played the run. */
  buildId: string;
  /** The builds its ghost replays on alike (the lobby's re-validation, online/lib/server/revalidate.ts). */
  validBuilds?: string[];
  at: number;
}

/** Whether an entry's (or a stored run's) ghost replays on `buildId`. */
export function ghostReplaysOn(e: { buildId: string; validBuilds?: string[] }, buildId: string | null): boolean {
  if (!buildId) return false;
  return (e.validBuilds && e.validBuilds.length > 0 ? e.validBuilds : [e.buildId]).includes(buildId);
}

export interface BoardView {
  board: BoardInfo;
  total: number;
  entries: BoardRow[];
  you: BoardRow | null;
  buildId: string | null;
}

export interface SubmitResult {
  accepted: true;
  playerId: string;
  name: string;
  runId: string | null;
  result: RunResult;
  boards: { board: string; value: number; rank: number | null; improved: boolean; best: number }[];
  replayMs: number;
}

export interface StoredRun {
  runId: string;
  playerId: string;
  name: string;
  setup: RunSetup;
  ticks: number;
  log: string;
  result: RunResult;
  buildId: string;
  validBuilds?: string[];
  at: number;
}

export class LeaderboardError extends Error {
  constructor(
    readonly status: number,
    readonly code: string,
    message: string,
    readonly body: Record<string, unknown>,
  ) {
    super(message);
  }
}

export class LeaderboardClient {
  playerId: string | null = null;

  constructor(
    readonly baseUrl: string,
    readonly identity: Identity,
    private readonly fetchFn: typeof fetch = (...a) => fetch(...a),
  ) {}

  private async request<T>(method: string, path: string, body?: unknown): Promise<T> {
    const res = await this.fetchFn(this.baseUrl.replace(/\/+$/, '') + path, {
      method,
      headers: body === undefined ? {} : { 'content-type': 'application/json' },
      body: body === undefined ? undefined : JSON.stringify(body),
      credentials: 'include', // the invite session cookie: the boards' writes need an invite (online/lib/server/invites.ts)
    });
    const json = (await res.json().catch(() => ({}))) as Record<string, unknown>;
    if (!res.ok)
      throw new LeaderboardError(
        res.status,
        String(json.error ?? res.status),
        String(json.message ?? `${method} ${path}: ${res.status}`),
        json,
      );
    return json as T;
  }

  /** Claim (or change to) this name; 409 name_taken when another player holds it. */
  async setName(name: string): Promise<{ playerId: string; name: string }> {
    const r = await this.request<{ playerId: string; name: string }>('POST', '/api/leaderboards/player', {
      secret: this.identity.secret,
      name,
    });
    // keep the name as typed (CamelCase) when the lobby took it as it is (upper-cased)
    this.identity.name = r.name === name.toUpperCase() ? name : r.name;
    this.playerId = r.playerId;
    return r;
  }

  boards(): Promise<{ boards: BoardInfo[]; buildId: string | null }> {
    return this.request('GET', '/api/leaderboards');
  }

  board(id: string, limit = 10): Promise<BoardView> {
    const you = this.playerId ? `&player=${this.playerId}` : '';
    return this.request('GET', `/api/leaderboards/${encodeURIComponent(id)}?limit=${limit}${you}`);
  }

  run(runId: string): Promise<{ run: StoredRun }> {
    return this.request('GET', `/api/leaderboards/run/${encodeURIComponent(runId)}`);
  }

  async submit(sub: {
    buildId: string;
    setup: RunSetup;
    ticks: number;
    log: string;
    claim: { timeMs: number; bestLapMs: number; stuntScore: number };
  }): Promise<SubmitResult> {
    const r = await this.request<SubmitResult>('POST', '/api/leaderboards/submit', {
      secret: this.identity.secret,
      name: this.identity.name,
      ...sub,
    });
    this.playerId = r.playerId;
    return r;
  }
}
