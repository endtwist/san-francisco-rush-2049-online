// Vercel Function (Node.js runtime): /api/leaderboards and /api/leaderboards/:a[/:b] (rewritten here by vercel.json as
// /api/leaderboards?_a=:a&_b=:b). Logic: lib/server (router.ts, leaderboards.ts). Its limit is 60 s (vercel.json): a submission
// is verified in its own request, by a replay of the whole run (lib/server/run-verifier.ts).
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
