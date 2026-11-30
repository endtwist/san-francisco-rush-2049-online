/**
 * The ghost re-validation of a deploy (lib/server/revalidate.ts): steps POST /api/leaderboards/revalidate on the new
 * deployment until every kept run is checked, then prints the report. Idempotent and resumable: a second run, or one after an
 * interruption, replays only the runs left.
 *
 *   LEADERBOARD_ADMIN_TOKEN=... npx tsx dev/revalidate-ghosts.ts --url https://<deployment> [--runs-per-step 20] [--json out.json]
 *
 * Exit 0 when done (flagged runs are listed, not an error: their entries keep their places, their ghosts are not offered on the
 * new build), 1 on an error or when it gave up waiting. 429 and 503 answers are waited out (retry-after).
 */
import { writeFileSync } from 'node:fs';

interface Report {
  buildId: string;
  runs: number;
  checked: number;
  valid: number;
  carried: number;
  remaining: number;
  done: boolean;
  replayedNow: number;
  stepMs: number;
  flagged: { runId: string; boards: string[]; reason: string; stored: unknown; replayed: unknown }[];
}

function arg(name: string, fallback?: string): string | undefined {
  const i = process.argv.indexOf(`--${name}`);
  return i >= 0 ? process.argv[i + 1] : fallback;
}

const sleep = (ms: number) => new Promise((r) => setTimeout(r, ms));

async function main(): Promise<number> {
  const url = arg('url', process.env.LOBBY_URL)?.replace(/\/+$/, '');
  const token = process.env.LEADERBOARD_ADMIN_TOKEN;
  if (!url || !token) {
    console.error(
      'usage: LEADERBOARD_ADMIN_TOKEN=... revalidate-ghosts.ts --url <lobby> [--runs-per-step N] [--json FILE]',
    );
    return 1;
  }
  const maxRuns = Number(arg('runs-per-step', '20'));
  const maxWaits = 60;
  let waits = 0;
  for (;;) {
    const res = await fetch(`${url}/api/leaderboards/revalidate`, {
      method: 'POST',
      headers: { authorization: `Bearer ${token}`, 'content-type': 'application/json' },
      body: JSON.stringify({ maxRuns }),
    });
    if (res.status === 429 || res.status === 503) {
      const body = (await res.json().catch(() => ({}))) as { error?: string };
      if (body.error === 'revalidate_not_configured' || body.error === 'verifier_not_configured') {
        console.error(`revalidate: ${body.error}`);
        return 1;
      }
      if (++waits > maxWaits) {
        console.error('revalidate: gave up waiting for the lobby');
        return 1;
      }
      await sleep(Number(res.headers.get('retry-after') ?? '5') * 1000);
      continue;
    }
    if (!res.ok) {
      console.error(`revalidate: ${res.status} ${await res.text()}`);
      return 1;
    }
    const r = (await res.json()) as Report;
    console.log(
      `build ${r.buildId}: ${r.checked}/${r.runs} checked, ${r.valid} valid (${r.carried} carried over), ` +
        `${r.flagged.length} flagged, ${r.remaining} left (this step: ${r.replayedNow} replayed in ${r.stepMs} ms)`,
    );
    if (r.done) {
      for (const f of r.flagged)
        console.log(
          `FLAGGED ${f.runId} ${f.reason} boards=${f.boards.join(',')} stored=${JSON.stringify(f.stored)} replayed=${JSON.stringify(f.replayed)}`,
        );
      const out = arg('json');
      if (out) writeFileSync(out, JSON.stringify(r, null, 2));
      return 0;
    }
  }
}

process.exitCode = await main();
