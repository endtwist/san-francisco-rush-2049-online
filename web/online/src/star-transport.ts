/**
 * StarTransport: the match's data channels in the star topology (plans/online.md). The room host's browser
 * opens one RTCPeerConnection per other human seat and offers; every other peer answers the host and talks
 * only to it. Each connection carries one data channel "rush", unordered with maxRetransmits 0: the protocol
 * library does its own redundancy and retransmission, so a late datagram is worth nothing.
 *
 * Offers, answers and ICE candidates go through the lobby's signal mailboxes (SignalChannel). Candidates that
 * arrive before the remote description are queued. The RTCPeerConnection is made by an injected factory, so
 * tests (and Node) can supply their own.
 *
 * Spectators (online/lib/protocol/spectate.ts): a room member with no seat in the match offers the host a link of its own (its offer's data
 * is {watch: matchId, sdp}). The host answers it as a spectator link, id SPECTATOR_LINK_BASE and up: its data channel is the spectator's,
 * reliable and ordered (WATCH_CHANNEL_INIT). A spectator link is never offered again by the host (the spectator offers again itself) and
 * goes with every other link when the star moves.
 *
 * Host migration: the lobby's 'host' message (a new host term, lib/protocol/host-term.ts) arrives in the same mailbox,
 * ahead of the new host's offers. The star then moves to the new host (setHost): every link closes, the new host offers
 * to every other human seat, the others answer it. An offer from a seat that is not (yet) the host waits for that.
 */
import type { HostTermSignal, IceServer, SignalMessage } from './lobby-client.js';
import { LOBBY_SENDER } from '../../../online/lib/protocol/host-term.js';
import { SPECTATOR_LINK_BASE } from '../../../online/lib/protocol/spectate.js';
import type { SignalChannel } from './signalling.js';

export const CHANNEL_LABEL = 'rush';
export const CHANNEL_INIT = { ordered: false, maxRetransmits: 0 } as const;
/** A spectator's link (watch-link.ts): reliable and ordered (a snapshot is large, and a spectator plays behind the newest tick anyway). */
export const WATCH_CHANNEL_LABEL = 'watch';
/**
 * A datagram for the "rush" channel is dropped, not queued, while the channel already holds this many bytes unsent (bufferedAmount:
 * the link is congested). Every INPUT carries the last inputRedundancy inputs and every CANON the unacknowledged ticks, so the next
 * datagram says what this one did: queued, it would only wait in line and make every later one late as well.
 */
export const MAX_UNSENT_BYTES = 8 * 1024;
/** Whether to drop a datagram for this channel now (MAX_UNSENT_BYTES; the "rush" channel only: a spectator's is reliable). */
export function congested(channel: { label?: string; bufferedAmount?: number }): boolean {
  return channel.label === CHANNEL_LABEL && (channel.bufferedAmount ?? 0) > MAX_UNSENT_BYTES;
}
export const WATCH_CHANNEL_INIT = { ordered: true } as const;

/** A spectator's offer (the 'offer' signal's data): the match it would watch, and its session description. */
export interface WatchOffer {
  watch: string;
  sdp: RTCSessionDescriptionInit;
}

/** The subset of RTCDataChannel the transport uses. */
export interface DataChannelLike {
  readonly readyState: string;
  readonly label?: string;
  readonly bufferedAmount?: number;
  binaryType: string;
  send(data: Uint8Array): void;
  close(): void;
  onopen: (() => void) | null;
  onclose: (() => void) | null;
  onmessage: ((ev: { data: unknown }) => void) | null;
}

export interface IceCandidateLike {
  toJSON(): RTCIceCandidateInit;
}

