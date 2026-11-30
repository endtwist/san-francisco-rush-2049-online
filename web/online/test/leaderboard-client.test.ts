/**
 * The page's leaderboard identity and client (src/leaderboard-client.ts) against the lobby's real router (online/lib/server),
 * in process, with a stand-in verifier: the secret is made once and kept, the name is claimed through it, and another
 * browser's secret cannot post under that name.
 */
import { describe, expect, it } from 'vitest';
import { makeContext } from '../../../online/lib/server/context.js';
import { createInvite } from '../../../online/lib/server/invites.js';
import { MemoryStore } from '../../../online/lib/server/memory-store.js';
import { handle } from '../../../online/lib/server/router.js';
import { LeaderboardClient, LeaderboardError, loadIdentity, type KeyValueStorage } from '../src/leaderboard-client.js';

class MapStorage implements KeyValueStorage {
  readonly items = new Map<string, string>();
  getItem(k: string) {
    return this.items.get(k) ?? null;
  }
  setItem(k: string, v: string) {
    this.items.set(k, v);
  }
}

/** The lobby's router in process, and a fetch per browser with its own cookie jar (the invite session cookie). */
function localLobby() {
  const ctx = makeContext({ env: {}, store: new MemoryStore(), verifier: null });
  let ip = 0;
  const browser = () => {
    let cookie = '';
    return (async (input: string | URL | Request, init?: RequestInit) => {
      const req = new Request(input, init);
      req.headers.set('x-forwarded-for', `10.3.0.${++ip}`);
      if (cookie) req.headers.set('cookie', cookie);
      const res = await handle(req, ctx);
      const set = res.headers.get('set-cookie');
      if (set) cookie = set.split(';')[0];
      return res;
    }) as typeof fetch;
  };
  return { browser, invite: async () => (await createInvite(ctx, { label: 'test' })).code };
}

describe('leaderboard identity', () => {
  it('makes a secret once and keeps it with the name', () => {
    const storage = new MapStorage();
    const a = loadIdentity(storage, 'RACER');
    expect(a.secret).toMatch(/^[A-Za-z0-9_-]{43}$/);
    expect(a.name).toBe('RACER');
    const again = loadIdentity(storage, 'OTHER');
    expect(again).toEqual(a);
    expect(loadIdentity(new MapStorage()).secret).not.toBe(a.secret);
    expect(loadIdentity(null).secret).toMatch(/^[A-Za-z0-9_-]{43}$/); // no storage: an identity for this page only
  });

  it('claims the name through the lobby; another browser cannot take it', async () => {
    const lobby = localLobby();
    const [myBrowser, theirBrowser] = [lobby.browser(), lobby.browser()];
    const mine = new LeaderboardClient('http://lobby', loadIdentity(new MapStorage(), 'TURBO'), myBrowser);
    const theirs = new LeaderboardClient('http://lobby', loadIdentity(new MapStorage(), 'TURBO'), theirBrowser);
    // the boards' writes need an invite: open the link in each browser first
    expect(await mine.setName('turbo').catch((e: unknown) => (e as LeaderboardError).code)).toBe('invite_required');
    const code = await lobby.invite();
    for (const b of [myBrowser, theirBrowser]) expect((await b(`http://lobby/i/${code}`)).status).toBe(303);
    const r = await mine.setName('turbo');
    expect(r.name).toBe('TURBO');
    expect(mine.playerId).toMatch(/^lp[0-9a-f]{20}$/);
    const err = await theirs.setName('TURBO').catch((e: unknown) => e);
    expect(err).toBeInstanceOf(LeaderboardError);
    expect((err as LeaderboardError).code).toBe('name_taken');
    const boards = await mine.boards();
    expect(boards.boards).toHaveLength(6 * 3 * 2 + 4);
    expect(boards.buildId).toBeNull();
    const view = await mine.board('race-lap.t2.backward');
    expect(view).toMatchObject({ total: 0, entries: [], you: null });
  });
});
