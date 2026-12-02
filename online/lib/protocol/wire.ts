/**
 * Binary wire format of the peer protocol.
 *
 * Why binary and not JSON:
 *  - Size. A canonical tick for 16 seats is 16 x 5 input bytes + 3 bytes of header = 83 bytes; the same tick
 *    as JSON is ~600-900 bytes. The host fans canonical ticks out to 15 peers at 60 Hz with redundancy, and
 *    every packet should fit one unfragmented SCTP/DTLS datagram (~1150 bytes) on an unreliable data
 *    channel: 12 ticks per packet in binary, about 1 in JSON. Host upload stays ~100 KB/s instead of ~1 MB/s.
 *  - Exactness. Inputs are integers with fixed widths; hashes are 64-bit (two u32 halves). JSON cannot carry
 *    a u64 without strings, and its number formatting is a needless source of variation.
 *  - Portability. The game side is C compiled to Wasm; a fixed little set of big-endian fields is trivial
 *    to read and write from C, JSON is not.
 * Lobby and signalling traffic (rare, human-paced) stays JSON over HTTP.
 *
 * Every message: [u8 version][u8 type][body]. All integers big-endian. Ticks are u32. `next` fields carry
 * "last contiguous canonical tick + 1" so that 0 means "nothing yet" without a sign bit.
 */
import {
  INPUT_BYTES,
  MAX_SEATS,
  PROTOCOL_VERSION,
  type CanonTick,
  type EventType,
  type PackedInput,
  type TimelineClock,
} from './types.js';

export const MSG_INPUT = 1;
export const MSG_CANON = 2;
export const MSG_CANON_SYNC = 3;
export const MSG_HELLO = 4;
export const MSG_HOST_CLAIM = 5;
export const MSG_SYNC_REQ = 6;
export const MSG_HASH = 7;
export const MSG_VERDICT = 8;
export const MSG_PING = 9;
export const MSG_PONG = 10;
/** Spectators (lib/protocol/spectate.ts), on a spectator's link to the host only. */
export const MSG_WATCH = 11;
export const MSG_SNAPSHOT = 12;

/** Peer -> host: this seat's inputs for ticks first..first+count-1, plus its canonical ack and how far its simulation runs behind the
 *  clock (ticks, a quarter-tick step, at most 63.75: NetSession.simLagTicks). */
export interface InputMsg {
  t: typeof MSG_INPUT;
  seat: number;
  epoch: number;
  lag: number;
  next: number;
  first: number;
  inputs: PackedInput[];
}
/**
 * Host -> peer (CANON) or peer -> new host (CANON_SYNC): consecutive canonical ticks. `base` is the first
 * tick the sender's epoch finalised: a receiver holding ticks >= base from an older epoch (the losing side
 * of a split) drops them and fetches this epoch's versions.
 */
export interface CanonMsg {
  t: typeof MSG_CANON | typeof MSG_CANON_SYNC;
  epoch: number;
  base: number;
  /** The sender's timeline clock (a peer takes its host's). */
  clock: TimelineClock;
  seatCount: number;
  ticks: CanonTick[];
}
/** Peer -> host: I am here, I hold canonical ticks below `next`. */
export interface HelloMsg {
  t: typeof MSG_HELLO;
  seat: number;
  epoch: number;
  next: number;
}
/** New host -> everyone: I own the timeline from epoch `epoch`; I hold canonical ticks below `next`. */
export interface HostClaimMsg {
  t: typeof MSG_HOST_CLAIM;
  seat: number;
  epoch: number;
  next: number;
}
/** New host -> peer: send me canonical ticks from..to (inclusive) that I am missing. */
export interface SyncReqMsg {
  t: typeof MSG_SYNC_REQ;
  epoch: number;
  from: number;
  to: number;
}
/** Peer -> host: my 64-bit sim hash after tick `tick`. */
export interface HashMsg {
  t: typeof MSG_HASH;
  seat: number;
  tick: number;
  hash: bigint;
}
/** Host -> peers: every vote collected for `tick`; each peer computes the majority itself. */
export interface VerdictMsg {
  t: typeof MSG_VERDICT;
  epoch: number;
  tick: number;
  votes: { seat: number; hash: bigint }[];
}
export interface PingMsg {
  t: typeof MSG_PING;
  seq: number;
  t0: number;
}
export interface PongMsg {
  t: typeof MSG_PONG;
  seq: number;
  t0: number;
  hostClock: number;
}

