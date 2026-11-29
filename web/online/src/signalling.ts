/**
 * SignalChannel: WebRTC signalling through the lobby's mailboxes (POST/GET /api/signal). Messages to another
 * member of the room are POSTed; this player's own mailbox is drained by a long-poll loop that repeats until
 * stop() (each poll waits up to `waitMs` on the server, which caps it at 8 s).
 */
import type { LobbyClient, SignalKind, SignalMessage } from './lobby-client.js';

export interface SignalChannelOptions {
  /** Long-poll wait per request (ms). */
  waitMs?: number;
  /** Pause after a failed poll before the next one (ms). */
  retryMs?: number;
}

export class SignalChannel {
  private running = false;
  private abort: AbortController | null = null;
  private loop: Promise<void> | null = null;
  private readonly waitMs: number;
  private readonly retryMs: number;
  /** Polls that failed (network or server errors); the loop keeps going. */
  failures = 0;

  constructor(
    private readonly client: Pick<LobbyClient, 'sendSignal' | 'pollSignals'>,
    readonly roomId: string,
    opts: SignalChannelOptions = {},
  ) {
    this.waitMs = opts.waitMs ?? 8000;
    this.retryMs = opts.retryMs ?? 500;
  }

  send(toPlayerId: string, kind: SignalKind, data: string): Promise<{ id: string }> {
    return this.client.sendSignal({ roomId: this.roomId, to: toPlayerId, kind, data });
  }

  /** Start draining the mailbox; every message goes to onMessage in arrival order. */
  start(onMessage: (m: SignalMessage) => void): void {
    if (this.running) return;
    this.running = true;
    this.loop = (async () => {
      while (this.running) {
        this.abort = new AbortController();
        try {
          const msgs = await this.client.pollSignals(this.roomId, this.waitMs, this.abort.signal);
          for (const m of msgs) if (this.running) onMessage(m);
        } catch {
          if (!this.running) break;
          this.failures++;
          await new Promise((r) => setTimeout(r, this.retryMs));
        }
      }
    })();
  }

  /** Stop the loop and abort the poll in flight. */
  async stop(): Promise<void> {
    this.running = false;
    this.abort?.abort();
    await this.loop;
    this.loop = null;
  }
}
