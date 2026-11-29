/**
 * Simulated unreliable datagram network for protocol tests: per-peer one-way "last mile" latency (a message
 * a -> b takes lat[a] + lat[b], so pair latencies span 30-200 ms), uniform jitter (which reorders), per-peer
 * loss, and switchable partitions. Seeded and fully deterministic.
 */
export function mulberry32(seed: number): () => number {
  let a = seed >>> 0;
  return () => {
    a = (a + 0x6d2b79f5) >>> 0;
    let t = a;
    t = Math.imul(t ^ (t >>> 15), t | 1);
    t ^= t + Math.imul(t ^ (t >>> 7), t | 61);
    return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
  };
}

interface Packet {
  at: number;
  seq: number;
  from: number;
  to: number;
  bytes: Uint8Array;
}

/** Binary min-heap on (at, seq). */
class Heap {
  private a: Packet[] = [];
  get size() {
    return this.a.length;
  }
  private less(i: number, j: number) {
    const x = this.a[i],
      y = this.a[j];
    return x.at < y.at || (x.at === y.at && x.seq < y.seq);
  }
  push(p: Packet) {
    const a = this.a;
    a.push(p);
    let i = a.length - 1;
    while (i > 0) {
      const pi = (i - 1) >> 1;
      if (!this.less(i, pi)) break;
      [a[i], a[pi]] = [a[pi], a[i]];
      i = pi;
    }
  }
  peek(): Packet | undefined {
    return this.a[0];
  }
  pop(): Packet | undefined {
    const a = this.a;
    if (a.length === 0) return undefined;
    const top = a[0];
    const last = a.pop()!;
    if (a.length) {
      a[0] = last;
      let i = 0;
      for (;;) {
        const l = 2 * i + 1,
          r = l + 1;
        let m = i;
        if (l < a.length && this.less(l, m)) m = l;
        if (r < a.length && this.less(r, m)) m = r;
        if (m === i) break;
        [a[i], a[m]] = [a[m], a[i]];
        i = m;
      }
    }
    return top;
  }
}

export interface NetStats {
  sent: number;
  lost: number;
  delivered: number;
  bytes: number;
  maxPacket: number;
}

export class SimNet {
  private heap = new Heap();
  private seq = 0;
  readonly rng: () => number;
  readonly latency: number[] = [];
  readonly loss: number[] = [];
  readonly down = new Set<number>();
  /** When set, a datagram is carried only where this allows it (e.g. a star: one end must be the host). */
  linkAllowed: ((from: number, to: number, now: number) => boolean) | null = null;
  readonly stats: NetStats = { sent: 0, lost: 0, delivered: 0, bytes: 0, maxPacket: 0 };

  constructor(
    n: number,
    seed: number,
    opts: { minLat?: number; maxLat?: number; minLoss?: number; maxLoss?: number; jitter?: number } = {},
  ) {
    this.rng = mulberry32(seed);
    const { minLat = 15, maxLat = 100, minLoss = 0.02, maxLoss = 0.05 } = opts;
    this.jitter = opts.jitter ?? 0.15;
    for (let i = 0; i < n; i++) {
      this.latency.push(minLat + this.rng() * (maxLat - minLat));
      this.loss.push(minLoss + this.rng() * (maxLoss - minLoss));
    }
  }
  private jitter: number;

  send(from: number, to: number, bytes: Uint8Array, now: number): void {
    this.stats.sent++;
    this.stats.bytes += bytes.length;
    if (bytes.length > this.stats.maxPacket) this.stats.maxPacket = bytes.length;
    if (this.down.has(from) || this.down.has(to) || (this.linkAllowed && !this.linkAllowed(from, to, now))) {
      this.stats.lost++;
      return;
    }
    const pLoss = 1 - (1 - this.loss[from]) * (1 - this.loss[to]);
    if (this.rng() < pLoss) {
      this.stats.lost++;
      return;
    }
    const base = this.latency[from] + this.latency[to];
    const delay = base * (1 + this.jitter * (2 * this.rng() - 1));
    this.heap.push({ at: now + delay, seq: this.seq++, from, to, bytes });
  }

  deliver(until: number, handler: (from: number, to: number, bytes: Uint8Array, at: number) => void): void {
    for (;;) {
      const p = this.heap.peek();
      if (!p || p.at > until) return;
      this.heap.pop();
      if (this.down.has(p.to)) {
        this.stats.lost++;
        continue;
      }
      this.stats.delivered++;
      handler(p.from, p.to, p.bytes, p.at);
    }
  }
}