/**
 * Spectator -> host: send me the race from tick `next` on (I hold the state after next - 1); next 0: I hold no state yet, send a snapshot
 * first. Sent again on every new link (a host change).
 */
export interface WatchMsg {
  t: typeof MSG_WATCH;
  next: number;
}
/**
 * Host -> spectator: bytes offset..offset+bytes.length of the snapshot image of the state after canonical tick `tick` (total bytes in all;
 * the spectator's link is reliable and ordered, so the pieces come in order). The canonical ticks from tick + 1 on follow as CANON.
 */
export interface SnapshotMsg {
  t: typeof MSG_SNAPSHOT;
  tick: number;
  total: number;
  offset: number;
  bytes: Uint8Array;
}

export type Msg =
  InputMsg | CanonMsg | HelloMsg | HostClaimMsg | SyncReqMsg | HashMsg | VerdictMsg | PingMsg | PongMsg | WatchMsg | SnapshotMsg;

export class WireError extends Error {}
/** A message of another protocol version (a page of an older or newer build). */
export class VersionError extends WireError {
  constructor(readonly version: number) {
    super(`protocol version ${version} != ${PROTOCOL_VERSION}`);
  }
}

class Writer {
  private buf: Uint8Array;
  private dv: DataView;
  pos = 0;
  constructor(size = 256) {
    this.buf = new Uint8Array(size);
    this.dv = new DataView(this.buf.buffer);
  }
  private ensure(n: number) {
    if (this.pos + n <= this.buf.length) return;
    const nb = new Uint8Array(Math.max(this.buf.length * 2, this.pos + n));
    nb.set(this.buf);
    this.buf = nb;
    this.dv = new DataView(nb.buffer);
  }
  u8(v: number) {
    this.ensure(1);
    this.dv.setUint8(this.pos, v);
    this.pos += 1;
  }
  u16(v: number) {
    this.ensure(2);
    this.dv.setUint16(this.pos, v);
    this.pos += 2;
  }
  u32(v: number) {
    this.ensure(4);
    this.dv.setUint32(this.pos, v >>> 0);
    this.pos += 4;
  }
  f64(v: number) {
    this.ensure(8);
    this.dv.setFloat64(this.pos, v);
    this.pos += 8;
  }
  u64(v: bigint) {
    this.u32(Number((v >> 32n) & 0xffffffffn));
    this.u32(Number(v & 0xffffffffn));
  }
  input(p: PackedInput) {
    const b = Math.floor(p / 65536);
    this.ensure(INPUT_BYTES);
    this.dv.setUint8(this.pos, (b >>> 16) & 0xff);
    this.dv.setUint16(this.pos + 1, b & 0xffff);
    this.dv.setUint16(this.pos + 3, p & 0xffff);
    this.pos += INPUT_BYTES;
  }
  raw(b: Uint8Array) {
    this.ensure(b.length);
    this.buf.set(b, this.pos);
    this.pos += b.length;
  }
  done(): Uint8Array {
    return this.buf.slice(0, this.pos);
  }
}

