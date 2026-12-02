// Vercel Function (Node.js runtime): POST /api/netstats (a player's measured record of a race). Logic: lib/server/netstats.ts.
import { handle } from '../lib/server/router.js';

export function POST(request: Request): Promise<Response> {
  return handle(request);
}
export function OPTIONS(request: Request): Promise<Response> {
  return handle(request);
}
