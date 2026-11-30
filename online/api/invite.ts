// Vercel Function (Node.js runtime): invite links. /i/:code and /?invite=:code are rewritten here by vercel.json as
// /api/invite?code=:code (redeem, set the session cookie, redirect to /); POST {code} redeems for the page's script; GET without
// a code says whether this browser holds an invite. Logic: lib/server/invites.ts.
import { handle } from '../lib/server/router.js';

export function GET(request: Request): Promise<Response> {
  return handle(request);
}
export function POST(request: Request): Promise<Response> {
  return handle(request);
}
export function OPTIONS(request: Request): Promise<Response> {
  return handle(request);
}
