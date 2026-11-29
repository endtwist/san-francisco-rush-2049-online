/** Test helpers: a local lobby (the online/ dev server on the in-memory store) and clients for it. */
import { makeContext } from '../../../online/lib/server/context.js';
import { startDevServer } from '../../../online/dev/server.js';
import { LobbyClient } from '../src/lobby-client.js';

export interface LocalLobby {
  url: string;
  close(): Promise<void>;
}

/** A fresh lobby on 127.0.0.1:<random port>. The room list is not cached, so a new room shows at once. */
export async function startLobby(): Promise<LocalLobby> {
  const ctx = makeContext({ configOverrides: { listCacheMs: 0 } });
  const { server, url } = await startDevServer(0, ctx);
  return {
    url,
    close: () =>
      new Promise<void>((resolve) => {
        server.closeAllConnections();
        server.close(() => resolve());
      }),
  };
}

/** A client that looks like its own machine to the lobby's per-IP limits. */
export function clientFor(lobby: LocalLobby, index: number): LobbyClient {
  return new LobbyClient(lobby.url, { headers: { 'x-forwarded-for': `10.20.${index >> 8}.${index & 255}` } });
}
