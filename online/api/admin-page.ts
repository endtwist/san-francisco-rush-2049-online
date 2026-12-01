// Vercel Function (Node.js runtime): the invites' admin page, /admin (rewritten here by vercel.json). The page holds no secrets;
// it asks for the admin token. 404 while ADMIN_TOKEN is unset. Logic: lib/server/admin.ts and admin-page.ts.
import { handle } from '../lib/server/router.js';

export function GET(request: Request): Promise<Response> {
  return handle(request);
}