/** The subset of RTCPeerConnection the transport uses. */
export interface PeerConnectionLike {
  readonly connectionState: string;
  createDataChannel(label: string, init: { ordered: boolean; maxRetransmits?: number }): DataChannelLike;
  createOffer(): Promise<RTCSessionDescriptionInit>;
  createAnswer(): Promise<RTCSessionDescriptionInit>;
  setLocalDescription(d: RTCSessionDescriptionInit): Promise<void>;
  setRemoteDescription(d: RTCSessionDescriptionInit): Promise<void>;
  addIceCandidate(c: RTCIceCandidateInit): Promise<void>;
  onicecandidate: ((ev: { candidate: IceCandidateLike | null }) => void) | null;
  ondatachannel: ((ev: { channel: DataChannelLike }) => void) | null;
  onconnectionstatechange: (() => void) | null;
  close(): void;
  /** The WebRTC stats report (absent in the tests' fake): the selected candidate pair, for linkPath. */
  getStats?(): Promise<Map<string, Record<string, unknown>> | { forEach(cb: (v: Record<string, unknown>) => void): void }>;
}

/** The path a link's datagrams take (StarTransport.linkPath): the selected candidate pair's local and remote candidate types
 *  ('host', 'srflx', 'prflx' or 'relay'; a relay on either side means the TURN server carries them) and its round trip. */
export interface LinkPath {
  local: string;
  remote: string;
  relayed: boolean;
  /** The pair's current round trip (ms), from the ICE consent checks; null when the browser does not report it. */
  rttMs: number | null;
  protocol: string;
}

export type PeerConnectionFactory = (config: { iceServers: IceServer[]; iceTransportPolicy?: 'all' | 'relay' }) => PeerConnectionLike;

export const browserPeerConnection: PeerConnectionFactory = (config) =>
  new globalThis.RTCPeerConnection(config) as unknown as PeerConnectionLike;

export type LinkState = 'new' | 'connecting' | 'open' | 'closed';

export interface SeatPlayer {
  seat: number;
  playerId: string;
}

export interface StarTransportOptions {
  signal: SignalChannel;
  selfSeat: number;
  hostSeat: number;
  /** Every human seat of the match, this one included. */
  players: SeatPlayer[];
  iceServers: IceServer[];
  /** 'relay': TURN relay candidates only (tests: RUSH_ICE=relay, the path a strict NAT forces). Default: every candidate. */
  iceTransportPolicy?: 'all' | 'relay';
  peerConnection?: PeerConnectionFactory;
  onMessage: (seat: number, bytes: Uint8Array) => void;
  /** A link's state changed; `reason` says why a link closed. */
  onLinkState?: (seat: number, state: LinkState, reason?: string) => void;
  /** The match these links are for: the lobby's host terms of other matches are ignored. */
  matchId?: string;
  /** The lobby moved the host term (the star has already moved to the new host). */
  onHostTerm?: (term: HostTermSignal) => void;
  /**
   * A new link's data channel, before this transport takes it: true when the caller took it over (transferred it to the worker that
   * runs the match, which then sends and receives on it itself and reports its state with channelState); false: this transport keeps it.
   */
  adoptChannel?: (seat: number, channel: DataChannelLike, linkId: number) => boolean;
}

interface Link {
  seat: number;
  playerId: string;
  pc: PeerConnectionLike;
  channel: DataChannelLike | null;
  /** The channel was taken over by its owner (adoptChannel): its state comes from channelState, named by the link's id. */
  adopted?: boolean;
  id?: number;
  state: LinkState;
  remoteSet: boolean;
  /** Remote candidates waiting for the remote description. */
  pendingIce: RTCIceCandidateInit[];
  /** Local candidates waiting until the offer or answer has been posted (they must not overtake it). */
  outgoingIce: { kind: 'ice' | 'ice-done'; data: string }[] | null;
  /** This side closed it on purpose (a host move, a new offer, bye, the end): its close is no loss to repair. */
  ending: boolean;
  /** A spectator's link (id SPECTATOR_LINK_BASE and up): the spectator offered it, and offers again itself when it is lost. */
  watcher?: boolean;
  /** When it was made (Date.now()). */
  madeAt: number;
}

/** A link the host did not close on purpose (its data channel or its connection died) is offered again this long after. */
export const RELINK_DELAY_MS = 1000;
/**
 * A peer that cannot hear its host while the lobby still sees the host (the host-lost report's hostLive) asks the host for a new
 * link ('restart'), at most this often; the host offers one unless its link to that peer is younger than this.
 */
