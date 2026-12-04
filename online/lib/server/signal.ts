/**
 * WebRTC signalling through Redis mailboxes. A peer POSTs an SDP offer / answer or an
 * ICE candidate for another member of its room; the recipient polls (short poll, or a bounded long poll of
 * up to ~8 s that the client simply repeats). Every message lives in the recipient's list in Redis, so it
 * does not matter which function instance either side reaches. Nothing here touches gameplay traffic.
 */
import { LOBBY_SENDER } from '../protocol/host-term.js';
import type { Ctx } from './context.js';
import { bad, forbidden } from './http.js';
import { msgId } from './ids.js';
import { rateLimit } from './ratelimit.js';
import { currentRoomOf, getRoom, touchPresence } from './rooms.js';
import type { Session } from './sessions.js';

export const SIGNAL_KINDS = {
  offer: 16 * 1024, // SDP
  answer: 16 * 1024,
  ice: 2 * 1024, // one candidate (JSON of RTCIceCandidateInit)
  'ice-done': 64,
  restart: 256, // ask the other side to renegotiate (e.g. after a host migration)
  bye: 256,
} as const;
export type SignalKind = keyof typeof SIGNAL_KINDS;

/**
 * Messages only the lobby itself sends (from LOBBY_SENDER, fromSeat -1). 'host': a running match's host term moved
 * (data: JSON HostTermSignal; lib/protocol/host-term.ts).
 */
export type ServerSignalKind = 'host';
export { LOBBY_SENDER, type HostTermSignal } from '../protocol/host-term.js';

export interface SignalMessage {
  id: string;
  from: string;
  fromSeat: number;
  kind: SignalKind | ServerSignalKind;
  data: string;
  at: number;
}

const inbox = (roomId: string, playerId: string) => `sig:${roomId}:${playerId}`;
const MAX_QUEUE = 256;

export async function sendSignal(
  ctx: Ctx,
  s: Session,
  body: Record<string, unknown>,
): Promise<{ id: string }> {
  await rateLimit(ctx, 'signal', s.playerId);
  const { roomId, to, kind } = body;
  const data = body.data ?? '';
  if (typeof roomId !== 'string' || typeof to !== 'string')
    throw bad('bad_signal', 'roomId and to are required');
  if (typeof kind !== 'string' || !(kind in SIGNAL_KINDS))
    throw bad('bad_kind', `kind must be one of ${Object.keys(SIGNAL_KINDS).join(', ')}`);
  if (typeof data !== 'string') throw bad('bad_data', 'data must be a string (SDP or JSON text)');
  if (data.length > SIGNAL_KINDS[kind as SignalKind])
    throw bad('data_too_large', `${kind} data is limited to ${SIGNAL_KINDS[kind as SignalKind]} characters`);
  if (to === s.playerId) throw bad('bad_signal', 'cannot signal yourself');
  const room = await getRoom(ctx, roomId);
  const me = room.members.find((m) => m.playerId === s.playerId);
  if (!me) throw forbidden('not_member', 'you are not in this room');
  if (!room.members.some((m) => m.playerId === to))
    throw forbidden('not_member', 'recipient is not in this room');
  const msg: SignalMessage = {
    id: msgId(),
    from: s.playerId,
    fromSeat: me.seat,
    kind: kind as SignalKind,
    data,
    at: ctx.now(),
  };
  await ctx.store.push(inbox(roomId, to), [JSON.stringify(msg)], ctx.config.signalTtlSec, MAX_QUEUE);
  await touchPresence(ctx, roomId, s.playerId);
  return { id: msg.id };
}

/** The lobby's own message to these members' mailboxes (they arrive in order with the members' signals). */
export async function pushLobbySignal(
  ctx: Ctx,
  roomId: string,
  playerIds: readonly string[],
  kind: ServerSignalKind,
  data: string,
): Promise<void> {
  await Promise.all(
    playerIds.map((to) => {
      const msg: SignalMessage = { id: msgId(), from: LOBBY_SENDER, fromSeat: -1, kind, data, at: ctx.now() };
      return ctx.store.push(inbox(roomId, to), [JSON.stringify(msg)], ctx.config.signalTtlSec, MAX_QUEUE);
    }),
  );
}

/** Drain this player's mailbox. With waitMs > 0, wait (polling Redis) until something arrives or time is up. */
export async function pollSignals(
  ctx: Ctx,
  s: Session,
  roomId: string,
  waitMs: number,
): Promise<{ messages: SignalMessage[] }> {
  await rateLimit(ctx, 'signal', s.playerId);
  if ((await currentRoomOf(ctx, s.playerId)) !== roomId)
    throw forbidden('not_member', 'you are not in this room');
  // a racing page polls its signals all the time: the lobby sees it (presence; the host-lost arbiter's liveness, rooms.ts)
  await touchPresence(ctx, roomId, s.playerId);
  const deadline = ctx.now() + Math.max(0, Math.min(waitMs, ctx.config.signalMaxWaitMs));
  for (;;) {
    const raw = await ctx.store.drain(inbox(roomId, s.playerId), 100);
    if (raw.length || ctx.now() >= deadline)
      return { messages: raw.map((r) => JSON.parse(r) as SignalMessage) };
    await ctx.sleep(Math.min(ctx.config.signalPollMs, Math.max(1, deadline - ctx.now())));
  }
}
