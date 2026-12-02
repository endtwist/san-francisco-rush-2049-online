/**
 * The spectator's snapshot (online/lib/protocol/spectate.ts): the state after a canonical tick, as the timeline host's game holds it, packed
 * for the wire and written into the spectator's game.
 *
 * What it holds: the pieces of the snapshot's ranges (wasm-game-timeline.ts LinearMemorySnapshots) where the state after that tick differs
 * from the start, and the top of the ranges (the sim zone's top then). The spectator begins the same match the same way first (the canonical
 * start), so its start is every peer's start, and those pieces turn it into the host's state at the tick. The host statics, the view regions
 * and the C stack are outside the ranges (each machine's own), as in a rollback's snapshot.
 *
 * Bytes (little-endian u32): 'RSNP', the format (1), the tick, the top, the piece count, the raw byte count; per piece its address and
 * length; then every piece's bytes. All of it deflated (deflate-raw, CompressionStream).
 */
import type { SnapshotImage } from '../../../online/lib/protocol/spectate.js';
import type { LinearMemorySnapshots, PieceList } from './wasm-game-timeline.js';

const MAGIC = 0x504e5352;   // 'RSNP'
const FORMAT = 1;
const HEADER_WORDS = 6;

export interface SnapshotPieces {
  tick: number;
  /** The top of the state's ranges (the sim zone's top at the tick). */
  top: number;
  pieces: { address: number; bytes: Uint8Array }[];
}

/** What making or taking a snapshot cost, for the logs. */
export interface SnapshotCost {
  tick: number;
  pieces: number;
  /** The state's bytes that differ from the start (sent), and the deflated image's. */
  rawBytes: number;
  packedBytes: number;
  /** Building the pieces from the ring (host) or writing them (spectator), and deflating (host) or inflating (spectator), ms. */
  buildMs: number;
  deflateMs: number;
}

/** The host: the image of the state after kept tick `tick`, or null when the ring no longer holds it. */
export async function makeSnapshotImage(
  snapshots: LinearMemorySnapshots,
  tick: number,
): Promise<{ image: SnapshotImage; cost: SnapshotCost } | null> {
  const t0 = performance.now();
  const state = snapshots.imageSinceStart(tick);
  if (!state) return null;
  const raw = packPieces(tick, state.top, state.pieces);
  const t1 = performance.now();
  const bytes = await deflate(raw);
  const t2 = performance.now();
  return {
    image: { tick, bytes },
    cost: { tick, pieces: state.pieces.count, rawBytes: state.pieces.bytes, packedBytes: bytes.length, buildMs: t1 - t0, deflateMs: t2 - t1 },
  };
}

/** The pieces back to back after their header. */
export function packPieces(tick: number, top: number, pieces: PieceList): Uint8Array {
  const index = HEADER_WORDS + 2 * pieces.count;
  const out = new Uint8Array(4 * index + pieces.bytes);
  const v = new DataView(out.buffer);
  [MAGIC, FORMAT, tick, top, pieces.count, pieces.bytes].forEach((w, i) => v.setUint32(4 * i, w >>> 0, true));
  let at = 4 * index;
  for (let k = 0; k < pieces.count; k++) {
    const a = pieces.pieces[3 * k], len = pieces.pieces[3 * k + 1], off = pieces.pieces[3 * k + 2];
    v.setUint32(4 * (HEADER_WORDS + 2 * k), a >>> 0, true);
    v.setUint32(4 * (HEADER_WORDS + 2 * k) + 4, len >>> 0, true);
    out.set(pieces.buf.subarray(off, off + len), at);
    at += len;
  }
  return out;
}

/** The pieces of an inflated image (views into `raw`). */
export function unpackPieces(raw: Uint8Array): SnapshotPieces {
  const v = new DataView(raw.buffer, raw.byteOffset, raw.byteLength);
  if (raw.length < 4 * HEADER_WORDS || v.getUint32(0, true) !== MAGIC) throw new Error('not a spectator snapshot');
  if (v.getUint32(4, true) !== FORMAT) throw new Error(`spectator snapshot format ${v.getUint32(4, true)}, not ${FORMAT}`);
  const tick = v.getUint32(8, true), top = v.getUint32(12, true), count = v.getUint32(16, true), total = v.getUint32(20, true);
  let at = 4 * (HEADER_WORDS + 2 * count);
  if (at + total !== raw.length) throw new Error('spectator snapshot: its pieces do not add up');
  const pieces: SnapshotPieces['pieces'] = [];
  for (let k = 0; k < count; k++) {
    const address = v.getUint32(4 * (HEADER_WORDS + 2 * k), true), len = v.getUint32(4 * (HEADER_WORDS + 2 * k) + 4, true);
    if (address + len > top) throw new Error('spectator snapshot: a piece past the top');
    pieces.push({ address, bytes: raw.subarray(at, at + len) });
    at += len;
  }
  return { tick, top, pieces };
}

/** The spectator: the image's pieces (inflated), with the time it took. */
export async function readSnapshotImage(image: SnapshotImage): Promise<{ state: SnapshotPieces; inflateMs: number }> {
  const t0 = performance.now();
  const raw = await inflate(image.bytes);
  const state = unpackPieces(raw);
  if (state.tick !== image.tick) throw new Error(`spectator snapshot of tick ${state.tick} sent as tick ${image.tick}`);
  return { state, inflateMs: performance.now() - t0 };
}

async function deflate(bytes: Uint8Array): Promise<Uint8Array> {
  // through a Blob's stream: the work comes in chunks, so the worker's loop runs between them
  const stream = new Blob([bytes as Uint8Array<ArrayBuffer>]).stream().pipeThrough(new CompressionStream('deflate-raw'));
  return new Uint8Array(await new Response(stream).arrayBuffer());
}

async function inflate(bytes: Uint8Array): Promise<Uint8Array> {
  const stream = new Blob([bytes as Uint8Array<ArrayBuffer>]).stream().pipeThrough(new DecompressionStream('deflate-raw'));
  return new Uint8Array(await new Response(stream).arrayBuffer());
}
