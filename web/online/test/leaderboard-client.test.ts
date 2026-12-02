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
import { RACER_NAME_MAX, randomRacerName, seededRandom } from '../../../online/lib/names/racer-names.js';
import {
  LeaderboardClient,
  LeaderboardError,
  loadIdentity,
  saveIdentity,
  type KeyValueStorage,
} from '../src/leaderboard-client.js';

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
    const a = loadIdentity(storage, 'TURBO');
    expect(a.secret).toMatch(/^[A-Za-z0-9_-]{43}$/);
    expect(a.name).toBe('TURBO');
    const again = loadIdentity(storage, 'OTHER');
    expect(again).toEqual(a);
    expect(loadIdentity(new MapStorage()).secret).not.toBe(a.secret);
    expect(loadIdentity(null).secret).toMatch(/^[A-Za-z0-9_-]{43}$/); // no storage: an identity for this page only
  });

  it('names a new browser with a random adjective + animal, once, and keeps it', () => {
    const storage = new MapStorage();
    const first = loadIdentity(storage, undefined, seededRandom(5));
    expect(first.name).toBe(randomRacerName(seededRandom(5)));
    expect(first.name).toMatch(/^[A-Z][a-z]+[A-Z][a-z]+$/);
    expect(first.name.length).toBeLessThanOrEqual(RACER_NAME_MAX);
    // stored: the next page load has the same name, whatever its random source says
    expect(loadIdentity(storage, undefined, seededRandom(6))).toEqual(first);
    expect(JSON.parse(storage.items.get('rush2049.leaderboards')!)).toEqual(first);
    // two fresh browsers: different names
    expect(loadIdentity(new MapStorage(), undefined, seededRandom(6)).name).not.toBe(first.name);
  });

  it("keeps the player's own choice over the random name", () => {
    const storage = new MapStorage();
    const id = loadIdentity(storage);
    id.name = 'Speedy';
    saveIdentity(storage, id);
    expect(loadIdentity(storage).name).toBe('Speedy');
    expect(loadIdentity(storage, 'OTHER').name).toBe('Speedy'); // a default never replaces a stored name
  });

  it('gives the old fixed default RACER a random name; a damaged entry gets a new identity', () => {
    const storage = new MapStorage();
    storage.setItem('rush2049.leaderboards', JSON.stringify({ secret: 's'.repeat(43), name: 'RACER' }));
    const id = loadIdentity(storage, undefined, seededRandom(9));
    expect(id).toEqual({ secret: 's'.repeat(43), name: randomRacerName(seededRandom(9)) });
    storage.setItem('rush2049.leaderboards', '{not json');
    expect(loadIdentity(storage).name).toMatch(/^[A-Z][a-z]+[A-Z][a-z]+$/);
  });

  it('works without storage: blocked reads and writes give a name for this page only', () => {
    const blocked: KeyValueStorage = {
      getItem: () => {
        throw new Error('SecurityError');
      },
      setItem: () => {
        throw new Error('QuotaExceededError');
      },
    };
    expect(loadIdentity(blocked, undefined, seededRandom(3)).name).toBe(randomRacerName(seededRandom(3)));
    expect(loadIdentity(null, undefined, seededRandom(3)).name).toBe(randomRacerName(seededRandom(3)));
  });

  it('keeps the CamelCase name the lobby took upper-cased', async () => {
    const lobby = localLobby();
    const browser = lobby.browser();
    const code = await lobby.invite();
    expect((await browser(`http://lobby/i/${code}`)).status).toBe(303);
    const storage = new MapStorage();
    const identity = loadIdentity(storage, undefined, seededRandom(11));
    const client = new LeaderboardClient('http://lobby', identity, browser);
    const r = await client.setName(identity.name);
    expect(r.name).toBe(identity.name.toUpperCase());
    expect(identity.name).toBe(randomRacerName(seededRandom(11)));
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
