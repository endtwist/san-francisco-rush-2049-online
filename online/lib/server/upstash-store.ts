import type { Store, StoreOp } from './store.js';

/**
 * Redis via Upstash's REST API (https://upstash.com/docs/redis/features/restapi): one HTTPS POST per command
 * (or per pipeline), no connection to keep, so it suits short-lived functions on any instance. No client
 * library: the API is a JSON array in, {result} or {error} out.
 */
type Cmd = (string | number)[];

const CAS_LUA = `
local cur = redis.call('GET', KEYS[1])
if ARGV[1] == '0' then
  if cur then return 0 end
else
  if cur ~= ARGV[2] then return 0 end
end
if ARGV[3] == '0' then redis.call('DEL', KEYS[1]) else redis.call('SET', KEYS[1], ARGV[4], 'EX', ARGV[5]) end
return 1`;

const INCR_LUA = `
local n = redis.call('INCR', KEYS[1])
if n == 1 then redis.call('EXPIRE', KEYS[1], ARGV[1]) end
return n`;

export class UpstashError extends Error {}

export class UpstashStore implements Store {
  readonly kind = 'upstash' as const;

  constructor(
    private url: string,
    private token: string,
    private fetchFn: typeof fetch = fetch,
  ) {
    this.url = url.replace(/\/+$/, '');
  }

  private async call<T = unknown>(cmd: Cmd): Promise<T> {
    const res = await this.fetchFn(this.url, {
      method: 'POST',
      headers: { Authorization: `Bearer ${this.token}`, 'Content-Type': 'application/json' },
      body: JSON.stringify(cmd.map(String)),
      signal: AbortSignal.timeout(5000),
    });
    const body = (await res.json().catch(() => ({}))) as { result?: T; error?: string };
    if (!res.ok || body.error) throw new UpstashError(`upstash ${cmd[0]}: ${body.error ?? res.status}`);
    return body.result as T;
  }

  private async pipeline(cmds: Cmd[]): Promise<unknown[]> {
    if (cmds.length === 0) return [];
    const res = await this.fetchFn(`${this.url}/pipeline`, {
      method: 'POST',
      headers: { Authorization: `Bearer ${this.token}`, 'Content-Type': 'application/json' },
      body: JSON.stringify(cmds.map((c) => c.map(String))),
      signal: AbortSignal.timeout(5000),
    });
    const body = (await res.json().catch(() => null)) as { result?: unknown; error?: string }[] | null;
    if (!res.ok || !Array.isArray(body)) throw new UpstashError(`upstash pipeline: ${res.status}`);
    const err = body.find((r) => r.error);
    if (err) throw new UpstashError(`upstash pipeline: ${err.error}`);
    return body.map((r) => r.result);
  }

  async ping() {
    try {
      return (await this.call<string>(['PING'])) === 'PONG';
    } catch {
      return false;
    }
  }

  async get(key: string) {
    return (await this.call<string | null>(['GET', key])) ?? null;
  }

  async mget(keys: string[]) {
    if (keys.length === 0) return [];
    return ((await this.call<(string | null)[]>(['MGET', ...keys])) ?? []).map((v) => v ?? null);
  }

  async set(key: string, value: string, ttlSec: number, opts: { nx?: boolean } = {}) {
    const cmd: Cmd = ['SET', key, value, 'EX', Math.max(1, Math.ceil(ttlSec))];
    if (opts.nx) cmd.push('NX');
    return (await this.call<string | null>(cmd)) === 'OK';
  }

  async del(...keys: string[]) {
    if (keys.length) await this.call(['DEL', ...keys]);
  }

  async cas(key: string, expected: string | null, value: string | null, ttlSec: number) {
    const r = await this.call<number>([
      'EVAL',
      CAS_LUA,
      1,
      key,
      expected === null ? '0' : '1',
      expected ?? '',
      value === null ? '0' : '1',
      value ?? '',
      Math.max(1, Math.ceil(ttlSec)),
    ]);
    return Number(r) === 1;
  }

  async incr(key: string, ttlSec: number) {
    return Number(await this.call<number>(['EVAL', INCR_LUA, 1, key, Math.max(1, Math.ceil(ttlSec))]));
  }

  async zrangeDesc(key: string, min: number, max: number, limit: number) {
    return (await this.call<string[]>(['ZRANGE', key, max, min, 'BYSCORE', 'REV', 'LIMIT', 0, limit])) ?? [];
  }

  async zremBelow(key: string, maxScore: number) {
    await this.call(['ZREMRANGEBYSCORE', key, '-inf', `(${maxScore}`]);
  }

  async push(key: string, values: string[], ttlSec: number, maxLen: number) {
    if (values.length === 0) return;
    await this.pipeline([
      ['RPUSH', key, ...values],
      ['LTRIM', key, -maxLen, -1],
      ['EXPIRE', key, Math.max(1, Math.ceil(ttlSec))],
    ]);
  }

  async drain(key: string, max: number) {
    const r = await this.call<string[] | string | null>(['LPOP', key, max]);
    if (r === null || r === undefined) return [];
    return Array.isArray(r) ? r : [r];
  }

  async setPermanent(key: string, value: string, opts: { nx?: boolean } = {}) {
    const cmd: Cmd = ['SET', key, value];
    if (opts.nx) cmd.push('NX');
    return (await this.call<string | null>(cmd)) === 'OK';
  }

  async incrPermanent(key: string) {
    return Number(await this.call<number>(['INCR', key]));
  }

  async zaddLower(key: string, member: string, score: number) {
    return Number(await this.call<number>(['ZADD', key, 'LT', 'CH', score, member])) === 1;
  }

  async zrangeAsc(key: string, start: number, stop: number) {
    const flat = (await this.call<string[]>(['ZRANGE', key, start, stop, 'WITHSCORES'])) ?? [];
    const out: { member: string; score: number }[] = [];
    for (let i = 0; i + 1 < flat.length; i += 2) out.push({ member: flat[i], score: Number(flat[i + 1]) });
    return out;
  }

  async zrank(key: string, member: string) {
    const r = await this.call<number | null>(['ZRANK', key, member]);
    return r === null || r === undefined ? null : Number(r);
  }

  async zscore(key: string, member: string) {
    const r = await this.call<string | null>(['ZSCORE', key, member]);
    return r === null || r === undefined ? null : Number(r);
  }

  async zcard(key: string) {
    return Number((await this.call<number>(['ZCARD', key])) ?? 0);
  }

  async hset(key: string, field: string, value: string) {
    await this.call(['HSET', key, field, value]);
  }

  async hmget(key: string, fields: string[]) {
    if (fields.length === 0) return [];
    return ((await this.call<(string | null)[]>(['HMGET', key, ...fields])) ?? []).map((v) => v ?? null);
  }

  async hdel(key: string, fields: string[]) {
    if (fields.length === 0) return;
    await this.call(['HDEL', key, ...fields]);
  }

  async batch(ops: StoreOp[]) {
    await this.pipeline(
      ops.map((o): Cmd => {
        switch (o.op) {
          case 'set':
            return ['SET', o.key, o.value, 'EX', Math.max(1, Math.ceil(o.ttlSec))];
          case 'del':
            return ['DEL', o.key];
          case 'expire':
            return ['EXPIRE', o.key, Math.max(1, Math.ceil(o.ttlSec))];
          case 'zadd':
            return ['ZADD', o.key, o.score, o.member];
          case 'zrem':
            return ['ZREM', o.key, o.member];
        }
      }),
    );
  }
}
