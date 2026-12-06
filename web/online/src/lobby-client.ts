/**
 * LobbyClient: the web host's client for the lobby backend (online/README.md "Endpoints"). JSON over HTTP,
 * one method per endpoint, typed against the server's own types. Errors become a LobbyError carrying the
 * HTTP status, the backend's error code and the whole error body (the TURN 503 puts STUN servers in it).
 */
import type {
  HostTermView,
  MatchRequest,
  RaceResults,
  Mode,
  Region,
  Room,
  RoomSettings,
  RoomSummary,
} from '../../../online/lib/server/rooms.js';
import type { HostTermSignal, SignalKind, SignalMessage } from '../../../online/lib/server/signal.js';
import { PROTOCOL_HEADER, PROTOCOL_VERSION } from '../../../online/lib/protocol/types.js';
import type { IceServer } from '../../../online/lib/server/turn.js';

export type {
  HostTermSignal,
  HostTermView,
  MatchRequest,
  RaceResults,
  Mode,
  Region,
  Room,
  RoomSettings,
  RoomSummary,
  SignalKind,
  SignalMessage,
  IceServer,
};

/** A room as members see it: everything but the kick list, plus a version stamp. */
export type RoomView = Omit<Room, 'kicked'> & { ver: number };

export class LobbyError extends Error {
  constructor(
    readonly status: number,
    readonly code: string,
    message: string,
    readonly body: Record<string, unknown> = {},
  ) {
    super(message);
    this.name = 'LobbyError';
  }
}

/** status 0: the request never got an answer (network down, server gone). */
export const NETWORK_ERROR = 'network';

export interface LobbyClientOptions {
  fetch?: typeof fetch;
  /** Extra headers on every request (tests: x-forwarded-for to simulate distinct clients). */
  headers?: Record<string, string>;
  /** A session token kept from an earlier visit. */
  token?: string;
  /**
   * The browser's identity secret (leaderboard-client.ts loadIdentity): sent when a session is made, so the lobby gives this browser
   * the same player id on every visit and a reloaded page takes back its room seat (online/lib/server/sessions.ts).
   */
  browserSecret?: string;
}

export interface Health {
  ok: boolean;
  version: string;
  protocolVersion: number;
  store: string;
  turnConfigured: boolean;
  time: number;
}

export interface SessionInfo {
  token: string;
  playerId: string;
  name: string;
}

export interface ListFilter {
  mode?: Mode;
  track?: number;
  region?: Region;
  freeSeats?: boolean;
  compat?: string;
  limit?: number;
}

export interface CreateRoomOptions {
  name?: string;
  visibility?: 'public' | 'private';
  region?: Region;
  settings?: Partial<RoomSettings>;
}

export interface QuickMatchOptions {
  mode?: Mode;
  track?: number;
  region?: Region;
}

export interface ReadyOptions {
  ready?: boolean;
  car?: number;
  colour?: number;
  /** Battle: the TEAM row's team (0-3; -1 none). */
  team?: number;
}

export type SettingsPatch = Partial<RoomSettings> & {
  name?: string;
  visibility?: 'public' | 'private';
  region?: Region;
};

export interface TurnCredentials {
  iceServers: IceServer[];
  ttl: number;
  expiresAt: number;
}

interface RequestOptions {
  auth?: boolean;
  signal?: AbortSignal;
}

export class LobbyClient {
  token: string | null;
  playerId: string | null = null;
  name: string | null = null;
  private readonly fetchFn: typeof fetch;
  private readonly baseUrl: string;
  private readonly extraHeaders: Record<string, string>;
  private readonly browserSecret: string | null;

  constructor(baseUrl: string, opts: LobbyClientOptions = {}) {
    this.baseUrl = baseUrl.replace(/\/+$/, '');
    this.fetchFn = opts.fetch ?? ((input, init) => globalThis.fetch(input, init));
    this.extraHeaders = opts.headers ?? {};
    this.token = opts.token ?? null;
    this.browserSecret = opts.browserSecret ?? null;
  }