class Reader {
  private dv: DataView;
  pos = 0;
  constructor(private bytes: Uint8Array) {
    this.dv = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  }
  private need(n: number) {
    if (this.pos + n > this.bytes.length) throw new WireError('truncated message');
  }
  u8() {
    this.need(1);
    const v = this.dv.getUint8(this.pos);
    this.pos += 1;
    return v;
  }
  u16() {
    this.need(2);
    const v = this.dv.getUint16(this.pos);
    this.pos += 2;
    return v;
  }
  u32() {
    this.need(4);
    const v = this.dv.getUint32(this.pos);
    this.pos += 4;
    return v;
  }
  f64() {
    this.need(8);
    const v = this.dv.getFloat64(this.pos);
    this.pos += 8;
    return v;
  }
  u64() {
    const hi = BigInt(this.u32());
    const lo = BigInt(this.u32());
    return (hi << 32n) | lo;
  }
  input(): PackedInput {
    this.need(INPUT_BYTES);
    const b = (this.dv.getUint8(this.pos) << 16) | this.dv.getUint16(this.pos + 1);
    const xy = this.dv.getUint16(this.pos + 3);
    this.pos += INPUT_BYTES;
    return b * 65536 + xy;
  }
  raw(n: number): Uint8Array {
    this.need(n);
    const v = this.bytes.slice(this.pos, this.pos + n);
    this.pos += n;
    return v;
  }
  end() {
    if (this.pos !== this.bytes.length) throw new WireError('trailing bytes');
  }
}

function seat(v: number): number {
  if (!Number.isInteger(v) || v < 0 || v >= MAX_SEATS) throw new WireError(`bad seat ${v}`);
  return v;
}

function writeTicks(w: Writer, seatCount: number, ticks: CanonTick[]) {
  if (ticks.length > 255) throw new WireError('too many ticks in one message');
  w.u8(seatCount);
  w.u32(ticks.length ? ticks[0].tick : 0);
  w.u8(ticks.length);
  for (let i = 0; i < ticks.length; i++) {
    const t = ticks[i];
    if (t.tick !== ticks[0].tick + i) throw new WireError('ticks must be consecutive');
    if (t.inputs.length !== seatCount) throw new WireError('input count != seat count');
    w.u16(t.substituted & 0xffff);
    w.u8(t.events.length);
    for (const e of t.events) {
      w.u8(e.type);
      w.u8(e.seat);
    }
    for (const p of t.inputs) w.input(p);
  }
}

function readTicks(r: Reader): { seatCount: number; ticks: CanonTick[] } {
  const seatCount = r.u8();
  if (seatCount < 1 || seatCount > MAX_SEATS) throw new WireError('bad seat count');
  const first = r.u32();
  const count = r.u8();
  const ticks: CanonTick[] = [];
  for (let i = 0; i < count; i++) {
    const substituted = r.u16();
    const ne = r.u8();
    const events = [];
    for (let k = 0; k < ne; k++) {
      const type = r.u8();
      if (type < 1 || type > 4) throw new WireError(`bad event type ${type}`);
      events.push({ type: type as EventType, seat: seat(r.u8()) });
    }
    const inputs: PackedInput[] = [];
    for (let s = 0; s < seatCount; s++) inputs.push(r.input());
    ticks.push({ tick: first + i, inputs, substituted, events });
  }
  return { seatCount, ticks };
}

export function encode(m: Msg): Uint8Array {
  const w = new Writer(m.t === MSG_CANON || m.t === MSG_CANON_SYNC ? 1200 : m.t === MSG_SNAPSHOT ? 20 + m.bytes.length : 64);
  w.u8(PROTOCOL_VERSION);
  w.u8(m.t);
  switch (m.t) {
    case MSG_INPUT:
      if (m.inputs.length > 255) throw new WireError('too many inputs');
      w.u8(m.seat);
      w.u16(m.epoch);
      w.u8(Math.min(255, Math.max(0, Math.round(m.lag * 4))));
      w.u32(m.next);
      w.u32(m.first);
      w.u8(m.inputs.length);
      for (const p of m.inputs) w.input(p);
      break;
    case MSG_CANON:
    case MSG_CANON_SYNC:
      w.u16(m.epoch);
      w.u32(m.base);
      w.f64(m.clock.anchorClock);
      w.f64(m.clock.anchorTick);
      w.f64(m.clock.rate);
      writeTicks(w, m.seatCount, m.ticks);
      break;
    case MSG_HELLO:
    case MSG_HOST_CLAIM:
      w.u8(m.seat);
      w.u16(m.epoch);
      w.u32(m.next);
      break;
    case MSG_SYNC_REQ:
      w.u16(m.epoch);
      w.u32(m.from);
      w.u32(m.to);
      break;
    case MSG_HASH:
      w.u8(m.seat);
      w.u32(m.tick);
      w.u64(m.hash);
      break;
    case MSG_VERDICT:
      w.u16(m.epoch);
      w.u32(m.tick);
      w.u8(m.votes.length);
      for (const v of m.votes) {
        w.u8(v.seat);
        w.u64(v.hash);
      }
      break;
    case MSG_PING:
      w.u32(m.seq);
      w.f64(m.t0);
      break;
    case MSG_PONG:
      w.u32(m.seq);
      w.f64(m.t0);
      w.f64(m.hostClock);
      break;
    case MSG_WATCH:
      w.u32(m.next);
      break;
    case MSG_SNAPSHOT:
      if (m.offset + m.bytes.length > m.total) throw new WireError('snapshot piece past its total');
      w.u32(m.tick);
      w.u32(m.total);
      w.u32(m.offset);
      w.u32(m.bytes.length);
      w.raw(m.bytes);
      break;
  }
  return w.done();
}