export const RESTART_MIN_MS = 4000;
/** The longest one signal may hold the queue of signals (an offer's answer takes a few ms; a closed connection's never settles). */
export const SIGNAL_STEP_MS = 10000;
/** ... and a link still connecting is left this long (a starved page takes seconds to signal; replacing it would start ICE over). */
export const RESTART_CONNECTING_MS = 20000;

export class StarTransport {
  private linkSerial = 0;
  private readonly links = new Map<number, Link>();
  private readonly seatOfPlayer = new Map<string, number>();
  private readonly factory: PeerConnectionFactory;
  private closed = false;
  /** Signals are handled one at a time, in arrival order (an ICE candidate must not overtake its offer). */
  private signalQueue: Promise<void> = Promise.resolve();
  private readonly earlyIce = new Map<number, RTCIceCandidateInit[]>();
  /** Offers from a seat that is not the host: kept (the newest per seat) until the lobby's term makes it the host. */
  private readonly offersWaiting = new Map<number, SignalMessage>();
  private hostSeat: number;
  /** Signalling or WebRTC errors seen (they do not stop the other links). */
  readonly errors: string[] = [];
  /** Datagrams dropped for a congested channel (MAX_UNSENT_BYTES). */
  dropped = 0;
  /** Links offered again after they were lost (RELINK_DELAY_MS). */
  relinks = 0;
  /** Spectators' links answered so far (each one's id is SPECTATOR_LINK_BASE + its serial). */
  private watcherSerial = 0;
  /** The spectator link of each room member watching, by player id. */
  private readonly watcherOf = new Map<string, number>();

  constructor(private readonly opts: StarTransportOptions) {
    this.factory = opts.peerConnection ?? browserPeerConnection;
    this.hostSeat = opts.hostSeat;
    for (const p of opts.players) this.seatOfPlayer.set(p.playerId, p.seat);
  }

  get isHost(): boolean {
    return this.opts.selfSeat === this.hostSeat;
  }

  /** The seat the star is around now. */
  get host(): number {
    return this.hostSeat;
  }

  /** The seats this peer has a link to: every other human for the host, the host for a peer. */
  remoteSeats(): number[] {
    const { players, selfSeat } = this.opts;
    if (this.isHost) return players.map((p) => p.seat).filter((s) => s !== selfSeat);
    return [this.hostSeat];
  }

  /**
   * Move the star to `seat` (a new host term): every link closes; as the new host, offer to every other human seat;
   * as a peer, answer the new host's offer (one that came early is taken now). The same host again changes nothing.
   */
  setHost(seat: number): void {
    if (this.closed || seat === this.hostSeat) return;
    this.hostSeat = seat;
    for (const l of this.links.values()) {
      l.ending = true;
      l.channel?.close();
      l.pc.close();
      this.setState(l, 'closed', `host moved to seat ${seat}`);
    }
    this.links.clear();
    this.watcherOf.clear();   // the spectators offer the new host themselves
    for (const s of [...this.earlyIce.keys()]) if (s !== seat) this.earlyIce.delete(s);
    if (this.isHost) {
      this.offersWaiting.clear();
      for (const s of this.remoteSeats())
        this.offerTo(s).catch((e: Error) => this.errors.push(`offer to ${s}: ${e.message}`));
      return;
    }
    const early = this.offersWaiting.get(seat);
    this.offersWaiting.clear();
    if (early) this.signalQueue = this.signalQueue.then(() => this.onSignal(early));
  }

  async start(): Promise<void> {
    this.opts.signal.start((m) => {
      this.signalQueue = this.signalQueue.then(() => this.onSignal(m));
    });
    if (!this.isHost) return; // peers wait for the host's offer
    await Promise.all(this.remoteSeats().map((seat) => this.offerTo(seat)));
  }

  send(seat: number, bytes: Uint8Array): boolean {
    const l = this.links.get(seat);
    if (!l?.channel || l.state !== 'open') return false;
    if (congested(l.channel)) {
      this.dropped++;
      return false;
    }
    try {
      l.channel.send(bytes);
      return true;
    } catch (e) {
      this.errors.push(`send to ${seat}: ${(e as Error).message}`);
      return false;
    }
  }