  async request<T>(method: string, path: string, body?: unknown, opts: RequestOptions = {}): Promise<T> {
    // the lobby turns away a page of another protocol version (online/lib/server/router.ts checkProtocol: "please reload")
    const headers: Record<string, string> = { [PROTOCOL_HEADER]: String(PROTOCOL_VERSION), ...this.extraHeaders };
    if ((opts.auth ?? true) && this.token) headers.authorization = `Bearer ${this.token}`;
    if (body !== undefined) headers['content-type'] = 'application/json';
    let res: Response;
    try {
      res = await this.fetchFn(this.baseUrl + path, {
        method,
        headers,
        body: body === undefined ? undefined : JSON.stringify(body),
        signal: opts.signal,
        // the invite session cookie (online/lib/server/invites.ts), also when the lobby is on another origin
        credentials: 'include',
      });
    } catch (e) {
      if (opts.signal?.aborted) throw e;
      throw new LobbyError(0, NETWORK_ERROR, `lobby unreachable: ${(e as Error).message}`);
    }
    const text = await res.text();
    let parsed: unknown = null;
    if (text) {
      try {
        parsed = JSON.parse(text);
      } catch {
        throw new LobbyError(res.status, 'bad_response', `not JSON (${res.status})`);
      }
    }
    if (!res.ok) {
      const b = (parsed ?? {}) as Record<string, unknown>;
      throw new LobbyError(
        res.status,
        typeof b.error === 'string' ? b.error : `http_${res.status}`,
        typeof b.message === 'string' ? b.message : res.statusText,
        b,
      );
    }
    return parsed as T;
  }

  // ------------------------------------------------------------------ health and session

  health(): Promise<Health> {
    return this.request('GET', '/api/health', undefined, { auth: false });
  }

  async createSession(name: string, buildHash?: string): Promise<SessionInfo> {
    const s = await this.request<SessionInfo>(
      'POST',
      '/api/session',
      { name, buildHash, ...(this.browserSecret ? { secret: this.browserSecret } : {}) },
      { auth: false },
    );
    this.token = s.token;
    this.playerId = s.playerId;
    this.name = s.name;
    return s;
  }

  async getSession(): Promise<{ playerId: string; name: string; roomId: string | null }> {
    const s = await this.request<{ playerId: string; name: string; roomId: string | null }>(
      'GET',
      '/api/session',
    );
    this.playerId = s.playerId;
    this.name = s.name;
    return s;
  }

  async rename(name: string): Promise<{ playerId: string; name: string }> {
    const s = await this.request<{ playerId: string; name: string }>('PUT', '/api/session', { name });
    this.name = s.name;
    return s;
  }

  // ------------------------------------------------------------------ rooms

  async listRooms(filter: ListFilter = {}): Promise<RoomSummary[]> {
    const q = new URLSearchParams();
    if (filter.mode) q.set('mode', filter.mode);
    if (filter.track !== undefined) q.set('track', String(filter.track));
    if (filter.region) q.set('region', filter.region);
    if (filter.freeSeats) q.set('freeSeats', '1');
    if (filter.compat) q.set('compat', filter.compat);
    if (filter.limit !== undefined) q.set('limit', String(filter.limit));
    const qs = q.toString();
    const r = await this.request<{ rooms: RoomSummary[] }>(
      'GET',
      `/api/rooms${qs ? `?${qs}` : ''}`,
      undefined,
      {
        auth: false,
      },
    );
    return r.rooms;
  }

  async createRoom(opts: CreateRoomOptions = {}): Promise<RoomView> {
    return (await this.request<{ room: RoomView }>('POST', '/api/rooms', opts)).room;
  }

  async joinRoom(roomId: string, code?: string): Promise<RoomView> {
    return (
      await this.request<{ room: RoomView }>('POST', `/api/rooms/${enc(roomId)}/join`, code ? { code } : {})
    ).room;
  }

  async joinByCode(code: string): Promise<RoomView> {
    return (await this.request<{ room: RoomView }>('POST', '/api/rooms/join', { code })).room;
  }

  async quickMatch(opts: QuickMatchOptions = {}): Promise<{ room: RoomView; created: boolean }> {
    return this.request('POST', '/api/rooms/quick', opts);
  }

  async getRoom(roomId: string, code?: string): Promise<RoomView> {
    const qs = code ? `?code=${enc(code)}` : '';
    return (await this.request<{ room: RoomView }>('GET', `/api/rooms/${enc(roomId)}${qs}`)).room;
  }

  getMatch(
    roomId: string,
  ): Promise<{ phase: Room['phase']; raceNo: number; match: MatchRequest | null; hostTerm: HostTermView | null }> {
    return this.request('GET', `/api/rooms/${enc(roomId)}/match`);
  }

