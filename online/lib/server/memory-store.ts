/* The in-memory store implements the async Store interface (same as the Upstash one), so its methods are async
 * without awaiting anything. */
/* eslint-disable @typescript-eslint/require-await */
import type { Store, StoreOp } from './store.js';

/** A hash's fields (a class of its own, so it is told apart from a sorted set's Map). */
class HashValue {
  readonly fields = new Map<string, string>();
}

interface Entry {
  value: string | string[] | Map<string, number> | HashValue;
  expiresAt: number;
}

/** Redis's order of a sorted set: by score, then by member (byte order). */
const byScoreThenMember = (a: [string, number], b: [string, number]) =>
  a[1] - b[1] || (a[0] < b[0] ? -1 : a[0] > b[0] ? 1 : 0);

/**
 * In-process store with Redis-like TTL semantics. Single-threaded JS makes every method atomic. Used for
 * local development and tests; on Vercel each instance would have its own copy, so production uses Upstash.
 */
export class MemoryStore implements Store {
  readonly kind = 'memory' as const;
  private data = new Map<string, Entry>();
  /** Writes since the last sweep of expired keys (a key nobody reads again, such as a past window's rate-limit counter, is only
   * dropped by a sweep: a long-running dev lobby would keep every one). */
  private writes = 0;

  constructor(private now: () => number = Date.now) {}

  private wrote() {
    if (++this.writes < 1000) return;
    this.writes = 0;
    const t = this.now();
    for (const [k, e] of this.data) if (e.expiresAt <= t) this.data.delete(k);
  }

  private live(key: string): Entry | undefined {
    const e = this.data.get(key);
    if (!e) return undefined;
    if (e.expiresAt <= this.now()) {
      this.data.delete(key);
      return undefined;
    }
    return e;
  }
  private exp(ttlSec: number) {
    return this.now() + ttlSec * 1000;
  }

  async ping() {
    return true;
  }

  async get(key: string) {
    const e = this.live(key);
    return e && typeof e.value === 'string' ? e.value : null;
  }

  async mget(keys: string[]) {
    return Promise.all(keys.map((k) => this.get(k)));
  }

  async set(key: string, value: string, ttlSec: number, opts: { nx?: boolean } = {}) {
    if (opts.nx && this.live(key)) return false;
    this.data.set(key, { value, expiresAt: this.exp(ttlSec) });
    this.wrote();
    return true;
  }

  async del(...keys: string[]) {
    for (const k of keys) this.data.delete(k);
  }

  async cas(key: string, expected: string | null, value: string | null, ttlSec: number) {
    const e = this.live(key);
    const cur = e && typeof e.value === 'string' ? e.value : null;
    if (cur !== expected) return false;
    if (value === null) this.data.delete(key);
    else this.data.set(key, { value, expiresAt: this.exp(ttlSec) });
    return true;
  }

  async incr(key: string, ttlSec: number) {
    const e = this.live(key);
    const n = (e && typeof e.value === 'string' ? Number(e.value) : 0) + 1;
    this.data.set(key, { value: String(n), expiresAt: e ? e.expiresAt : this.exp(ttlSec) });
    this.wrote();
    return n;
  }

  private zset(key: string, create: boolean): Map<string, number> | undefined {
    const e = this.live(key);
    if (e && e.value instanceof Map) return e.value;
    if (!create) return undefined;
    const m = new Map<string, number>();
    this.data.set(key, { value: m, expiresAt: Number.POSITIVE_INFINITY });
    return m;
  }

  async zrangeDesc(key: string, min: number, max: number, limit: number) {
    const z = this.zset(key, false);
    if (!z) return [];
    return [...z]
      .filter(([, s]) => s >= min && s <= max)
      .sort((a, b) => b[1] - a[1] || (a[0] < b[0] ? -1 : 1))
      .slice(0, limit)
      .map(([m]) => m);
  }

  async zremBelow(key: string, maxScore: number) {
    const z = this.zset(key, false);
    if (z) for (const [m, s] of z) if (s < maxScore) z.delete(m);
  }

  async push(key: string, values: string[], ttlSec: number, maxLen: number) {
    const e = this.live(key);
    const list = e && Array.isArray(e.value) ? e.value : [];
    list.push(...values);
    if (list.length > maxLen) list.splice(0, list.length - maxLen);
    this.data.set(key, { value: list, expiresAt: this.exp(ttlSec) });
  }

  async drain(key: string, max: number) {
    const e = this.live(key);
    if (!e || !Array.isArray(e.value)) return [];
    const out = e.value.splice(0, max);
    if (e.value.length === 0) this.data.delete(key);
    return out;
  }

  async batch(ops: StoreOp[]) {
    for (const o of ops) {
      switch (o.op) {
        case 'set':
          await this.set(o.key, o.value, o.ttlSec);
          break;
        case 'del':
          await this.del(o.key);
          break;
        case 'expire': {
          const e = this.live(o.key);
          if (e) e.expiresAt = this.exp(o.ttlSec);
          break;
        }
        case 'zadd':
          this.zset(o.key, true)!.set(o.member, o.score);
          break;
        case 'zrem':
          this.zset(o.key, false)?.delete(o.member);
          break;
      }
    }
  }

  async setPermanent(key: string, value: string, opts: { nx?: boolean } = {}) {
    if (opts.nx && this.live(key)) return false;
    this.data.set(key, { value, expiresAt: Number.POSITIVE_INFINITY });
    return true;
  }

  async incrPermanent(key: string) {
    const e = this.live(key);
    const n = (e && typeof e.value === 'string' ? Number(e.value) : 0) + 1;
    this.data.set(key, { value: String(n), expiresAt: Number.POSITIVE_INFINITY });
    return n;
  }

  async zaddLower(key: string, member: string, score: number) {
    const z = this.zset(key, true)!;
    const cur = z.get(member);
    if (cur !== undefined && cur <= score) return false;
    z.set(member, score);
    return true;
  }

  private sortedAsc(key: string): [string, number][] {
    const z = this.zset(key, false);
    return z ? [...z].sort(byScoreThenMember) : [];
  }

  async zrangeAsc(key: string, start: number, stop: number) {
    return this.sortedAsc(key)
      .slice(start, stop + 1)
      .map(([member, score]) => ({ member, score }));
  }

  async zrank(key: string, member: string) {
    const i = this.sortedAsc(key).findIndex(([m]) => m === member);
    return i < 0 ? null : i;
  }

  async zscore(key: string, member: string) {
    return this.zset(key, false)?.get(member) ?? null;
  }

  async zcard(key: string) {
    return this.zset(key, false)?.size ?? 0;
  }

  private hash(key: string, create: boolean): HashValue | undefined {
    const e = this.live(key);
    if (e && e.value instanceof HashValue) return e.value;
    if (!create) return undefined;
    const h = new HashValue();
    this.data.set(key, { value: h, expiresAt: Number.POSITIVE_INFINITY });
    return h;
  }

  async hset(key: string, field: string, value: string) {
    this.hash(key, true)!.fields.set(field, value);
  }

  async hmget(key: string, fields: string[]) {
    const h = this.hash(key, false);
    return fields.map((f) => h?.fields.get(f) ?? null);
  }

  async hdel(key: string, fields: string[]) {
    const h = this.hash(key, false);
    for (const f of fields) h?.fields.delete(f);
  }

  /** Test helper: number of live keys. */
  size(): number {
    for (const k of [...this.data.keys()]) this.live(k);
    return this.data.size;
  }
}