  /** An adopted channel's state, from its owner: open, or closed (a loss, as a closed channel of this transport's own). */
  channelState(seat: number, linkId: number, state: 'open' | 'closed'): void {
    const l = this.links.get(seat);
    if (!l?.adopted || l.id !== linkId) return;   // a link replaced since: its old channel's news is no longer this seat's
    if (state === 'open') this.setState(l, 'open');
    else this.lost(l, 'data channel closed');
  }

  linkState(seat: number): LinkState {
    return this.links.get(seat)?.state ?? 'new';
  }

  /** The selected candidate pair of the link to `seat` (getStats), or null (no link, no stats, no pair selected yet). */
  async linkPath(seat: number): Promise<LinkPath | null> {
    const pc = this.links.get(seat)?.pc;
    if (!pc?.getStats) return null;
    const byId = new Map<string, Record<string, unknown>>();
    (await pc.getStats()).forEach((v: Record<string, unknown>) => byId.set(String(v.id), v));
    let pair: Record<string, unknown> | undefined;
    for (const v of byId.values()) if (v.type === 'transport' && v.selectedCandidatePairId) pair = byId.get(String(v.selectedCandidatePairId));
    // Firefox has no transport stats: its pair says selected
    if (!pair) for (const v of byId.values()) if (v.type === 'candidate-pair' && (v.selected === true || (v.nominated === true && v.state === 'succeeded'))) pair = v;
    if (!pair) return null;
    const local = byId.get(String(pair.localCandidateId)), remote = byId.get(String(pair.remoteCandidateId));
    const typeOf = (c: Record<string, unknown> | undefined) => String(c?.candidateType ?? '?');
    const rtt = typeof pair.currentRoundTripTime === 'number' ? Math.round(pair.currentRoundTripTime * 1000) : null;
    return {
      local: typeOf(local),
      remote: typeOf(remote),
      relayed: typeOf(local) === 'relay' || typeOf(remote) === 'relay',
      rttMs: rtt,
      protocol: String(local?.protocol ?? '?'),
    };
  }

  async close(): Promise<void> {
    if (this.closed) return;
    this.closed = true;
    await Promise.all(
      [...this.links.values()].map((l) =>
        this.opts.signal.send(l.playerId, 'bye', '').catch(() => undefined),
      ),
    );
    for (const l of this.links.values()) {
      l.ending = true;
      l.channel?.close();
      l.pc.close();
      this.setState(l, 'closed');
    }
    await this.opts.signal.stop();
  }

  // ------------------------------------------------------------------ internals

  private playerOf(seat: number): string {
    const p = this.opts.players.find((x) => x.seat === seat);
    if (!p) throw new Error(`seat ${seat} is not a human seat of this match`);
    return p.playerId;
  }

  private newLink(seat: number, watcherPlayer?: string): Link {
    const pc = this.factory({ iceServers: this.opts.iceServers, ...(this.opts.iceTransportPolicy ? { iceTransportPolicy: this.opts.iceTransportPolicy } : {}) });
    const early = this.earlyIce.get(seat) ?? [];
    this.earlyIce.delete(seat);
    const link: Link = {
      seat,
      playerId: watcherPlayer ?? this.playerOf(seat),
      watcher: watcherPlayer !== undefined,
      pc,
      channel: null,
      state: 'connecting',
      remoteSet: false,
      pendingIce: early,
      outgoingIce: [],
      ending: false,
      madeAt: Date.now(),
    };
    pc.onicecandidate = (ev) => {
      const msg = {
        kind: ev.candidate ? ('ice' as const) : ('ice-done' as const),
        data: ev.candidate ? JSON.stringify(ev.candidate.toJSON()) : '',
      };
      if (link.outgoingIce) link.outgoingIce.push(msg);
      else this.sendIce(link, msg);
    };
    pc.onconnectionstatechange = () => {
      if (pc.connectionState === 'failed' || pc.connectionState === 'closed')
        this.lost(link, `connection ${pc.connectionState}`);
    };
    pc.ondatachannel = (ev) => this.attach(link, ev.channel);
    this.links.set(seat, link);
    this.opts.onLinkState?.(seat, 'connecting');
    return link;
  }

