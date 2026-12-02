/**
 * An in-memory stand-in for RTCPeerConnection / RTCDataChannel, enough for StarTransport. Two connections pair
 * up through their SDP: the offer names the offering connection, and the answerer finds it by that name. The
 * link opens only once both sides hold the other's description and at least one ICE candidate of the other,
 * so a test proves that offers, answers and candidates all went through the signalling path.
 */
import type {
  DataChannelLike,
  IceCandidateLike,
  PeerConnectionFactory,
  PeerConnectionLike,
} from '../src/star-transport.js';

const registry = new Map<string, FakePeerConnection>();
let nextId = 1;

export class FakeDataChannel implements DataChannelLike {
  readyState = 'connecting';
  binaryType = 'blob';
  onopen: (() => void) | null = null;
  onclose: (() => void) | null = null;
  onmessage: ((ev: { data: unknown }) => void) | null = null;
  other: FakeDataChannel | null = null;
  sent = 0;
  constructor(
    readonly label: string,
    readonly init: { ordered: boolean; maxRetransmits?: number },
  ) {}
  send(data: Uint8Array): void {
    if (this.readyState !== 'open' || !this.other) throw new Error('channel not open');
    const copy = data.slice().buffer;
    const target = this.other;
    this.sent++;
    setTimeout(() => target.onmessage?.({ data: copy }), 0);
  }
  close(): void {
    if (this.readyState === 'closed') return;
    this.readyState = 'closed';
    this.onclose?.();
    this.other?.close();
  }
  open(): void {
    this.readyState = 'open';
    this.onopen?.();
  }
}

export class FakePeerConnection implements PeerConnectionLike {
  readonly id = `pc${nextId++}`;
  connectionState = 'new';
  onicecandidate: ((ev: { candidate: IceCandidateLike | null }) => void) | null = null;
  ondatachannel: ((ev: { channel: DataChannelLike }) => void) | null = null;
  onconnectionstatechange: (() => void) | null = null;
  channel: FakeDataChannel | null = null;
  remote: FakePeerConnection | null = null;
  localSet = false;
  remoteSet = false;
  candidatesFromRemote = 0;
  private opened = false;

  constructor(readonly config: { iceServers: unknown[] }) {
    registry.set(this.id, this);
  }
  createDataChannel(label: string, init: { ordered: boolean; maxRetransmits?: number }): DataChannelLike {
    this.channel = new FakeDataChannel(label, init);
    return this.channel;
  }
  createOffer(): Promise<RTCSessionDescriptionInit> {
    return Promise.resolve({ type: 'offer', sdp: `fake-offer ${this.id}` });
  }
  createAnswer(): Promise<RTCSessionDescriptionInit> {
    return Promise.resolve({ type: 'answer', sdp: `fake-answer ${this.id}` });
  }
  setLocalDescription(_d: RTCSessionDescriptionInit): Promise<void> {
    this.localSet = true;
    // gathering: one host candidate, then the end-of-candidates marker
    setTimeout(() => {
      const candidate = {
        toJSON: () => ({ candidate: `candidate:1 1 udp 1 127.0.0.1 9 typ host ${this.id}`, sdpMid: '0' }),
      };
      this.onicecandidate?.({ candidate });
      this.onicecandidate?.({ candidate: null });
    }, 0);
    return Promise.resolve();
  }
  setRemoteDescription(d: RTCSessionDescriptionInit): Promise<void> {
    const remoteId = (d.sdp ?? '').split(' ')[1];
    const remote = registry.get(remoteId);
    if (!remote) return Promise.reject(new Error(`unknown remote ${remoteId}`));
    this.remote = remote;
    this.remoteSet = true;
    this.tryOpen();
    return Promise.resolve();
  }
  addIceCandidate(c: RTCIceCandidateInit): Promise<void> {
    if (!this.remoteSet) return Promise.reject(new Error('candidate before the remote description'));
    if (!this.remote || !String(c.candidate).endsWith(this.remote.id))
      return Promise.reject(new Error('candidate of another connection'));
    this.candidatesFromRemote++;
    this.tryOpen();
    return Promise.resolve();
  }
  close(): void {
    this.connectionState = 'closed';
    this.channel?.close();
    this.onconnectionstatechange?.();
  }
  private ready(): boolean {
    return this.localSet && this.remoteSet && this.candidatesFromRemote > 0;
  }
  private tryOpen(): void {
    const r = this.remote;
    if (this.opened || !r || !this.ready() || !r.ready() || r.remote !== this) return;
    this.opened = r.opened = true;
    const offerer = this.channel ? this : r;
    const answerer = offerer === this ? r : this;
    const a = offerer.channel!;
    const b = new FakeDataChannel(a.label, a.init);
    a.other = b;
    b.other = a;
    answerer.channel = b;
    offerer.connectionState = answerer.connectionState = 'connected';
    answerer.ondatachannel?.({ channel: b });
    a.open();
    b.open();
  }
}

export const fakePeerConnection: PeerConnectionFactory = (config) => new FakePeerConnection(config);
