/** HTTP helpers shared by the functions: JSON responses, typed errors, body parsing, client IP. */

export class HttpError extends Error {
  constructor(
    readonly status: number,
    readonly code: string,
    message?: string,
    readonly headers: Record<string, string> = {},
    /** Extra fields for the JSON error body. */
    readonly extra: Record<string, unknown> = {},
  ) {
    super(message ?? code);
  }
}

export const bad = (code: string, message?: string) => new HttpError(400, code, message);
export const unauthorized = (message = 'missing or invalid session token') =>
  new HttpError(401, 'unauthorized', message);
export const forbidden = (code: string, message?: string) => new HttpError(403, code, message);
export const notFound = (code = 'not_found', message?: string) => new HttpError(404, code, message);
export const conflict = (code: string, message?: string) => new HttpError(409, code, message);

export function json(body: unknown, status = 200, headers: Record<string, string> = {}): Response {
  return new Response(JSON.stringify(body), {
    status,
    headers: { 'content-type': 'application/json; charset=utf-8', 'cache-control': 'no-store', ...headers },
  });
}

export function errorResponse(e: unknown): Response {
  if (e instanceof HttpError)
    return json({ error: e.code, message: e.message, ...e.extra }, e.status, e.headers);
  console.error('[online] internal error', e);
  return json({ error: 'internal', message: 'internal error' }, 500);
}

const MAX_BODY = 32 * 1024;
/** A leaderboard submission: its deflated input log (a 15-minute run of a stick moved every field stays well below this). */
export const MAX_SUBMISSION_BODY = 512 * 1024;

export async function readJson(req: Request, maxBytes = MAX_BODY): Promise<Record<string, unknown>> {
  const len = Number(req.headers.get('content-length') ?? '0');
  if (len > maxBytes) throw new HttpError(413, 'body_too_large', `body over ${maxBytes} bytes`);
  const text = await req.text();
  if (text.length > maxBytes) throw new HttpError(413, 'body_too_large', `body over ${maxBytes} bytes`);
  if (text.trim() === '') return {};
  let v: unknown;
  try {
    v = JSON.parse(text);
  } catch {
    throw bad('bad_json', 'body is not valid JSON');
  }
  if (typeof v !== 'object' || v === null || Array.isArray(v))
    throw bad('bad_json', 'body must be a JSON object');
  return v as Record<string, unknown>;
}

/** Client IP as Vercel reports it (x-real-ip / x-forwarded-for are set by Vercel's edge, not the client). */
export function clientIp(req: Request): string {
  const real = req.headers.get('x-real-ip');
  if (real) return real.trim();
  const fwd = req.headers.get('x-forwarded-for');
  if (fwd) return fwd.split(',')[0].trim();
  return 'local';
}

export function bearer(req: Request): string | null {
  const h = req.headers.get('authorization');
  if (!h) return null;
  const m = /^Bearer\s+([A-Za-z0-9_-]{20,128})$/.exec(h.trim());
  return m ? m[1] : null;
}