  private sendIce(link: Link, msg: { kind: 'ice' | 'ice-done'; data: string }) {
    this.opts.signal
      .send(link.playerId, msg.kind, msg.data)
      .catch((e: Error) => this.errors.push(`${msg.kind}: ${e.message}`));
  }

  /** The offer or answer is posted: the candidates gathered meanwhile follow it. */
  private descriptionSent(link: Link) {
    const queued = link.outgoingIce ?? [];
    link.outgoingIce = null;
    for (const m of queued) this.sendIce(link, m);
  }

  private attach(link: Link, channel: DataChannelLike) {
    link.id = ++this.linkSerial;
    if (this.opts.adoptChannel?.(link.seat, channel, link.id)) {
      link.channel = null;   // its owner sends on it; this transport keeps the connection, the signalling and the relinks
      link.adopted = true;
      return;
    }
    link.adopted = false;
    link.channel = channel;
    channel.binaryType = 'arraybuffer';
    channel.onopen = () => this.setState(link, 'open');
    channel.onclose = () => this.lost(link, 'data channel closed');
    channel.onmessage = (ev) => {
      const bytes = toBytes(ev.data);
      if (bytes) this.opts.onMessage(link.seat, bytes);
    };
    if (channel.readyState === 'open') this.setState(link, 'open');
  }

  /**
   * A link closed. Unless this side closed it on purpose, it is a loss (the remote tab's channel or connection died, an ICE
   * failure): the host offers that seat a new link RELINK_DELAY_MS later, if the star still has the same host and no newer link
   * to it; the peer takes the new offer as it takes any (replacing the dead link). The session resyncs over it by itself.
   */
  private lost(link: Link, reason: string) {
    this.setState(link, 'closed', reason);
    if (link.watcher) {   // the spectator offers again itself
      if (link.ending) return;
      link.ending = true;
      link.pc.close();
      if (this.links.get(link.seat) === link) this.links.delete(link.seat);
      if (this.watcherOf.get(link.playerId) === link.seat) this.watcherOf.delete(link.playerId);
      return;
    }
    if (link.ending || this.closed || !this.isHost) return;
    link.ending = true;
    link.pc.close();
    this.relinkLater(link, this.hostSeat);
  }

  /**
   * The host offers `link`'s seat a new link RELINK_DELAY_MS from now, unless the star moved or a newer link to that seat came first;
   * an offer that could not be posted (the lobby unreachable for a moment) is tried again the same way.
   */
  private relinkLater(link: Link, host: number) {
    setTimeout(() => {
      if (this.closed || this.hostSeat !== host || !this.isHost || this.links.get(link.seat) !== link) return;
      this.relinks++;
      this.offerTo(link.seat).catch((e: Error) => {
        this.errors.push(`offer again to ${link.seat}: ${e.message}`);
        const failed = this.links.get(link.seat);
        if (failed && failed !== link && !failed.ending) {
          failed.ending = true;
          failed.pc.close();
          this.relinkLater(failed, host);
        }
      });
    }, RELINK_DELAY_MS);
  }

  /**
   * A peer: ask the host for a new link (a 'restart' signal). The lobby still sees the host while this peer hears nothing from it, so
   * the link is the likelier fault (the host-lost report's hostLive answer). At most once per RESTART_MIN_MS, and not while its link is
   * open (the host's datagrams may be late, not lost) or still connecting.
   */
  askForLink(): void {
    if (this.closed || this.isHost) return;
    const link = this.links.get(this.hostSeat);
    if (link && (link.state === 'open' || (link.state === 'connecting' && Date.now() - link.madeAt < RESTART_CONNECTING_MS))) return;
    const now = Date.now();
    if (now - this.lastLinkAsk < RESTART_MIN_MS) return;
    this.lastLinkAsk = now;
    const host = this.hostSeat;
    this.opts.signal
      .send(this.playerOf(host), 'restart', '')
      .catch((e: Error) => this.errors.push(`restart to ${host}: ${e.message}`));
  }
  private lastLinkAsk = -Infinity;

