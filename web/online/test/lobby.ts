/** Test helpers: a local lobby (the online/ dev server on the in-memory store) and clients for it. */
import { makeContext, type ServerConfig } from '../../../online/lib/server/context.js';
import { createInvite } from '../../../online/lib/server/invites.js';
import { startDevServer } from '../../../online/dev/server.js';
import { LobbyClient } from '../src/lobby-client.js';

export interface LocalLobby {
  url: string;
  /** The invite session cookie (name=value) of a browser that opened this lobby's invite link: online play needs one. */
  inviteCookie: string;
  /** An invite link's code, for tests that open one themselves. */
  inviteCode: string;
  close(): Promise<void>;
}

/** A fresh lobby on 127.0.0.1:<random port>. The room list is not cached, so a new room shows at once. */
export async function startLobby(config: Partial<ServerConfig> = {}): Promise<LocalLobby> {
  const ctx = makeContext({ configOverrides: { listCacheMs: 0, ...config } });
  const { server, url } = await startDevServer(0, ctx);
  const { code } = await createInvite(ctx, { label: 'web/online tests' });
  const opened = await fetch(`${url}/i/${code}`, { redirect: 'manual' });
  const inviteCookie = (opened.headers.get('set-cookie') ?? '').split(';')[0];
  return {
    url,
    inviteCookie,
    inviteCode: code,
    close: () =>
      new Promise<void>((resolve) => {
        server.closeAllConnections();
        server.close(() => resolve());
      }),
  };
}

/** A client that looks like its own machine to the lobby's per-IP limits, holding the invite cookie unless `invited` is false. */
export function clientFor(lobby: LocalLobby, index: number, invited = true, browserSecret?: string): LobbyClient {
  return new LobbyClient(lobby.url, {
    browserSecret,
    headers: {
      'x-forwarded-for': `10.20.${index >> 8}.${index & 255}`,
      ...(invited ? { cookie: lobby.inviteCookie } : {}),
    },
  });
}
