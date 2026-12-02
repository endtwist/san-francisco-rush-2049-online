/**
 * The timeline host's side of its spectators (online/lib/protocol/spectate.ts), over an OnlineMatchRun: their WATCH messages, the snapshot
 * of the newest tick every peer's hash agreed on (its state is final and every racer's; spectate-snapshot.ts), then the canonical ticks
 * after it. Used where the match is simulated: the simulation worker (sim-worker.ts) or the page (online-page.ts MatchInstance).
 */
import { SpectatorFeed, isSpectatorLink } from '../../../online/lib/protocol/spectate.js';
import type { OnlineMatchRun } from './online-match-run.js';
import { makeSnapshotImage, type SnapshotCost } from './spectate-snapshot.js';

export class SpectatorService {
  readonly feed = new SpectatorFeed();
  private making = false;
  /** The snapshots made, with their cost. */
  readonly snapshots: SnapshotCost[] = [];

  constructor(private readonly log: (line: string) => void = (line) => console.log(line)) {}

  /** Whether a datagram from `from` is a spectator's (then this service takes it). */
  take(from: number, bytes: Uint8Array, now: number): boolean {
    if (!isSpectatorLink(from)) return false;
    this.feed.receive(from, bytes, now);
    return true;
  }

  drop(link: number): void {
    this.feed.drop(link);
  }

  /**
   * After a step: while this peer is the timeline host, a snapshot for the spectators that wait for one (made off the step: it is deflated
   * as a stream; one that asks before any tick is agreed waits for the first), then what each one lacks.
   */
  serve(run: OnlineMatchRun, send: (to: number, bytes: Uint8Array) => void): void {
    if (!this.feed.links.length) return;
    const session = run.net.session;
    if (session.role !== 'host') return;
    const agreed = run.snapshots.agreedTick;
    if (this.feed.snapshotWanted && !this.making && agreed !== null && agreed >= 0 && agreed <= session.log.last) {
      this.making = true;
      makeSnapshotImage(run.snapshots, agreed)
        .then((made) => {
          if (!made) return;   // the ring moved past it meanwhile: the next step tries the newer agreed tick
          this.feed.provideSnapshot(made.image);
          this.snapshots.push(made.cost);
          const c = made.cost;
          this.log(`[online] spectator snapshot of tick ${c.tick}: ${c.pieces} pieces, ${c.rawBytes} bytes, ${c.packedBytes} deflated; ` +
                   `built in ${c.buildMs.toFixed(1)} ms, deflated in ${c.deflateMs.toFixed(1)} ms`);
        })
        .catch((e) => this.log(`[online] spectator snapshot: ${e instanceof Error ? e.message : e}`))
        .finally(() => (this.making = false));
    }
    for (const o of this.feed.update(session.log, session.epoch, 0, session.timeline)) send(o.to, o.bytes);
  }

  /** For the match log. */
  summary(): Record<string, unknown> {
    return { ...this.feed.stats, links: this.feed.links.length, snapshots: this.snapshots };
  }
}
