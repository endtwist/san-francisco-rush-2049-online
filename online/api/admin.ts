// Vercel Function (Node.js runtime): the invites' remote admin, /api/admin/{list,create,revoke} (rewritten here by vercel.json as
// /api/admin?_action=). Needs `Authorization: Bearer <ADMIN_TOKEN>`; 404 while ADMIN_TOKEN is unset. Logic: lib/server/admin.ts.
import { handle } from '../lib/server/router.js';

export function GET(request: Request): Promise<Response> {
  return handle(request);
}
export function POST(request: Request): Promise<Response> {
  return handle(request);
}
