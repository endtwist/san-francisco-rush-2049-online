/**
 * WatchLink: a spectator's link to the match's timeline host (online/lib/protocol/spectate.ts). The spectator is a room member with no seat
 * in the match, so the host does not offer it a link: the spectator offers one (data: {watch: matchId, sdp}, StarTransport's spectator
 * link on the host), with one data channel "watch", reliable and ordered. Offers, answers and candidates go through the lobby's signal
 * mailboxes, as the star's do.
 *
 * When the host changes (the lobby's host term; the page asks the lobby when the link goes quiet), setHost offers the new host the same
 * way; the spectator's WATCH on the new link says where it is.
 */
import type { IceServer, SignalMessage, SignalKind } from './lobby-client.js';
import {
  WATCH_CHANNEL_INIT,
  WATCH_CHANNEL_LABEL,
  browserPeerConnection,
  type DataChannelLike,
  type PeerConnectionFactory,
  type PeerConnectionLike,
  type WatchOffer,
} from './star-transport.js';

/** The part of SignalChannel a WatchLink uses. */
export interface WatchSignal {
  send(toPlayerId: string, kind: SignalKind, data: string): Promise<unknown>;
  start(onMessage: (m: SignalMessage) => void): void;
  stop(): Promise<void>;
}

export interface WatchLinkOptions {
  signal: WatchSignal;
  matchId: string;
  /** The timeline host's player id. */
  hostPlayerId: string;
  iceServers: IceServer[];
  peerConnection?: PeerConnectionFactory;
  /** The data channel is open: send the WATCH. */
  onOpen: () => void;
  onMessage: (bytes: Uint8Array) => void;
  /** The link closed (not by this side). */
  onClose?: (reason: string) => void;
}

export type WatchLinkState = 'connecting' | 'open' | 'closed';

export class WatchLink {
  private pc: PeerConnectionLike | null = null;
  private channel: DataChannelLike | null = null;
  private hostPlayerId: string;
  private remoteSet = false;
  private pendingIce: RTCIceCandidateInit[] = [];
  /** Local candidates waiting until the offer is posted (they must not overtake it). */
  private outgoingIce: { kind: SignalKind; data: string }[] | null = [];
  private closed = false;
  private serial = 0;
  private signalQueue: Promise<void> = Promise.resolve();
  private readonly factory: PeerConnectionFactory;
  state: WatchLinkState = 'connecting';
  /** Links offered (the first one, and one per host change or loss). */
  offers = 0;
  readonly errors: string[] = [];

  constructor(private readonly opts: WatchLinkOptions) {
    this.factory = opts.peerConnection ?? browserPeerConnection;
    this.hostPlayerId = opts.hostPlayerId;
  }

  get host(): string {
    return this.hostPlayerId;
  }

  start(): void {
    this.opts.signal.start((m) => {
      this.signalQueue = this.signalQueue.then(() => this.onSignal(m));
    });
    this.connect();
  }

  /** Offer `playerId` (a new timeline host), or the same host again (a lost link). */
  setHost(playerId: string): void {
    if (this.closed) return;
    this.hostPlayerId = playerId;
    this.connect();
  }

  send(bytes: Uint8Array): boolean {
    const c = this.channel;
    if (!c || c.readyState !== 'open') return false;
    try {
      c.send(bytes);
      return true;
    } catch (e) {
      this.errors.push(`send: ${(e as Error).message}`);
      return false;
    }
  }

  async close(): Promise<void> {
    if (this.closed) return;
    this.closed = true;
    this.drop();
    await this.opts.signal.send(this.hostPlayerId, 'bye', '').catch(() => undefined);
    await this.opts.signal.stop();
  }

  private drop() {
    const pc = this.pc, channel = this.channel;
    this.pc = null;
    this.channel = null;
    if (channel) {
      channel.onclose = null;
      channel.close();
    }
    pc?.close();
  }

  private connect() {
    this.drop();
    const serial = ++this.serial;
    this.state = 'connecting';
    this.remoteSet = false;
    this.pendingIce = [];
    this.outgoingIce = [];
    const pc = this.factory({ iceServers: this.opts.iceServers });
    this.pc = pc;
    const channel = pc.createDataChannel(WATCH_CHANNEL_LABEL, WATCH_CHANNEL_INIT);
    this.channel = channel;
    channel.binaryType = 'arraybuffer';
    channel.onopen = () => {
      if (serial !== this.serial) return;
      this.state = 'open';
      this.opts.onOpen();
    };
    channel.onclose = () => {
      if (serial !== this.serial || this.closed) return;
      this.state = 'closed';
      this.opts.onClose?.('data channel closed');
    };
    channel.onmessage = (ev) => {
      if (serial !== this.serial) return;
      const bytes = toBytes(ev.data);
      if (bytes) this.opts.onMessage(bytes);
    };
    pc.onicecandidate = (ev) => {
      if (serial !== this.serial) return;
      const msg = { kind: (ev.candidate ? 'ice' : 'ice-done') as SignalKind, data: ev.candidate ? JSON.stringify(ev.candidate.toJSON()) : '' };
      if (this.outgoingIce) this.outgoingIce.push(msg);
      else this.sendSignal(msg.kind, msg.data);
    };
    pc.onconnectionstatechange = () => {
      if (serial !== this.serial || this.closed) return;
      if (pc.connectionState === 'failed' || pc.connectionState === 'closed') {
        this.state = 'closed';
        this.opts.onClose?.(`connection ${pc.connectionState}`);
      }
    };
    this.offers++;
    void (async () => {
      try {
        const offer = await pc.createOffer();
        await pc.setLocalDescription(offer);
        if (serial !== this.serial) return;
        const data: WatchOffer = { watch: this.opts.matchId, sdp: offer };
        await this.opts.signal.send(this.hostPlayerId, 'offer', JSON.stringify(data));
        const queued = this.outgoingIce ?? [];
        this.outgoingIce = null;
        for (const m of queued) this.sendSignal(m.kind, m.data);
      } catch (e) {
        this.errors.push(`offer: ${(e as Error).message}`);
      }
    })();
  }

  private sendSignal(kind: SignalKind, data: string) {
    this.opts.signal.send(this.hostPlayerId, kind, data).catch((e: Error) => this.errors.push(`${kind}: ${e.message}`));
  }

  private async onSignal(m: SignalMessage) {
    const pc = this.pc;
    if (this.closed || !pc || m.from !== this.hostPlayerId) return;
    try {
      switch (m.kind) {
        case 'answer':
          await pc.setRemoteDescription(JSON.parse(m.data) as RTCSessionDescriptionInit);
          this.remoteSet = true;
          for (const c of this.pendingIce.splice(0)) await pc.addIceCandidate(c);
          break;
        case 'ice': {
          const c = JSON.parse(m.data) as RTCIceCandidateInit;
          if (this.remoteSet) await pc.addIceCandidate(c);
          else this.pendingIce.push(c);
          break;
        }
        case 'bye':
          if (this.state !== 'closed') {
            this.state = 'closed';
            this.opts.onClose?.('bye');
          }
          break;
        default:
          break;
      }
    } catch (e) {
      this.errors.push(`${m.kind}: ${(e as Error).message}`);
    }
  }
}

function toBytes(data: unknown): Uint8Array | null {
  if (data instanceof Uint8Array) return data;
  if (data instanceof ArrayBuffer) return new Uint8Array(data);
  if (ArrayBuffer.isView(data)) return new Uint8Array(data.buffer, data.byteOffset, data.byteLength);
  return null;
}
