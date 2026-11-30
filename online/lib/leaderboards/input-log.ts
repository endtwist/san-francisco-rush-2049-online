/**
 * A run's input log: the local player's packed pad (protocol PackedInput: buttons * 65536 + x * 256 + y) for every tick of
 * the run, from tick 0 to its last. A 3-minute race is about 11,000 ticks.
 *
 * Encoding (version 1), before deflate:
 *   [u8 version = 1] [varint ticks] then runs until `ticks` pads are written: [varint count] [varint pad XOR previous pad]
 * The previous pad starts at 0. Pads repeat for long stretches (a held key, a still stick), so runs collapse them; a stick that
 * moves every field still costs one or two bytes per field, which deflate then shrinks. The bytes are deflated (raw deflate,
 * CompressionStream: the browser and Node have it) and sent as base64url.
 */

const VERSION = 1;
/** The pads a log may hold (lib/leaderboards/boards.ts MAX_RUN_TICKS, with room). */
const MAX_TICKS = 1 << 20;

export class InputLogError extends Error {}

function writeVarint(out: number[], v: number) {
  if (!Number.isInteger(v) || v < 0 || v > 0xffffffff) throw new InputLogError(`varint out of range: ${v}`);
  while (v >= 0x80) {
    out.push((v & 0x7f) | 0x80);
    v = Math.floor(v / 128);
  }
  out.push(v);
}

function readVarint(bytes: Uint8Array, at: { i: number }): number {
  let v = 0;
  let scale = 1;
  for (let k = 0; k < 5; k++) {
    if (at.i >= bytes.length) throw new InputLogError('input log ends inside a number');
    const b = bytes[at.i++];
    v += (b & 0x7f) * scale;
    if (!(b & 0x80)) {
      if (v > 0xffffffff) throw new InputLogError('number out of range');
      return v;
    }
    scale *= 128;
  }
  throw new InputLogError('number too long');
}

/** The run-length bytes of the pads (before deflate). */
export function packPads(pads: ArrayLike<number>): Uint8Array {
  if (pads.length > MAX_TICKS) throw new InputLogError(`more than ${MAX_TICKS} ticks`);
  const out: number[] = [VERSION];
  writeVarint(out, pads.length);
  let prev = 0;
  for (let i = 0; i < pads.length;) {
    const v = pads[i] >>> 0;
    if (v !== pads[i]) throw new InputLogError(`pad ${i} is not a u32`);
    let n = 1;
    while (i + n < pads.length && pads[i + n] === v) n++;
    writeVarint(out, n);
    writeVarint(out, (v ^ prev) >>> 0);
    prev = v;
    i += n;
  }
  return Uint8Array.from(out);
}

export function unpackPads(bytes: Uint8Array): Uint32Array {
  const at = { i: 0 };
  if (bytes[at.i++] !== VERSION) throw new InputLogError('unknown input log version');
  const ticks = readVarint(bytes, at);
  if (ticks > MAX_TICKS) throw new InputLogError(`more than ${MAX_TICKS} ticks`);
  const pads = new Uint32Array(ticks);
  let prev = 0;
  for (let i = 0; i < ticks;) {
    const n = readVarint(bytes, at);
    if (n < 1 || i + n > ticks) throw new InputLogError('a run goes past the log');
    const v = (readVarint(bytes, at) ^ prev) >>> 0;
    pads.fill(v, i, i + n);
    prev = v;
    i += n;
  }
  if (at.i !== bytes.length) throw new InputLogError('bytes after the input log');
  return pads;
}

async function through(
  bytes: Uint8Array,
  stream: CompressionStream | DecompressionStream,
  limit: number,
): Promise<Uint8Array> {
  const writer = stream.writable.getWriter();
  void writer.write(bytes as Uint8Array<ArrayBuffer>).catch(() => undefined);
  void writer.close().catch(() => undefined);
  const chunks: Uint8Array[] = [];
  let total = 0;
  const reader = stream.readable.getReader();
  for (;;) {
    const { done, value } = await reader.read();
    if (done) break;
    total += value.length;
    if (total > limit) {
      await reader.cancel().catch(() => undefined);
      throw new InputLogError(`input log inflates past ${limit} bytes`);
    }
    chunks.push(value);
  }
  const out = new Uint8Array(total);
  let o = 0;
  for (const c of chunks) {
    out.set(c, o);
    o += c.length;
  }
  return out;
}

function toBase64Url(bytes: Uint8Array): string {
  let s = '';
  for (let i = 0; i < bytes.length; i += 0x8000) s += String.fromCharCode(...bytes.subarray(i, i + 0x8000));
  return btoa(s).replace(/\+/g, '-').replace(/\//g, '_').replace(/=+$/, '');
}

function fromBase64Url(text: string): Uint8Array {
  if (!/^[A-Za-z0-9_-]*$/.test(text)) throw new InputLogError('input log is not base64url');
  const bin = atob(text.replace(/-/g, '+').replace(/_/g, '/'));
  const out = new Uint8Array(bin.length);
  for (let i = 0; i < bin.length; i++) out[i] = bin.charCodeAt(i);
  return out;
}

/** The pads as the text a submission carries. */
export async function encodeInputLog(pads: ArrayLike<number>): Promise<string> {
  return toBase64Url(await through(packPads(pads), new CompressionStream('deflate-raw'), 64 << 20));
}

/** The pads of a submission's text; throws InputLogError for anything malformed. */
export async function decodeInputLog(text: string): Promise<Uint32Array> {
  let raw: Uint8Array;
  try {
    // the run-length bytes of the longest run allowed are at most about 10 bytes a tick
    raw = await through(fromBase64Url(text), new DecompressionStream('deflate-raw'), 16 << 20);
  } catch (e) {
    if (e instanceof InputLogError) throw e;
    throw new InputLogError(`input log does not inflate: ${e instanceof Error ? e.message : String(e)}`);
  }
  return unpackPads(raw);
}