  /**
   * The host: a peer asked for a new link. Its link is replaced unless it is younger than RESTART_MIN_MS (RESTART_CONNECTING_MS while it
   * is still connecting).
   */
  private relinkOnRequest(seat: number) {
    if (!this.isHost || this.closed) return;
    const old = this.links.get(seat);
    if (old && Date.now() - old.madeAt < (old.state === 'connecting' ? RESTART_CONNECTING_MS : RESTART_MIN_MS)) return;
    if (old) {
      old.ending = true;
      this.setState(old, 'closed', 'the peer asked for a new link');
      old.channel?.close();
      old.pc.close();
    }
    this.relinks++;
    this.offerTo(seat).catch((e: Error) => this.errors.push(`offer on request to ${seat}: ${e.message}`));
  }

  private setState(link: Link, state: LinkState, reason?: string) {
    if (link.state === state) return;
    link.state = state;
    this.opts.onLinkState?.(link.seat, state, reason);
  }

  private async offerTo(seat: number) {
    const link = this.newLink(seat);
    this.attach(link, link.pc.createDataChannel(CHANNEL_LABEL, CHANNEL_INIT));
    const offer = await link.pc.createOffer();
    await link.pc.setLocalDescription(offer);
    await this.opts.signal.send(link.playerId, 'offer', JSON.stringify(offer));
    this.descriptionSent(link);
  }

  /** For the logs: the signal being handled now (a queue held by one shows here), and how many were handled. */
  describe(): string {
    const links = [...this.links.values()].map((l) => `${l.seat}:${l.state}`).join(' ');
    return `host ${this.hostSeat}, links [${links}], offers waiting [${[...this.offersWaiting.keys()].join(' ')}], ` +
      `signals handled ${this.signalsHandled}${this.signalNow ? `, handling ${this.signalNow}` : ''}`;
  }
  private signalsHandled = 0;
  private signalNow = '';

  private async onSignal(m: SignalMessage) {
    this.signalNow = `${m.kind} from ${m.fromSeat}`;
    let timer: ReturnType<typeof setTimeout> | undefined;
    try {
      // a peer connection's operation queued while it closes never settles (WebRTC's operations chain): one such signal held every
      // later one (the next host's offers too) for good, so a signal gets SIGNAL_STEP_MS and the queue goes on
      await Promise.race([
        this.handleSignal(m),
        new Promise<void>((resolve) => {
          timer = setTimeout(() => {
            this.errors.push(`${m.kind} from seat ${m.fromSeat}: not done in ${SIGNAL_STEP_MS} ms`);
            resolve();
          }, SIGNAL_STEP_MS);
        }),
      ]);
    } finally {
      clearTimeout(timer);
      this.signalNow = '';
      this.signalsHandled++;
    }
  }

  private async handleSignal(m: SignalMessage) {
    if (this.closed) return;
    if (m.from === LOBBY_SENDER) {
      if (m.kind === 'host') this.onHostTerm(m);
      return;
    }
    const seat = this.seatOfPlayer.get(m.from);
    if (seat === undefined) {
      await this.onWatcherSignal(m); // not a human of this match: a spectator's, or nothing
      return;
    }
    try {
      switch (m.kind) {
        case 'offer': {
          if (seat !== this.hostSeat) {
            // only the host offers: a new host whose term has not reached us yet (this page may be the host it replaced)
            this.offersWaiting.set(seat, m);
            return;
          }
          if (this.isHost) return;
          const old = this.links.get(seat);
          if (old) {
            old.ending = true;
            this.setState(old, 'closed', 'replaced by a new offer');
            old.pc.close();
          }
          const link = this.newLink(seat);
          await link.pc.setRemoteDescription(JSON.parse(m.data) as RTCSessionDescriptionInit);
          await this.remoteReady(link);
          const answer = await link.pc.createAnswer();
          await link.pc.setLocalDescription(answer);
          await this.opts.signal.send(link.playerId, 'answer', JSON.stringify(answer));
          this.descriptionSent(link);
          break;
        }
        case 'answer': {
          const link = this.links.get(seat);
          if (!link || link.ending || !this.isHost) return;
          await link.pc.setRemoteDescription(JSON.parse(m.data) as RTCSessionDescriptionInit);
          await this.remoteReady(link);
          break;
        }
        case 'ice': {
          const link = this.links.get(seat);
          const c = JSON.parse(m.data) as RTCIceCandidateInit;
          if (!link) {
            // before the offer that makes the link (a peer only links on the host's offer)
            this.earlyIce.set(seat, [...(this.earlyIce.get(seat) ?? []), c]);
            return;
          }
          if (link.ending) return;   // a closed link's: its connection takes nothing more
          if (link.remoteSet) await link.pc.addIceCandidate(c);
          else link.pendingIce.push(c);
          break;
        }
        case 'bye': {
          const link = this.links.get(seat);
          if (!link) return;
          link.ending = true;
          link.channel?.close();
          link.pc.close();
          this.setState(link, 'closed', 'bye');
          break;
        }
        case 'restart':
          this.relinkOnRequest(seat);
          break;
        default:
          break; // ice-done: nothing to do
      }
    } catch (e) {
      this.errors.push(`${m.kind} from seat ${seat}: ${(e as Error).message}`);
    }
  }

