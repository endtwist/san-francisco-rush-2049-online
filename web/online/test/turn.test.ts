import { afterAll, beforeAll, describe, expect, it } from 'vitest';
import { LobbyError, type TurnCredentials } from '../src/lobby-client.js';
import { DEFAULT_STUN, iceServers } from '../src/turn.js';
import { clientFor, startLobby, type LocalLobby } from './lobby.js';

const turnServers = [{ urls: ['turn:turn.example:3478?transport=udp'], username: 'u', credential: 'c' }];

describe('iceServers', () => {
  it('uses minted TURN credentials', async () => {
    const creds: TurnCredentials = { iceServers: turnServers, ttl: 600, expiresAt: 123 };
    expect(await iceServers({ turn: () => Promise.resolve(creds) })).toEqual({
      iceServers: turnServers,
      source: 'turn',
      expiresAt: 123,
    });
  });

  it('falls back to the STUN servers of a 503 turn_not_configured', async () => {
    const stun = [{ urls: ['stun:stun.example:3478'] }];
    const err = new LobbyError(503, 'turn_not_configured', 'no TURN', { iceServers: stun });
    expect(await iceServers({ turn: () => Promise.reject(err) })).toEqual({
      iceServers: stun,
      source: 'stun-only',
      expiresAt: null,
    });
  });

  it('falls back to public STUN when the lobby is unreachable', async () => {
    const err = new LobbyError(0, 'network', 'down');
    expect(await iceServers({ turn: () => Promise.reject(err) })).toEqual({
      iceServers: DEFAULT_STUN,
      source: 'fallback',
      expiresAt: null,
    });
  });

  describe('against the local lobby (no TURN key)', () => {
    let lobby: LocalLobby;
    beforeAll(async () => {
      lobby = await startLobby();
    });
    afterAll(() => lobby.close());
    it('is STUN only', async () => {
      const c = clientFor(lobby, 1);
      await c.createSession('HOTEL');
      const cfg = await iceServers(c);
      expect(cfg.source).toBe('stun-only');
      expect(cfg.iceServers[0].urls[0]).toMatch(/^stun:/);
    });
  });
});
