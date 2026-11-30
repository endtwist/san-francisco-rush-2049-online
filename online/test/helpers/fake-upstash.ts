/**
 * A stand-in for Upstash's Redis REST API on 127.0.0.1 (POST / with one command, POST /pipeline with several), holding the
 * commands the invites and their admin script use: GET, MGET, SET (EX, NX), DEL, INCR, ZADD (LT, CH), ZCARD, ZRANGE (WITHSCORES)
 * and the rate limit's EVAL. No expiry: a test's run is short. It checks the bearer token like Upstash does.
 */
import { createServer, type Server } from 'node:http';
import type { AddressInfo } from 'node:net';

export interface FakeUpstash {
  url: string;
  token: string;
  /** Every key and value written (to check what the store holds). */
  strings: Map<string, string>;
  close(): Promise<void>;
}

export async function startFakeUpstash(token = 'fake-upstash-token'): Promise<FakeUpstash> {
  const strings = new Map<string, string>();
  const zsets = new Map<string, Map<string, number>>();

  function run(cmd: string[]): unknown {
    const [name, ...a] = cmd;
    switch (name.toUpperCase()) {
      case 'PING':
        return 'PONG';
      case 'GET':
        return strings.get(a[0]) ?? null;
      case 'MGET':
        return a.map((k) => strings.get(k) ?? null);
      case 'SET': {
        const nx = a.slice(2).some((x) => x.toUpperCase() === 'NX');
        if (nx && strings.has(a[0])) return null;
        strings.set(a[0], a[1]);
        return 'OK';
      }
      case 'DEL':
        return a.filter((k) => strings.delete(k) || zsets.delete(k)).length;
      case 'INCR': {
        const n = Number(strings.get(a[0]) ?? 0) + 1;
        strings.set(a[0], String(n));
        return n;
      }
      case 'EVAL': {
        // the rate limit's INCR-then-EXPIRE script (upstash-store.ts INCR_LUA): its key is the one after the key count
        if (!/redis\.call\('INCR'/.test(a[0])) throw new Error('only the INCR script is supported');
        return run(['INCR', a[2]]);
      }
      case 'ZADD': {
        const flags = a.slice(1, -2).map((x) => x.toUpperCase());
        const [score, member] = [Number(a[a.length - 2]), a[a.length - 1]];
        const z = zsets.get(a[0]) ?? new Map<string, number>();
        zsets.set(a[0], z);
        const cur = z.get(member);
        if (cur !== undefined && flags.includes('LT') && cur <= score) return 0;
        z.set(member, score);
        return 1;
      }
      case 'ZCARD':
        return zsets.get(a[0])?.size ?? 0;
      case 'ZRANGE': {
        const sorted = [...(zsets.get(a[0]) ?? new Map<string, number>())].sort(
          (x, y) => x[1] - y[1] || (x[0] < y[0] ? -1 : 1),
        );
        const n = sorted.length;
        const at = (i: number) => (i < 0 ? n + i : i);
        const picked = sorted.slice(at(Number(a[1])), at(Number(a[2])) + 1);
        return a.some((x) => x.toUpperCase() === 'WITHSCORES')
          ? picked.flatMap(([m, s]) => [m, String(s)])
          : picked.map(([m]) => m);
      }
      default:
        throw new Error(`unsupported command ${name}`);
    }
  }

  const server: Server = createServer((req, res) => {
    const chunks: Buffer[] = [];
    req.on('data', (c: Buffer) => chunks.push(c));
    req.on('end', () => {
      res.setHeader('content-type', 'application/json');
      if (req.headers.authorization !== `Bearer ${token}`) {
        res.statusCode = 401;
        res.end(JSON.stringify({ error: 'Unauthorized' }));
        return;
      }
      const answer = (cmd: string[]) => {
        try {
          return { result: run(cmd) };
        } catch (e) {
          return { error: (e as Error).message };
        }
      };
      const body = JSON.parse(Buffer.concat(chunks).toString()) as string[] | string[][];
      const out = req.url === '/pipeline' ? (body as string[][]).map(answer) : answer(body as string[]);
      res.end(JSON.stringify(out));
    });
  });
  await new Promise<void>((r) => server.listen(0, '127.0.0.1', r));
  const { port } = server.address() as AddressInfo;
  return {
    url: `http://127.0.0.1:${port}`,
    token,
    strings,
    close: () => new Promise<void>((r) => server.close(() => r())),
  };
}
