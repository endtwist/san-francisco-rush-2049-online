/**
 * Drives N NetSessions + FakeGames over a SimNet in virtual time. Each peer has its own skewed local clock
 * and runs a "frame" every few ms: sample pad, apply rollback, simulate up to the target tick, report hashes,
 * handle notices, ship datagrams.
 */
import {
  NetSession,
  buildMigrationOrder,
  type MatchInfo,
  type Notice,
  type ProtocolConfig,
  type SeatKind,
} from '../../lib/protocol/index.js';
import { FakeGame, fakePad } from './fake-game.js';
import type { TickInputs } from '../../lib/protocol/index.js';

/** What a peer's game does for the protocol (FakeGame here; the native game in test/native). */
export interface SimGame {
  /** The last simulated tick, -1 before tick 0. */
  readonly tick: number;
  step(ti: TickInputs): void;
  /** Restore the state before tick t (after t-1). */
  restore(t: number): void;
  /** Re-sync: back to the match start. */
  reset(): void;
  hashAfter(t: number): bigint;
}
import { SimNet, mulberry32 } from './network.js';

export interface SimPeer<G extends SimGame = FakeGame> {
  seat: number;
  session: NetSession;
  game: G;
  skew: number;
  alive: boolean;
  notices: Notice[];
}

export interface SimOptions<G extends SimGame = FakeGame> {
  seats: number;
  seed: number;
  aiTakeover?: boolean;
  seatKinds?: SeatKind[];
  startMs?: number;
  frameMs?: number;
  config?: Partial<ProtocolConfig>;
  net?: ConstructorParameters<typeof SimNet>[2];
  /** Use this match (e.g. built from a lobby server match request) instead of an all-human one. */
  match?: MatchInfo;
  /** The game of each peer (default: a FakeGame). */
  makeGame?: (seat: number) => G;
  /** The local pad a peer samples at a tick (default: fakePad). */
  pad?: (peer: SimPeer<G>, tick: number) => number;
}

export class MatchSim<G extends SimGame = FakeGame> {
  readonly net: SimNet;
  readonly peers: SimPeer<G>[] = [];
  readonly match: MatchInfo;
  now = 0;
  private frameMs: number;
  private pad: (peer: SimPeer<G>, tick: number) => number;
  private hooks: { at: number; fn: () => void; done: boolean }[] = [];

  constructor(opts: SimOptions<G>) {
    const kinds: SeatKind[] =
      opts.match?.seatKinds ?? opts.seatKinds ?? Array.from({ length: opts.seats }, () => 'human');
    this.match = opts.match ?? {
      matchId: 'sim',
      seatCount: opts.seats,
      seatKinds: kinds,
      hostSeat: 0,
      migrationOrder: buildMigrationOrder(kinds, 0),
      aiTakeover: opts.aiTakeover ?? true,
      startMs: opts.startMs ?? 1500,
    };
    this.net = new SimNet(opts.seats, opts.seed, opts.net);
    this.frameMs = opts.frameMs ?? 4;
    this.pad = opts.pad ?? ((p, t) => fakePad(p.seat, t));
    const rng = mulberry32(opts.seed ^ 0x5eed);
    for (let s = 0; s < opts.seats; s++) {
      if (kinds[s] !== 'human') continue;
      const skew = s === this.match.hostSeat ? 0 : Math.round((rng() * 2 - 1) * 400); // local clock = sim time + skew
      this.peers[s] = {
        seat: s,
        skew,
        alive: true,
        notices: [],
        game: opts.makeGame ? opts.makeGame(s) : (new FakeGame() as unknown as G),
        session: new NetSession({ match: this.match, seat: s, now: skew, config: opts.config }),
      };
    }
  }

  /** Run fn once when the sim time reaches `atMs`. */
  at(atMs: number, fn: () => void): void {
    this.hooks.push({ at: atMs, fn, done: false });
  }

  /** Sim time at which tick t starts on the original host's clock. */
  tickTime(t: number): number {
    return this.match.startMs + t * (1000 / 60);
  }

  livePeers(): SimPeer<G>[] {
    return this.peers.filter((p) => p && p.alive);
  }

  run(untilMs: number): void {
    while (this.now < untilMs) {
      this.now += this.frameMs;
      for (const h of this.hooks)
        if (!h.done && this.now >= h.at) {
          h.done = true;
          h.fn();
        }
      this.net.deliver(this.now, (from, to, bytes) => {
        const p = this.peers[to];
        if (p && p.alive) p.session.receive(from, bytes, this.now + p.skew);
      });
      for (const p of this.peers) if (p && p.alive) this.frame(p);
    }
  }

  private frame(p: SimPeer<G>) {
    const s = p.session;
    const local = this.now + p.skew;
    const tickNow = s.currentTick(local);
    s.setLocalInput(this.pad(p, tickNow), local);
    const rb = s.takeRollback();
    if (rb !== null && rb <= p.game.tick) p.game.restore(rb);
    const target = s.targetTick(local);
    for (let t = p.game.tick + 1; t <= target; t++) p.game.step(s.inputsFor(t));
    for (const t of s.hashDue()) s.submitHash(t, p.game.hashAfter(t), local);
    for (const n of s.drainNotices()) {
      p.notices.push(n);
      if (n.type === 'desync' && n.self) {
        p.game.reset();
        s.resetSim();
      }
    }
    for (const o of s.update(local)) this.net.send(p.seat, o.to, o.bytes, this.now);
  }

  /** The browser tab closes: no more frames, nothing in or out. */
  kill(seat: number): void {
    this.peers[seat].alive = false;
    this.net.down.add(seat);
  }
  /** Network partition (the tab keeps running). */
  partition(seat: number, on: boolean): void {
    if (on) this.net.down.add(seat);
    else this.net.down.delete(seat);
  }
}
