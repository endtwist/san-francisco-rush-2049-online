import { MemoryStore } from './memory-store.js';
import type { Store } from './store.js';
import { UpstashStore } from './upstash-store.js';
import { verifierFromEnv, type RunVerifier } from './run-verifier.js';

/** Limits and timings. Defaults are the production values; tests override some. */
export interface ServerConfig {
  roomTtlSec: number;
  presenceTtlSec: number;
  /** The browser list and quick match offer a room only while one of its members was seen this recently (lobby reads every 1-3 s, race
   * heartbeats every ~15 s), so the room of a closed tab drops off the list soon, before its members' presence expires. */
  liveSeenSec: number;
  sessionTtlSec: number;
  signalTtlSec: number;
  /**
   * A running match's host counts as live while its page touched the lobby (a room read, a signal poll or send, a heartbeat) this
   * recently: reports that the host went silent then need every other human (lib/protocol/host-term.ts). A racing page polls its
   * signals continuously (2 s long polls) and reads its room every second.
   */
  hostLiveMs: number;
  /** Room browser: in-process cache per query (the CDN caches too, via s-maxage). */
  listCacheMs: number;
  /** Lobby -> race: the match starts this long after START, so every peer can connect and sync clocks. */
  startDelayMs: number;
  signalMaxWaitMs: number;
  signalPollMs: number;
  turnTtlSec: number;
  /** A browser's invite session (invites.ts): this long after the link was opened, capped at the invite's expiry. */
  inviteSessionTtlSec: number;
  /** How long an instance trusts an invite record it read: a revoked invite's sessions end within this time everywhere. */
  inviteCacheMs: number;
  /** Leaderboard runs replayed at once by one instance (a replay costs seconds of CPU); more answer 503 verifier_busy. */
  maxConcurrentReplays: number;
  /** Rate limits: [max requests, window seconds]. */
  limits: Record<
    | 'ip'
    | 'session'
    | 'mutate'
    | 'create'
    | 'createIp'
    | 'signal'
    | 'turn'
    | 'turnIp'
    | 'turnAll'
    | 'submit'
    | 'revalidate'
    | 'invite'
    | 'adminAuth',
    [number, number]
  >;
}

export const DEFAULT_SERVER_CONFIG: ServerConfig = {
  roomTtlSec: 30 * 60,
  presenceTtlSec: 45,
  liveSeenSec: 20,
  sessionTtlSec: 12 * 3600,
  signalTtlSec: 120,
  hostLiveMs: 4000,
  listCacheMs: 1500,
  startDelayMs: 5000,
  signalMaxWaitMs: 8000,
  signalPollMs: 250,
  turnTtlSec: 4 * 3600,
  inviteSessionTtlSec: 30 * 24 * 3600,
  inviteCacheMs: 10_000,
  maxConcurrentReplays: 2,
  limits: {
    ip: [300, 60],
    session: [10, 60],
    mutate: [60, 60],
    // room creation: per player, and per IP (online play is public and a session costs nothing, so a player id alone bounds little)
    create: [6, 60],
    createIp: [30, 600],
    signal: [600, 60],
    // TURN credentials (Cloudflare bills the relayed traffic): per player, per IP, and for the whole lobby. A page asks once per race;
    // past a limit it plays on STUN alone (web/online/src/turn.ts falls back on any error)
    turn: [10, 60],
    turnIp: [40, 600],
    turnAll: [3000, 3600],
    // leaderboard submissions, per IP and per player: each one is a replay of the whole run
    submit: [6, 60],
    // ghost re-validation steps (revalidate.ts): an admin's deploy step, each step replays runs for up to 40 s
    revalidate: [12, 60],
    // invite link redemptions per IP, failed ones included
    invite: [10, 300],
    // failed admin token checks per IP (admin.ts): past this, the IP's admin calls get 429 without a check
    adminAuth: [10, 900],
  },
};

export interface Ctx {
  store: Store;
  now: () => number;
  env: Record<string, string | undefined>;
  config: ServerConfig;
  fetch: typeof fetch;
  sleep: (ms: number) => Promise<void>;
  /** In-process caches (per function instance). */
  cache: Map<string, { at: number; value: unknown }>;
  /** The leaderboards' replay of submitted runs (null: no submissions taken). */
  verifier: RunVerifier | null;
}

export function makeStore(env: Record<string, string | undefined>, now: () => number = Date.now): Store {
  // The Vercel Marketplace Upstash integration sets UPSTASH_REDIS_REST_*; older KV-style installs set KV_REST_API_*.
  const url = env.UPSTASH_REDIS_REST_URL || env.KV_REST_API_URL;
  const token = env.UPSTASH_REDIS_REST_TOKEN || env.KV_REST_API_TOKEN;
  if (url && token) return new UpstashStore(url, token);
  return new MemoryStore(now);
}

export function makeContext(over: Partial<Ctx> & { configOverrides?: Partial<ServerConfig> } = {}): Ctx {
  const env = over.env ?? process.env;
  const now = over.now ?? Date.now;
  return {
    store: over.store ?? makeStore(env, now),
    now,
    env,
    config: { ...DEFAULT_SERVER_CONFIG, ...over.config, ...over.configOverrides },
    fetch: over.fetch ?? fetch,
    sleep: over.sleep ?? ((ms) => new Promise((r) => setTimeout(r, ms))),
    cache: over.cache ?? new Map<string, { at: number; value: unknown }>(),
    verifier: over.verifier !== undefined ? over.verifier : verifierFromEnv(env),
  };
}

let shared: Ctx | null = null;

/** The per-instance context the Vercel functions use (one store client per warm instance). */
export function defaultContext(): Ctx {
  if (!shared) {
    shared = makeContext();
    if (shared.store.kind === 'memory' && process.env.VERCEL_ENV === 'production') {
      console.warn(
        '[online] UPSTASH_REDIS_REST_URL/TOKEN are unset: using the in-memory store (state is per instance!)',
      );
    }
  }
  return shared;
}