  /**
   * A signal from a room member with no seat in this match: as the host, a spectator's offer is answered with a spectator link (ids
   * SPECTATOR_LINK_BASE and up), its candidates go to that link, its bye closes it. Anything else is not this star's.
   */
  private async onWatcherSignal(m: SignalMessage) {
    const id = this.watcherOf.get(m.from);
    try {
      switch (m.kind) {
        case 'offer': {
          if (!this.isHost) return; // the spectator follows the lobby's host term and offers the new host
          let offer: WatchOffer;
          try {
            offer = JSON.parse(m.data) as WatchOffer;
          } catch {
            return;
          }
          if (typeof offer?.watch !== 'string' || !offer.sdp || (this.opts.matchId !== undefined && offer.watch !== this.opts.matchId)) return;
          if (id !== undefined) this.dropWatcher(id, 'replaced by a new offer');
          const link = this.newLink(SPECTATOR_LINK_BASE + ++this.watcherSerial, m.from);
          this.watcherOf.set(m.from, link.seat);
          await link.pc.setRemoteDescription(offer.sdp);
          await this.remoteReady(link);
          const answer = await link.pc.createAnswer();
          await link.pc.setLocalDescription(answer);
          await this.opts.signal.send(link.playerId, 'answer', JSON.stringify(answer));
          this.descriptionSent(link);
          break;
        }
        case 'ice': {
          const link = id !== undefined ? this.links.get(id) : undefined;
          if (!link) return;
          const c = JSON.parse(m.data) as RTCIceCandidateInit;
          if (link.remoteSet) await link.pc.addIceCandidate(c);
          else link.pendingIce.push(c);
          break;
        }
        case 'bye':
          if (id !== undefined) this.dropWatcher(id, 'bye');
          break;
        default:
          break;
      }
    } catch (e) {
      this.errors.push(`${m.kind} from spectator ${m.from}: ${(e as Error).message}`);
    }
  }

  /** The spectator links now (ids). */
  watcherLinks(): number[] {
    return [...this.watcherOf.values()];
  }

  private dropWatcher(id: number, reason: string) {
    const link = this.links.get(id);
    if (!link) return;
    link.ending = true;
    link.channel?.close();
    link.pc.close();
    this.links.delete(id);
    if (this.watcherOf.get(link.playerId) === id) this.watcherOf.delete(link.playerId);
    this.setState(link, 'closed', reason);
  }

  private onHostTerm(m: SignalMessage) {
    let t: HostTermSignal;
    try {
      t = JSON.parse(m.data) as HostTermSignal;
    } catch {
      this.errors.push('host term: not JSON');
      return;
    }
    if (this.opts.matchId !== undefined && t.matchId !== this.opts.matchId) return;
    this.setHost(t.hostSeat);
    this.opts.onHostTerm?.(t);
  }

  private async remoteReady(link: Link) {
    link.remoteSet = true;
    const queued = link.pendingIce.splice(0);
    for (const c of queued) await link.pc.addIceCandidate(c);
  }
}

function toBytes(data: unknown): Uint8Array | null {
  if (data instanceof Uint8Array) return data;
  if (data instanceof ArrayBuffer) return new Uint8Array(data);
  if (ArrayBuffer.isView(data)) return new Uint8Array(data.buffer, data.byteOffset, data.byteLength);
  return null;
}