  /** The match's host has been silent (lib/protocol/host-term.ts): the answer is the host term as it stands. */
  reportHostLost(
    roomId: string,
    report: { matchId: string; term: number; hostSeat: number; humans: number[]; next: number },
  ): Promise<HostTermView> {
    return this.request('POST', `/api/rooms/${enc(roomId)}/host-lost`, report);
  }

  async ready(roomId: string, opts: ReadyOptions): Promise<RoomView> {
    return (await this.request<{ room: RoomView }>('POST', `/api/rooms/${enc(roomId)}/ready`, opts)).room;
  }

  leave(roomId: string): Promise<{ closed: boolean }> {
    return this.request('POST', `/api/rooms/${enc(roomId)}/leave`, {});
  }

  /**
   * Leave from a closing page (pagehide): best effort, with navigator.sendBeacon, which outlives the page but sends no headers, so the
   * token goes in a text/plain body (a CORS-simple request). Returns whether the browser queued it.
   */
  leaveBeacon(roomId: string, send: (url: string, body: Blob) => boolean): boolean {
    if (!this.token) return false;
    const body = new Blob([JSON.stringify({ token: this.token })], { type: 'text/plain' });
    return send(`${this.baseUrl}/api/rooms/${enc(roomId)}/leave`, body);
  }

  async settings(roomId: string, patch: SettingsPatch): Promise<RoomView> {
    return (await this.request<{ room: RoomView }>('POST', `/api/rooms/${enc(roomId)}/settings`, patch)).room;
  }

  async kick(roomId: string, playerId: string): Promise<RoomView> {
    return (await this.request<{ room: RoomView }>('POST', `/api/rooms/${enc(roomId)}/kick`, { playerId }))
      .room;
  }

  async transferHost(roomId: string, playerId: string): Promise<RoomView> {
    return (await this.request<{ room: RoomView }>('POST', `/api/rooms/${enc(roomId)}/host`, { playerId }))
      .room;
  }

  async start(roomId: string): Promise<RoomView> {
    return (await this.request<{ room: RoomView }>('POST', `/api/rooms/${enc(roomId)}/start`, {})).room;
  }

  /** The host's end of the race; with the race's results (a circuit series keeps the standings and starts its next race). */
  async finish(roomId: string, results?: RaceResults): Promise<RoomView> {
    return (
      await this.request<{ room: RoomView }>(
        'POST',
        `/api/rooms/${enc(roomId)}/finish`,
        results ? { results } : {},
      )
    ).room;
  }

  /** This player's measured record of a race (web/online/src/net-stats.ts NetStats.summary; online/lib/server/netstats.ts). */
  async netStats(matchId: string, seat: number, summary: Record<string, unknown>): Promise<{ id: string }> {
    return this.request('POST', '/api/netstats', { matchId, seat, summary });
  }

  /** A link's parts for a friend (the page's "Copy invite"): the room's code and a room invite code (null when the lobby needs none). */
  roomInvite(roomId: string): Promise<{ roomCode: string; invite: string | null }> {
    return this.request('POST', `/api/rooms/${enc(roomId)}/invite`, {});
  }

  async rematch(roomId: string): Promise<RoomView> {
    return (await this.request<{ room: RoomView }>('POST', `/api/rooms/${enc(roomId)}/rematch`, {})).room;
  }

  heartbeat(roomId: string): Promise<{ ok: true }> {
    return this.request('POST', `/api/rooms/${enc(roomId)}/heartbeat`, {});
  }

  // ------------------------------------------------------------------ signalling and TURN

  sendSignal(msg: { roomId: string; to: string; kind: SignalKind; data: string }): Promise<{ id: string }> {
    return this.request('POST', '/api/signal', msg);
  }

  async pollSignals(roomId: string, waitMs = 0, signal?: AbortSignal): Promise<SignalMessage[]> {
    const r = await this.request<{ messages: SignalMessage[] }>(
      'GET',
      `/api/signal?roomId=${enc(roomId)}&wait=${Math.max(0, Math.floor(waitMs))}`,
      undefined,
      { signal },
    );
    return r.messages;
  }

  turn(): Promise<TurnCredentials> {
    return this.request('POST', '/api/turn', {});
  }
}

const enc = encodeURIComponent;
