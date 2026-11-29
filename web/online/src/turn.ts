/**
 * ICE servers for the WebRTC connections. The lobby mints short-lived Cloudflare TURN credentials
 * (POST /api/turn). When TURN is not configured it answers 503 turn_not_configured with STUN-only servers in
 * the body; when the lobby cannot be reached at all the public STUN list below is used. Peers behind strict
 * NATs only connect with TURN; everyone else does fine on STUN.
 */
import { LobbyError, type IceServer, type LobbyClient } from './lobby-client.js';

export const DEFAULT_STUN: IceServer[] = [
  { urls: ['stun:stun.cloudflare.com:3478'] },
  { urls: ['stun:stun.l.google.com:19302'] },
];

export type IceSource = 'turn' | 'stun-only' | 'fallback';

export interface IceConfig {
  iceServers: IceServer[];
  source: IceSource;
  /** When the TURN credentials stop working (ms, server clock); null for STUN. */
  expiresAt: number | null;
}

function iceList(v: unknown): IceServer[] {
  if (!Array.isArray(v)) return [];
  return v.filter(
    (s): s is IceServer =>
      typeof s === 'object' &&
      s !== null &&
      Array.isArray((s as IceServer).urls) &&
      (s as IceServer).urls.length > 0,
  );
}

export async function iceServers(client: Pick<LobbyClient, 'turn'>): Promise<IceConfig> {
  try {
    const t = await client.turn();
    return { iceServers: t.iceServers, source: 'turn', expiresAt: t.expiresAt };
  } catch (e) {
    if (e instanceof LobbyError && e.code === 'turn_not_configured') {
      const stun = iceList(e.body.iceServers);
      return { iceServers: stun.length ? stun : DEFAULT_STUN, source: 'stun-only', expiresAt: null };
    }
    return { iceServers: DEFAULT_STUN, source: 'fallback', expiresAt: null };
  }
}
