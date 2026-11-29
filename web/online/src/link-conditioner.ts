/**
 * LinkConditioner: a test hook that makes a fast link (WebRTC over localhost) behave like a slow one, so the
 * match really predicts and rolls back. Every datagram, in either direction, is held for `delayMs` plus a
 * uniform jitter in [0, jitterMs), and dropped with probability `loss`. Jitter reorders datagrams, as the
 * unordered "rush" channel may. The randomness is a seeded generator, so a run can be repeated.
 *
 * It is a DatagramSender for NetMatch (send) and wraps the transport's delivery (deliver -> onMessage).
 */
import type { DatagramSender } from './net-match.js';

export interface LinkConditions {
  delayMs: number;
  jitterMs: number;
  loss: number;
  seed?: number;
}

export interface Scheduler {
  setTimeout(fn: () => void, ms: number): unknown;
}

export class LinkConditioner implements DatagramSender {
  private rng: number;
  sent = 0;
  delivered = 0;
  dropped = 0;

  constructor(
    private readonly conditions: LinkConditions,
    private readonly inner: DatagramSender,
    private readonly onMessage: (seat: number, bytes: Uint8Array) => void,
    private readonly scheduler: Scheduler = globalThis,
  ) {
    this.rng = (conditions.seed ?? 2049) >>> 0 || 1;
  }

  /** xorshift32 in [0, 1) */
  private random(): number {
    let x = this.rng;
    x ^= x << 13;
    x ^= x >>> 17;
    x ^= x << 5;
    this.rng = x >>> 0;
    return this.rng / 4294967296;
  }

  private hold(fn: () => void): boolean {
    if (this.random() < this.conditions.loss) {
      this.dropped++;
      return false;
    }
    const ms = this.conditions.delayMs + this.random() * this.conditions.jitterMs;
    if (ms <= 0) fn();
    else this.scheduler.setTimeout(fn, ms);
    return true;
  }

  /** Outgoing: to the transport after the delay. */
  send(seat: number, bytes: Uint8Array): boolean {
    this.sent++;
    const copy = bytes.slice();
    this.hold(() => {
      this.inner.send(seat, copy);
    });
    return true;
  }

  /** Incoming (the transport's onMessage): to the match after the delay. */
  deliver(seat: number, bytes: Uint8Array): void {
    const copy = bytes.slice();
    this.hold(() => {
      this.delivered++;
      this.onMessage(seat, copy);
    });
  }
}
