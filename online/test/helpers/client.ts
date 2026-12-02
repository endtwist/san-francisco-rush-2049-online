/** A tiny API client for tests: in-process (router.handle) or over HTTP (dev server). */
import type { Ctx } from '../../lib/server/context.js';
import { createInvite } from '../../lib/server/invites.js';
import { handle } from '../../lib/server/router.js';
import { PROTOCOL_HEADER, PROTOCOL_VERSION } from '../../lib/protocol/types.js';

export type Transport = (req: Request) => Promise<Response>;

export const inProcess =
  (ctx: Ctx): Transport =>
  (req) =>
    handle(req, ctx);
export const overHttp = (): Transport => (req) => fetch(req);

export interface Reply<T = any> {
  status: number;
  body: T;
  headers: Headers;
}

/** A new invite in the context's store; returns its code (the link is /i/<code>). */
export async function testInvite(ctx: Ctx, label = 'test'): Promise<string> {
  return (await createInvite(ctx, { label })).code;
}

/** The name=value of a Set-Cookie header. */
export const cookieOf = (setCookie: string | null): string => (setCookie ?? '').split(';')[0];

const cookiesByStore = new WeakMap<object, Promise<string>>();

/** An invite session cookie (name=value) for tests that build their own requests: one invite opened once per store. */
export function inviteCookie(ctx: Ctx): Promise<string> {
  let cookie = cookiesByStore.get(ctx.store);
  if (!cookie) {
    cookie = testInvite(ctx).then(async (code) => {
      const res = await handle(
        new Request(`http://test/i/${code}`, { headers: { 'x-forwarded-for': '10.255.0.1' } }),
        ctx,
      );
      return cookieOf(res.headers.get('set-cookie'));
    });
    cookiesByStore.set(ctx.store, cookie);
  }
  return cookie;
}

export class Player {
  token = '';
  playerId = '';
  /** The invite session cookie (name=value), sent with every call once the player opened an invite link. */
  cookie = '';
  /** The protocol version the player's page plays (the lobby's own unless a test says otherwise). */
  protocol = PROTOCOL_VERSION;
  constructor(
    readonly name: string,
    private base: string,
    private t: Transport,
    readonly ip: string,
  ) {}

  async call<T = any>(method: string, path: string, body?: unknown, auth = true): Promise<Reply<T>> {
    const headers: Record<string, string> = { 'x-forwarded-for': this.ip, [PROTOCOL_HEADER]: String(this.protocol) };
    if (auth && this.token) headers.authorization = `Bearer ${this.token}`;
    if (this.cookie) headers.cookie = this.cookie;
    if (body !== undefined) headers['content-type'] = 'application/json';
    const res = await this.t(
      new Request(this.base + path, {
        method,
        headers,
        body: body === undefined ? undefined : JSON.stringify(body),
      }),
    );
    const text = await res.text();
    return { status: res.status, body: text ? JSON.parse(text) : null, headers: res.headers };
  }

  /** Open an invite link (/i/<code>) as a browser would: keep the cookie it sets. Returns the redirect's location. */
  async openInvite(code: string): Promise<string> {
    const res = await this.t(
      new Request(`${this.base}/i/${code}`, {
        headers: { 'x-forwarded-for': this.ip, ...(this.cookie ? { cookie: this.cookie } : {}) },
        redirect: 'manual',
      }),
    );
    if (res.status !== 303) throw new Error(`invite link ${this.name}: ${res.status}`);
    const set = res.headers.get('set-cookie');
    if (set) this.cookie = cookieOf(set);
    return res.headers.get('location') ?? '';
  }

  /** Open the invite link (when given), then make a lobby session. */
  async login(extra: Record<string, unknown> = {}, invite?: string): Promise<this> {
    if (invite) {
      const where = await this.openInvite(invite);
      if (where !== '/') throw new Error(`invite link ${this.name}: ${where}`);
    }
    const r = await this.call('POST', '/api/session', { name: this.name, ...extra }, false);
    if (r.status !== 201) throw new Error(`login ${this.name}: ${r.status} ${JSON.stringify(r.body)}`);
    this.token = r.body.token;
    this.playerId = r.body.playerId;
    return this;
  }

  /** call() that throws unless the status is as expected; returns the body. */
  async ok<T = any>(method: string, path: string, body?: unknown, expect = [200, 201]): Promise<T> {
    const r = await this.call<T>(method, path, body);
    if (!expect.includes(r.status))
      throw new Error(`${this.name} ${method} ${path}: ${r.status} ${JSON.stringify(r.body)}`);
    return r.body;
  }
}
