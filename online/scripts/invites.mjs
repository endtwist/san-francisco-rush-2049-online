#!/usr/bin/env node
// online/scripts/invites.mjs -- the invite links' admin: create, list and revoke invites in the deployment's Redis (Upstash), with
// the same keys and rules as the lobby (lib/server/invites.ts, loaded through tsx). Run from online/ after `npm install`.
//
//   node scripts/invites.mjs create --label "ALEX" [--max-uses 2] [--expires 14d|48h|2026-12-31] [--host https://<deployment>]
//   node scripts/invites.mjs list [--json]
//   node scripts/invites.mjs revoke <invite id>
//
// Remote: --remote https://<deployment> (or INVITE_REMOTE) calls the deployment's admin API (/api/admin/..., lib/server/admin.ts)
// instead of Redis, with the admin token from --token or ADMIN_TOKEN (or ADMIN_TOKEN in the env file). Use it when the Redis
// variables are Vercel "sensitive" ones, which `vercel env pull` leaves blank.
//
// Redis: KV_REST_API_URL / KV_REST_API_TOKEN (or UPSTASH_REDIS_REST_URL / _TOKEN) from the environment, else from the first of
// --env-file <path>, .env.local, .env.development.local or .env in online/ (what `vercel env pull` writes). The link's host:
// --host, else INVITE_BASE_URL. A code is printed once, at creation; the store keeps only its hash.
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { tsImport } from 'tsx/esm/api';

const onlineDir = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const USAGE = `usage:
  node scripts/invites.mjs create --label NAME [--max-uses N] [--expires 14d|48h|YYYY-MM-DD] [--host https://<deployment>]
  node scripts/invites.mjs list [--json]
  node scripts/invites.mjs revoke <invite id>
options: --env-file <path> (default: .env.local, .env.development.local or .env in online/)
         --remote https://<deployment> (or INVITE_REMOTE) and --token <admin token> (or ADMIN_TOKEN): use the deployment's
         admin API instead of Redis`;

function parseArgs(argv) {
  const positional = [];
  const flags = {};
  for (let i = 0; i < argv.length; i++) {
    const a = argv[i];
    if (!a.startsWith('--')) positional.push(a);
    else if (a === '--json') flags.json = true;
    else if (i + 1 < argv.length) flags[a.slice(2)] = argv[++i];
    else fail(`${a} needs a value`);
  }
  return { positional, flags };
}

function fail(message) {
  console.error(message);
  process.exit(1);
}

function loadRedisEnv(envFile) {
  const has = () =>
    (process.env.KV_REST_API_URL && process.env.KV_REST_API_TOKEN) ||
    (process.env.UPSTASH_REDIS_REST_URL && process.env.UPSTASH_REDIS_REST_TOKEN);
  if (envFile) {
    if (!fs.existsSync(envFile)) fail(`no such env file: ${envFile}`);
    process.loadEnvFile(envFile);
  } else if (!has()) {
    for (const name of ['.env.local', '.env.development.local', '.env']) {
      const p = path.join(onlineDir, name);
      if (fs.existsSync(p)) {
        process.loadEnvFile(p);
        if (has()) break;
      }
    }
  }
  if (!has())
    fail(
      'no Redis configured: set KV_REST_API_URL and KV_REST_API_TOKEN (or run `vercel env pull` in online/, or pass --env-file)',
    );
}

/** 14d, 48h, 90m, or a date / date-time; returns ms. */
function parseExpiry(text, now) {
  const rel = /^(\d+)\s*([dhm])$/.exec(text);
  if (rel) return now + Number(rel[1]) * { d: 86_400_000, h: 3_600_000, m: 60_000 }[rel[2]];
  const t = Date.parse(text);
  if (Number.isNaN(t)) fail(`--expires: "${text}" is not 14d, 48h, 90m or a date`);
  return t;
}

/** The env file's variables, loaded without overriding the shell's (for ADMIN_TOKEN / INVITE_REMOTE in remote mode). */
function loadEnvFileIfAny(envFile) {
  if (envFile) {
    if (!fs.existsSync(envFile)) fail(`no such env file: ${envFile}`);
    process.loadEnvFile(envFile);
    return;
  }
  for (const name of ['.env.local', '.env.development.local', '.env']) {
    const p = path.join(onlineDir, name);
    if (fs.existsSync(p)) {
      process.loadEnvFile(p);
      return;
    }
  }
}

