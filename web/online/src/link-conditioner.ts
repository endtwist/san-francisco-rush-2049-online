/**
 * LinkConditioner: a test hook that makes a fast link (WebRTC over localhost) behave like a slow one, so the
 * match really predicts and rolls back. Every datagram, in either direction, is held for `delayMs` plus a
 * uniform jitter in [0, jitterMs), and dropped with probability `loss`. Jitter reorders datagrams, as the
 * unordered "rush" channel may. The randomness is a seeded generator, so a run can be repeated.
 *
 * Both ends of a link run one (every page of a test gets the same conditions). The sending end's hold is not a
 * timer on its own page: a page busy with a long frame would only send when the frame ends, which a real network
 * never does (the browser sends at once, off the page's thread). So the sender stamps the datagram with the time
 * its hold ends (8 bytes ahead of it, on the clock both pages of a local test share: performance.timeOrigin + performance.now(), not
 * Date.now, which a test may skew to stand for another machine's clock) and sends it at once;
 * the receiver adds its own hold to that time and delivers when it is reached, or at once when it has passed (a
 * busy receiver then takes it at its next free moment, as with a real network).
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

/** The stamp ahead of each datagram: the time (ms, f64) the sender's hold ends. */
const STAMP_BYTES = 8;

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
    private readonly clock: () => number = () => performance.timeOrigin + performance.now(),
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

  /** One hop's hold (ms), or null when the hop loses the datagram. */
  private hold(): number | null {
    if (this.random() < this.conditions.loss) {
      this.dropped++;
      return null;
    }
    return this.conditions.delayMs + this.random() * this.conditions.jitterMs;
  }

  /** Outgoing: stamped with the end of this hop's hold, to the transport at once. */
  send(seat: number, bytes: Uint8Array): boolean {
    this.sent++;
    const ms = this.hold();
    if (ms === null) return true;
    const framed = new Uint8Array(STAMP_BYTES + bytes.length);
    new DataView(framed.buffer).setFloat64(0, this.clock() + ms, true);
    framed.set(bytes, STAMP_BYTES);
    this.inner.send(seat, framed);
    return true;
  }

  /** Incoming (the transport's onMessage): to the match once the sender's hold and this hop's have passed. */
  deliver(seat: number, framed: Uint8Array): void {
    if (framed.length < STAMP_BYTES) return;
    const ms = this.hold();
    if (ms === null) return;
    const due = new DataView(framed.buffer, framed.byteOffset, STAMP_BYTES).getFloat64(0, true) + ms;
    const bytes = framed.slice(STAMP_BYTES);
    const handOver = () => {
      this.delivered++;
      this.onMessage(seat, bytes);
    };
    const wait = due - this.clock();
    if (wait <= 0) handOver();
    else this.scheduler.setTimeout(handOver, wait);
  }
}
