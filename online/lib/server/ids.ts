/** Random identifiers. Web Crypto (globalThis.crypto), available in Node 18+ and on Vercel. */

const LOWER = 'abcdefghijkmnpqrstuvwxyz23456789';
/** Room codes: upper case without look-alikes (no 0/O, 1/I/L), so they read well in the ROM font. */
export const CODE_ALPHABET = 'ABCDEFGHJKMNPQRSTUVWXYZ23456789';
export const CODE_LENGTH = 6;

function pick(alphabet: string, n: number): string {
  // rejection sampling keeps the distribution uniform
  const out: string[] = [];
  const limit = 256 - (256 % alphabet.length);
  while (out.length < n) {
    const buf = crypto.getRandomValues(new Uint8Array(n * 2));
    for (const b of buf) if (b < limit && out.length < n) out.push(alphabet[b % alphabet.length]);
  }
  return out.join('');
}

export const roomId = () => 'r' + pick(LOWER, 11);
export const playerId = () => 'p' + pick(LOWER, 11);
export const matchId = () => 'm' + pick(LOWER, 11);
export const roomCode = () => pick(CODE_ALPHABET, CODE_LENGTH);
export const msgId = () => pick(LOWER, 10);
/** An invite's public id (for the admin list and revoking; not the secret code). */
export const inviteId = () => 'i' + pick(LOWER, 11);

export function sessionToken(): string {
  return Buffer.from(crypto.getRandomValues(new Uint8Array(32))).toString('base64url');
}

export function seed32(): number {
  return crypto.getRandomValues(new Uint32Array(1))[0];
}

export const ROOM_ID_RE = /^r[a-z2-9]{11}$/;
export const PLAYER_ID_RE = /^p[a-z2-9]{11}$/;
export const CODE_RE = new RegExp(`^[${CODE_ALPHABET}]{${CODE_LENGTH}}$`);