/** A client for the deployment's admin API. */
function remoteAdmin(base, token) {
  const origin = base.replace(/\/+$/, '');
  if (!/^https?:\/\//.test(origin)) fail(`--remote: "${base}" is not an http(s) URL`);
  if (!token) fail('--remote needs the admin token: --token <token> or ADMIN_TOKEN');
  // returns the JSON body; null for a 404 `invite_not_found` (revoking an unknown id); exits on any other failure
  return async (method, action, body) => {
    const res = await fetch(`${origin}/api/admin/${action}`, {
      method,
      headers: {
        authorization: `Bearer ${token}`,
        ...(body ? { 'content-type': 'application/json' } : {}),
      },
      body: body ? JSON.stringify(body) : undefined,
      redirect: 'error',
    });
    const data = await res.json().catch(() => ({}));
    if (res.status === 404 && data.error === 'invite_not_found') return null;
    if (res.status === 404 && data.error === 'no_route')
      fail(
        `${origin}: the admin API is off (ADMIN_TOKEN is not set on the deployment) or not deployed there`,
      );
    if (!res.ok) fail(`${origin}: ${res.status} ${data.error ?? ''} ${data.message ?? ''}`.trim());
    return data;
  };
}

const when = (ms) => (ms === null ? '-' : new Date(ms).toISOString().replace(/\.\d+Z$/, 'Z'));

async function main() {
  const { positional, flags } = parseArgs(process.argv.slice(2));
  const [command, ...rest] = positional;
  if (!command || !['create', 'list', 'revoke'].includes(command)) fail(USAGE);

  // the same three operations, on Redis directly or through the deployment's admin API
  let ops;
  if (flags.remote || process.env.INVITE_REMOTE) {
    if (!flags.token && !process.env.ADMIN_TOKEN) loadEnvFileIfAny(flags['env-file']);
    const call = remoteAdmin(
      flags.remote || process.env.INVITE_REMOTE,
      flags.token || process.env.ADMIN_TOKEN,
    );
    ops = {
      create: async (opts) => {
        const r = await call('POST', 'create', {
          label: opts.label,
          maxUses: opts.maxUses,
          expires: opts.expires, // the text as given: the deployment reads 14d / 48h / a date against its own clock
        });
        return { code: r.code, invite: r.invite, link: r.link };
      },
      list: async () => (await call('GET', 'list')).invites,
      revoke: async (id) => (await call('POST', 'revoke', { id }))?.invite ?? null,
    };
  } else {
    loadRedisEnv(flags['env-file']);
    const { makeContext } = await tsImport('../lib/server/context.ts', import.meta.url);
    const invites = await tsImport('../lib/server/invites.ts', import.meta.url);
    const ctx = makeContext({ verifier: null });
    if (ctx.store.kind !== 'upstash') fail('the store is not Redis');
    ops = {
      create: ({ label, maxUses, expires }) =>
        invites.createInvite(ctx, {
          label,
          maxUses,
          expiresAt: expires !== undefined ? parseExpiry(expires, Date.now()) : null,
        }),
      list: () => invites.listInvites(ctx),
      revoke: (id) => invites.revokeInvite(ctx, id),
    };
  }

  if (command === 'create') {
    if (!flags.label) fail('create needs --label (who the link is for)');
    const maxUses = flags['max-uses'] !== undefined ? Number(flags['max-uses']) : null;
    if (maxUses !== null && !(Number.isInteger(maxUses) && maxUses >= 1))
      fail('--max-uses must be a positive whole number');
    const { code, invite, link } = await ops.create({ label: flags.label, maxUses, expires: flags.expires });
    const host = (flags.host || process.env.INVITE_BASE_URL || '').replace(/\/+$/, '');
    console.log(`invite ${invite.id} for "${invite.label}"`);
    console.log(`  max uses: ${invite.maxUses ?? 'unlimited'}, expires: ${when(invite.expiresAt)}`);
    if (host) console.log(`  link: ${host}/i/${code}`);
    else console.log(link ? `  link: ${link}` : `  link: https://<deployment>/i/${code}`);
    console.log('  (the code is shown only now)');
    return;
  }

  if (command === 'list') {
    const list = await ops.list();
    if (flags.json) {
      console.log(JSON.stringify(list, null, 2));
      return;
    }
    if (list.length === 0) {
      console.log('no invites');
      return;
    }
    const rows = list.map((i) => [
      i.id,
      i.status,
      `${i.uses}/${i.maxUses ?? '-'}`,
      when(i.createdAt),
      when(i.expiresAt),
      i.label,
    ]);
    const head = ['id', 'status', 'uses', 'created', 'expires', 'label'];
    const widths = head.map((h, c) => Math.max(h.length, ...rows.map((r) => String(r[c]).length)));
    for (const r of [head, ...rows])
      console.log(
        r
          .map((v, c) => String(v).padEnd(widths[c]))
          .join('  ')
          .trimEnd(),
      );
    return;
  }

  // revoke
  const id = rest[0];
  if (!id) fail('revoke needs an invite id (see list)');
  const inv = await ops.revoke(id);
  if (!inv) fail(`no invite ${id}`);
  console.log(
    `revoked ${inv.id} ("${inv.label}"): its link no longer works and its sessions end within 10 s`,
  );
}

main().catch((e) => fail(e instanceof Error ? e.message : String(e)));