/** Decode one message. Throws WireError on anything malformed (callers drop the packet). */
export function decode(bytes: Uint8Array): Msg {
  const r = new Reader(bytes);
  const ver = r.u8();
  if (ver !== PROTOCOL_VERSION) throw new VersionError(ver);
  const t = r.u8();
  let m: Msg;
  switch (t) {
    case MSG_INPUT: {
      const s = seat(r.u8());
      const epoch = r.u16();
      const lag = r.u8() / 4;
      const next = r.u32();
      const first = r.u32();
      const n = r.u8();
      const inputs: PackedInput[] = [];
      for (let i = 0; i < n; i++) inputs.push(r.input());
      m = { t, seat: s, epoch, lag, next, first, inputs };
      break;
    }
    case MSG_CANON:
    case MSG_CANON_SYNC: {
      const epoch = r.u16();
      const base = r.u32();
      const clock = { anchorClock: r.f64(), anchorTick: r.f64(), rate: r.f64() };
      if (!(clock.rate > 0 && clock.rate <= 1) || !Number.isFinite(clock.anchorClock) || !Number.isFinite(clock.anchorTick))
        throw new WireError('bad timeline clock');
      const { seatCount, ticks } = readTicks(r);
      m = { t, epoch, base, clock, seatCount, ticks };
      break;
    }
    case MSG_HELLO:
    case MSG_HOST_CLAIM:
      m = { t, seat: seat(r.u8()), epoch: r.u16(), next: r.u32() };
      break;
    case MSG_SYNC_REQ:
      m = { t, epoch: r.u16(), from: r.u32(), to: r.u32() };
      break;
    case MSG_HASH:
      m = { t, seat: seat(r.u8()), tick: r.u32(), hash: r.u64() };
      break;
    case MSG_VERDICT: {
      const epoch = r.u16();
      const tick = r.u32();
      const n = r.u8();
      const votes = [];
      for (let i = 0; i < n; i++) votes.push({ seat: seat(r.u8()), hash: r.u64() });
      m = { t, epoch, tick, votes };
      break;
    }
    case MSG_PING:
      m = { t, seq: r.u32(), t0: r.f64() };
      break;
    case MSG_PONG:
      m = { t, seq: r.u32(), t0: r.f64(), hostClock: r.f64() };
      break;
    case MSG_WATCH:
      m = { t, next: r.u32() };
      break;
    case MSG_SNAPSHOT: {
      const tick = r.u32();
      const total = r.u32();
      const offset = r.u32();
      const n = r.u32();
      if (offset + n > total) throw new WireError('snapshot piece past its total');
      m = { t, tick, total, offset, bytes: r.raw(n) };
      break;
    }
    default:
      throw new WireError(`unknown message type ${t}`);
  }
  r.end();
  return m;
}

/** Bytes of a CANON message with `n` ticks, no events. */
export function canonSize(seatCount: number, n: number): number {
  return 2 + 2 + 4 + 24 + 1 + 4 + 1 + n * (3 + seatCount * INPUT_BYTES);
}
