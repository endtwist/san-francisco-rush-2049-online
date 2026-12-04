/**
 * Drives N NetSessions + FakeGames over a SimNet in virtual time. Each peer has its own skewed local clock
 * and runs a "frame" every few ms: sample pad, apply rollback, simulate up to the target tick, report hashes,
 * handle notices, ship datagrams.
 */
import {
  NetSession,
  buildMigrationOrder,
  initialHostTerm,
  reportHostLost,
  resumePoint,
  type HostTermState,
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
  /**
   * The browser's setup: a star (peers have links to the host only) and the lobby as the host arbiter
   * (lib/protocol/host-term.ts). The lobby answers reports and checks after `lobbyMs`; after a host change the star's
   * links to the new host come up `relinkMs` after the lobby's signal.
   */
  lobby?: {
    lobbyMs?: number;
    relinkMs?: number;
    lateRelink?: Record<number, number>;
    /**
     * The lobby sees the hosts' pages (lib/server/rooms.ts hostLiveMs): a reported host still running (alive, not frozen; a partition
     * cuts its links, not its page's lobby calls) is live, and the reports against it need every other human.
     */
    seesHosts?: boolean;
    /** Seats whose mailbox never gets the lobby's 'host' signal (it expired, the page was starved): they learn the term otherwise. */
    deaf?: number[];
  };
}

/** The lobby of a simulated star match: the host term, and when the star's links go to its host. */
export interface SimLobby {
  term: HostTermState;
  /** The host the star's links go to now (null: no links, between a host change and the relink). */
  starHost: number | null;
  lobbyMs: number;
  relinkMs: number;
  /** Extra time a seat's link to a new host takes to come up (a slow re-signal). */
  lateRelink: Record<number, number>;
  /** When each seat's link to the star's host is up (sim time). */
  linkUpAt: Map<number, number>;
  reports: number;
  seesHosts: boolean;
  deaf: Set<number>;
}

export class MatchSim<G extends SimGame = FakeGame> {
  readonly net: SimNet;
  readonly peers: SimPeer<G>[] = [];
  readonly match: MatchInfo;
  now = 0;
  private frameMs: number;
  private pad: (peer: SimPeer<G>, tick: number) => number;
  private hooks: { at: number; fn: () => void; done: boolean }[] = [];
  readonly lobby: SimLobby | null = null;
  /** Seats whose tab is frozen until the given time: no frames, and their datagrams wait in `held`. */
  private frozenUntil = new Map<number, number>();
  private held = new Map<number, { from: number; bytes: Uint8Array }[]>();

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
    if (opts.lobby) {
      const lobby: SimLobby = {
        term: initialHostTerm(this.match.hostSeat),
        starHost: this.match.hostSeat,
        lobbyMs: opts.lobby.lobbyMs ?? 60,
        relinkMs: opts.lobby.relinkMs ?? 1500,
        lateRelink: opts.lobby.lateRelink ?? {},
        linkUpAt: new Map(),
        reports: 0,
        seesHosts: opts.lobby.seesHosts ?? false,
        deaf: new Set(opts.lobby.deaf ?? []),
      };
      this.lobby = lobby;
      this.net.linkAllowed = (from, to, now) => {
        const h = lobby.starHost;
        if (h === null || (from !== h && to !== h)) return false;
        return now >= (lobby.linkUpAt.get(from === h ? to : from) ?? 0);
      };
      opts = { ...opts, config: { hostArbiter: 'lobby', gatherTimeoutMs: 4000, ...opts.config } };
    }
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
        if (!p || !p.alive) return;
        if (this.frozenUntil.has(to)) this.held.get(to)!.push({ from, bytes });
        else p.session.receive(from, bytes, this.now + p.skew);
      });
      for (const [seat, until] of this.frozenUntil)
        if (this.now >= until) {
          this.frozenUntil.delete(seat);
          const p = this.peers[seat];
          for (const d of this.held.get(seat)!) p.session.receive(d.from, d.bytes, this.now + p.skew);
          this.held.delete(seat);
        }
      for (const p of this.peers) if (p && p.alive && !this.frozenUntil.has(p.seat)) this.frame(p);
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
      if (this.lobby && (n.type === 'host-silent' || n.type === 'host-check')) this.askLobby(p, n);
      if (n.type === 'desync' && n.self) {
        p.game.reset();
        s.resetSim();
      }
    }
    for (const o of s.update(local)) this.net.send(p.seat, o.to, o.bytes, this.now);
  }

  /** A report or a check reaches the lobby after lobbyMs; its answer comes back after as long again. */
  private askLobby(p: SimPeer<G>, n: Notice) {
    const lobby = this.lobby!;
    const sentAt = this.now;
    this.at(sentAt + lobby.lobbyMs, () => {
      if (n.type === 'host-silent') {
        lobby.reports++;
        const host = this.peers[n.seat];
        const hostLive = lobby.seesHosts && !!host && host.alive && !this.frozenUntil.has(n.seat);
        const r = reportHostLost(
          lobby.term,
          { seat: p.seat, term: n.epoch, hostSeat: n.seat, humans: n.humans, next: n.next },
          this.match.migrationOrder,
          this.now,
          hostLive,
        );
        lobby.term = r.state;
        if (r.changed) this.hostChanged();
        else if (r.resumeRaised) this.signalTerm();
      }
      const { term, hostSeat } = lobby.term;
      const resumeAt = resumePoint(lobby.term);
      this.at(this.now + lobby.lobbyMs, () => {
        if (!p.alive) return;
        if (n.type === 'host-check') p.session.confirmHost(hostSeat, term, this.now + p.skew, resumeAt);
        else p.session.lobbyHost(hostSeat, term, this.now + p.skew, resumeAt);
      });
    });
  }

  /** The lobby's signal to every member: the new host's term; the star moves to it relinkMs later. */
  private hostChanged() {
    const lobby = this.lobby!;
    const { term, hostSeat } = lobby.term;
    lobby.starHost = null;
    this.signalTerm();
    for (const q of this.livePeers())
      lobby.linkUpAt.set(q.seat, this.now + lobby.relinkMs + (lobby.lateRelink[q.seat] ?? 0));
    this.at(this.now + lobby.relinkMs, () => {
      if (lobby.term.term === term) lobby.starHost = hostSeat;
    });
  }

  /** The lobby's 'host' message to every member (the term, its host and its resume point), lobbyMs later. */
  private signalTerm() {
    const lobby = this.lobby!;
    const { term, hostSeat } = lobby.term;
    const resumeAt = resumePoint(lobby.term);
    this.at(this.now + lobby.lobbyMs, () => {
      for (const q of this.livePeers())
        if (!this.frozenUntil.has(q.seat) && !lobby.deaf.has(q.seat))
          q.session.lobbyHost(hostSeat, term, this.now + q.skew, resumeAt);
    });
  }

  /** The tab stops running for `ms` (a busy or suspended page): datagrams to it wait and arrive when it wakes. */
  freeze(seat: number, ms: number): void {
    this.frozenUntil.set(seat, this.now + ms);
    this.held.set(seat, []);
    // the lobby's signal reaches a frozen tab when it wakes (its mailbox keeps it)
    if (this.lobby) {
      this.at(this.now + ms + 1, () => {
        const q = this.peers[seat];
        const t = this.lobby!.term;
        if (q.alive && !this.lobby!.deaf.has(seat))
          q.session.lobbyHost(t.hostSeat, t.term, this.now + q.skew, resumePoint(t));
      });
    }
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
