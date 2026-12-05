# Rush 2049 online: lobby backend and peer protocol

The server side and the netcode library for online play in the web build planned in
(../plans/online.md). The in-game ONLINE screens it serves are in
(../references/front-end-screens.md).

It follows the owner's decisions (plans/online.md later sections):

- Rooms like online racing games on Steam: a room browser with filters, public rooms or private rooms with a code,
  2-16 seats, join by code, quick match. The host can change settings between races, kick players and hand over
  host. Players ready up and can rematch. A room lasts across races.
- AI fill is a host option, for race and circuit only.
- Hosting is on Vercel (Pro). Every function is a short request; the longest is a signalling long poll capped at
  8 s, and `maxDuration` is 15 s. Room and lobby state live in Upstash Redis.
- Gameplay runs peer to peer over WebRTC data channels, in a star around the room host's browser.
- The host owns the input timeline. Late inputs become "repeat last". Host migration, hash votes and AI takeover
  are in the protocol library.
- TURN comes from Cloudflare Realtime TURN. A function mints short-lived credentials, and the account key exists
  only in env vars.
- The lobby server stores no game data; peers only exchange an optional build **hash** to check they run the
  same build.

```
 browser (game + TS host)                     Vercel (stateless)                     Upstash Redis
 ┌────────────────────────┐  HTTPS JSON   ┌──────────────────────────┐  REST   ┌──────────────────┐
 │ ONLINE screens         │──────────────▶│ /api/session /api/rooms  │────────▶│ room:{id} JSON   │
 │ lib/protocol NetSession│               │ /api/signal  /api/turn   │         │ code:, pres:, pl:│
 └──────────┬─────────────┘               │ /api/health              │         │ rooms:index ZSET │
            │ WebRTC data channels         └────────────┬─────────────┘         │ sig:{room}:{p}   │
            │ (unreliable, star)                         │ POST (key in env)     └──────────────────┘
            ▼                                            ▼
   room host's browser  ◀── other peers      Cloudflare Realtime TURN (relay for peers that need it)
```

## Layout

| path                | what                                                                                                                                                                                                                                                                                                  |
| ------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `api/*.ts`          | Vercel Functions (Node.js runtime; method exports `GET`/`POST`/...). Thin: they call `lib/server/router.ts`.                                                                                                                                                                                          |
| `lib/server/`       | Lobby logic: `rooms.ts` (rooms, match requests, quick match), `sessions.ts`, `signal.ts`, `turn.ts`, `names.ts` (charset and blocklist), `ratelimit.ts`. Storage interface in `store.ts`, with `upstash-store.ts` and `memory-store.ts`.                                                              |
| `lib/leaderboards/` | Shared by the lobby and the web page: `boards.ts` (the boards, a run's setup and result), `input-log.ts` (a run's pads: run-length coded, deflated, base64url), `solo-run.ts` (a leaderboard run in a game module). The server side is `lib/server/leaderboards.ts` and `lib/server/run-verifier.ts`. |
| `lib/protocol/`     | Peer protocol, transport-agnostic and pure: `wire.ts` (binary format), `host.ts` (input timeline), `timeline.ts` (canonical log, prediction / rollback bookkeeping), `session.ts` (one peer, host or not), `migration.ts`, `desync.ts`, `clock.ts`, `match.ts`.                                       |
| `dev/server.ts`     | Local HTTP server around the same router (`npm run dev`).                                                                                                                                                                                                                                             |
| `test/`             | Unit tests, the 16-player HTTP integration harness, and the 16-peer network simulation (`test/sim/`).                                                                                                                                                                                                 |
| `public/`           | Static output: the staged web app (`scripts/stage_public.sh`; build output, not committed).                                                                                                                                                                                                           |

## Endpoints

All JSON. Errors look like `{ "error": "<code>", "message": "..." }` with a fitting HTTP status. Authenticated calls
send `Authorization: Bearer <token>`. Online play is public: no call needs an invite. "invite" in the auth column marks the calls
the old invite gate guards when an operator switches it back on (`ONLINE_INVITES=on`, "Invites"): **403 `invite_required`**.

| method    | path                                                         | auth         | what                                                                                                                                                                                                                                                                                                                                                                                                                                                                                           |
| --------- | ------------------------------------------------------------ | ------------ | ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| GET       | `/api/health`                                                | –            | `{ok, store, turnConfigured, onlinePublic, invitesRequired, protocolVersion}` (production: `onlinePublic: true`, `invitesRequired: false`)                                                                                                                                                                                                                                                                                                                                                     |
| GET       | `/i/:code`, `/?invite=:code`                                 | –            | An old invite link: answers 303 to `/` (the page; nothing redeemed). With `ONLINE_INVITES=on` it sets the invite session cookie (on failure `/?invite_status=<reason>`). Rewritten to `/api/invite?code=` (`vercel.json`).                                                                                                                                                                                                                                                                     |
| POST      | `/api/invite`                                                | –            | `{code}` → `{invited: true}` and the cookie (the page's script takes `?invite=` / `#invite=` links this way). 404 `invite_invalid`, 410 `invite_revoked` / `invite_expired` / `invite_used_up`, 429.                                                                                                                                                                                                                                                                                           |
| GET       | `/api/invite`                                                | –            | `{required, invited}`: whether online play needs an invite, and whether this browser holds one.                                                                                                                                                                                                                                                                                                                                                                                                |
| POST      | `/api/session`                                               | invite       | `{name, buildHash?, romHash?, secret?}` (romHash: legacy, optional) → `{token, playerId, name}` (anonymous; token TTL 12 h, sliding). No invite needed (with `ONLINE_INVITES=on`: the invite cookie, and the token carries that invite). `secret`: the browser's stored identity secret; the player id is then a hash of it, so a reloaded page or a second tab is the same player and takes back its room seat, and the browser's older tokens answer 409 `superseded`.                       |
| GET / PUT | `/api/session`                                               | ✓            | read, or rename (`{name}`)                                                                                                                                                                                                                                                                                                                                                                                                                                                                     |
| GET       | `/api/rooms?mode=&track=&region=&freeSeats=1&compat=&limit=` | invite       | Room browser: public rooms active in the last 90 s. Lobby rooms come first, then fuller rooms. Open to every browser; cached per instance (1.5 s) and by the CDN (`s-maxage=2`; `private, no-store` with `ONLINE_INVITES=on`).                                                                                                                                                                                                                                                                 |
| POST      | `/api/rooms`                                                 | ✓            | Create: `{name?, visibility: public\|private, region?, settings?}`. Every room gets a 6-character code.                                                                                                                                                                                                                                                                                                                                                                                        |
| POST      | `/api/rooms/join`                                            | ✓            | Join by code: `{code}`.                                                                                                                                                                                                                                                                                                                                                                                                                                                                        |
| POST      | `/api/rooms/quick`                                           | ✓            | Quick match: `{mode?, track?, region?}`. Joins the fullest matching public lobby, or creates one.                                                                                                                                                                                                                                                                                                                                                                                              |
| GET       | `/api/rooms/:id[?code=]`                                     | invite       | Room state. Private rooms are visible only to members or with the code. A member's read also counts as a heartbeat.                                                                                                                                                                                                                                                                                                                                                                            |
| GET       | `/api/rooms/:id/match`                                       | member       | The current match request and its host term (`hostTerm: {matchId, term, hostSeat}`), or null.                                                                                                                                                                                                                                                                                                                                                                                                  |
| POST      | `/api/rooms/:id/join`                                        | ✓            | `{code?}` (the code is required for private rooms).                                                                                                                                                                                                                                                                                                                                                                                                                                            |
| POST      | `/api/rooms/:id/leave`                                       | member       | If the host leaves, the next seat in cyclic seat order becomes host. The last player out deletes the room. Without an `authorization` header the token may come in a `{token}` body (a closing page's `navigator.sendBeacon`).                                                                                                                                                                                                                                                                 |
| POST      | `/api/rooms/:id/ready`                                       | member       | `{ready?, car?, colour?}`                                                                                                                                                                                                                                                                                                                                                                                                                                                                      |
| POST      | `/api/rooms/:id/settings`                                    | host, lobby  | `{name?, visibility?, region?, mode?, track?, laps?, maxSeats?, aiFill?, aiLevel?, catchUp?, teams?, points?, minutes?}`                                                                                                                                                                                                                                                                                                                                                                       |
| POST      | `/api/rooms/:id/kick`                                        | host         | `{playerId}`. The kicked player can't rejoin that room.                                                                                                                                                                                                                                                                                                                                                                                                                                        |
| POST      | `/api/rooms/:id/host`                                        | host         | `{playerId}`: hand over host.                                                                                                                                                                                                                                                                                                                                                                                                                                                                  |
| POST      | `/api/rooms/:id/start`                                       | host, lobby  | Needs every other player ready. Produces the **match request**.                                                                                                                                                                                                                                                                                                                                                                                                                                |
| POST      | `/api/rooms/:id/finish`                                      | host         | Race over: back to the lobby (ready flags reset).                                                                                                                                                                                                                                                                                                                                                                                                                                              |
| POST      | `/api/rooms/:id/rematch`                                     | member       | REMATCH? vote. When every player has voted, the next race starts with the same settings.                                                                                                                                                                                                                                                                                                                                                                                                       |
| POST      | `/api/rooms/:id/heartbeat`                                   | member       | Every ~15 s during a race (lobby reads count as heartbeats).                                                                                                                                                                                                                                                                                                                                                                                                                                   |
| POST      | `/api/rooms/:id/host-lost`                                   | member, race | `{matchId, term, hostSeat, humans, next}`: this seat has not heard from the match's host; `next` is its canonical log length. A majority of the other human seats moves the term (`lib/protocol/host-term.ts`) to the first reporter after the old host in the migration order, resuming after the longest log reported (`resumeAt`; a later report holding more raises it). The room's host follows, and every member's mailbox gets a `host` message from `lobby`. Answers the current term. |
| POST      | `/api/signal`                                                | member       | `{roomId, to: playerId, kind: offer\|answer\|ice\|ice-done\|restart\|bye, data}`. Size limits apply per kind.                                                                                                                                                                                                                                                                                                                                                                                  |
| GET       | `/api/signal?roomId=&wait=ms`                                | member       | Drains your mailbox. With `wait` it long-polls for up to 8 s; repeat the call to keep listening.                                                                                                                                                                                                                                                                                                                                                                                               |
| POST      | `/api/turn`                                                  | ✓            | `{iceServers, ttl, expiresAt}` from Cloudflare. If TURN is not configured: **503 `turn_not_configured`**, with STUN-only `iceServers` in the body. Rate limited per player, per IP and for the whole lobby (429; the page then plays on STUN).                                                                                                                                                                                                                                                 |
| GET       | `/api/leaderboards`                                          | –            | `{boards, buildId}`: every board and the build the lobby verifies (null: no verifier).                                                                                                                                                                                                                                                                                                                                                                                                         |
| GET       | `/api/leaderboards/:board?limit=&player=`                    | –            | `{board, total, entries, you}`: the top `limit` rows (default 10, at most 50), each `{rank, name, value, runId, car, paint, buildId, at}`, and the row of `player` (a leaderboard player id).                                                                                                                                                                                                                                                                                                  |
| POST      | `/api/leaderboards/player`                                   | secret       | `{secret, name}` → `{playerId, name}`: claim a name or change to one. **409 `name_taken`** when another player holds it.                                                                                                                                                                                                                                                                                                                                                                       |
| POST      | `/api/leaderboards/submit`                                   | secret       | `{secret, name, buildId, setup, ticks, log, claim}`: the run is replayed and posted (below).                                                                                                                                                                                                                                                                                                                                                                                                   |
| POST      | `/api/leaderboards/admin/remove`                             | admin        | `{players?: [playerId], names?: [NAME]}` → `{removed}`: those players' entries leave every board, their runs are deleted and their names freed. `Authorization: Bearer <LEADERBOARD_ADMIN_TOKEN or ADMIN_TOKEN>` (neither set: 503, wrong: 401). Test entries and the filler go this way (`dev/leaderboard-filler.ts`).                                                                                                                                                                        |
| GET       | `/api/leaderboards/run/:runId`                               | –            | `{run}`: a board entry's run (setup, input log, result, build, name), to race as a ghost.                                                                                                                                                                                                                                                                                                                                                                                                      |

Vercel serves `/api/rooms/:id/:action` through a rewrite to `api/rooms.ts?_id=&_action=` (`vercel.json`). The router
accepts both forms.

**Settings** (mirroring the CREATE ROOM screen, references/front-end-screens.md):

- `mode`: race, circuit, battle or stunt.
- `track`: an index into the game's own tables (race 0-5, circuit 0-3, battle 0-7, stunt 0-3).
- `laps`: 1-8.
- `maxSeats`: 2-16.
- `aiFill`: race and circuit only, forced off otherwise.
- `aiLevel`: 0-2 (NORMAL / ADVANCED / EXTREME).
- `catchUp`.
- Battle only: `teams`, `points`.
- Battle / stunt: `minutes`.
- Regions: `us-east`, `us-west`, `europe`, `asia`.

**Match request** (`lib/server/rooms.ts` `MatchRequest`):

- Settings and race number.
- A random 32-bit `seed`.
- `seats[]`: per seat, `human` (player id, name, car, colour), `ai` (AI fill) or `empty`.
- `hostSeat`, plus the fixed `migrationOrder`: the human seats in cyclic seat order, starting at the host.
- `aiTakeover`: race and circuit only.
- `startAt`: server ms, 5 s after START.
- `startTick` 0 and `inputDelay` 2.
- The room's build/ROM `compat` hash.

`matchInfoFromRequest()` in `lib/protocol/match.ts` turns it into the protocol's `MatchInfo`.

**Abuse limits:**

- No free text anywhere. Player names are 1-12 characters and room names 1-20, from A-Z 0-9, space and `. - ! ?`
  (the game's set). Lower case is upper-cased.
- A small blocklist is checked after removing symbols and undoing digit-for-letter swaps.
- Fixed-window rate limits (`lib/server/context.ts`), counted per IP: all requests 300/min, new sessions 10/min. Since online play is
  public and a session costs nothing, the paid and stored resources are also limited per IP and lobby-wide: room creation 6/min per
  player and 30 in 10 min per IP (`create`, `createIp`; quick match counts when it makes a room); TURN credentials 10/min per player, 40
  in 10 min per IP and 3,000 an hour for the whole lobby (`turn`, `turnIp`, `turnAll`). A page refused TURN plays on STUN alone.
- **TURN cost and abuse:** Cloudflare bills only relayed traffic (about 1 TB a month free, then about $0.05/GB), and a credential is
  good for 4 h; the exposure is someone minting credentials to relay bulk data, which the per-IP and lobby caps bound to 3,000
  credentials an hour (a spend alert on the Cloudflare account is the backstop).
  The dev server (`npm run dev`) multiplies every limit by 20, since every local tab comes from 127.0.0.1;
  `ONLINE_DEV_LIMIT_SCALE=1` gives the production limits.
- Per player: room changes 60/min, room creation 6/min, signalling 600/min, TURN 10/min.
- Request bodies are capped at 32 KB.
- Ids and codes are validated by regex before any store access.
- Players with a different build/ROM hash can't join a room.

**TTLs:**

- Rooms and codes: 30 min after the last write or heartbeat.
- Presence: 45 s; the key holds when the member was last seen. A member without presence is removed on the next read or
  write of the room, and host passes on as above.
- The browser and quick match offer only rooms with a member seen in the last 20 s (`liveSeenSec`: lobby reads every
  1-3 s, race heartbeats every ~15 s). Rooms of the same name are listed newest first, so a room found by its name is the
  one made last.
- A room whose members' presence has all expired is closed when the list meets it, in the lobby or in a race (its code is
  freed).
- Sessions: 12 h. Signal mailboxes: 2 min.

A room whose tabs closed (after its match ended or in the middle of it) drops off the list within 20 s and is closed within
about 45 s; anything left expires from Redis within 30 min. The in-memory store also drops expired keys every 1000 writes.

## Leaderboards (`lib/server/leaderboards.ts`)

Solo runs played in the browser (web/README.md "Leaderboards"), verified by replaying them on the same game build.

- **Boards** (`lib/leaderboards/boards.ts`): per race track (1-6) and direction (forward, mirror, backward), a race time board
  (`race-time.t1.forward`) and a best lap board (`race-lap.t1.forward`); per stunt arena (1-4) a score board (`stunt.a1`). A single race
  posts to both boards of its track and direction; a stunt to its arena's. A practice run posts nothing: the game keeps no lap or race
  time in practice (game mode 1 counts no laps, `game/race/race.c`).
- **A run's rules are fixed per board** (`web/src/web_match.c` "leaderboard runs"): a race is 6 cars (the player and 5 drones), the
  game's default laps, drones' difficulty and catch-up; a stunt is the player alone until the game's time limit. The player picks the
  car and paint; the browser picks the seed.
- **Submission:** `setup` `{mode, track, direction, car, paint, seed}`, `log` the pads of every tick (`lib/leaderboards/input-log.ts`;
  a 3-minute race of the e2e test is 11,216 ticks), `claim` `{timeMs, bestLapMs, stuntScore}`, `buildId` the build that played it
  (web/build.sh `write_build_id`), and the player's `secret` and `name`. The body may be up to 512 KB.
- **Verification** (`lib/server/run-verifier.ts`): the run is replayed in a fresh instance of the Wasm match module in Node, from the
  board's direct start with the run's seed, one pad a tick, no frame recorded. It is accepted only when the replay is over exactly at
  the log's last tick and reaches exactly the claimed time and best lap (race) or score (stunt). Otherwise: **409 `build_mismatch`**
  (another build; the body names the lobby's), **422 `result_mismatch`** (the body's `replayed` holds the replay's values), **422
  `run_not_over`** / **`log_after_end`**, **400 `bad_log`** (malformed, or a pad with unknown buttons or a stick past ±90),
  **400 `not_ranked`** (practice), **503 `verifier_not_configured`** / **`verifier_busy`** (more than `maxConcurrentReplays`, 2, at
  once in an instance). A 3-minute race replays in about 3.5-4 s, a 5-minute stunt in about 3 s and a 5-minute race in 6-9 s on an M3 Max, so a submission is
  verified inside its own request: `api/leaderboards.ts` has a 60 s limit (`vercel.json`), and a run is at most 15 minutes of ticks.
- **Rate limits:** submissions 6 a minute per IP and per player (`submit`), malformed ones included; name claims share `mutate`.
- **Identity:** no accounts. The browser keeps a random secret and the name; the player id is a hash of the secret. A name belongs to the
  first player who claims it (`lbname:<NAME>`); renaming frees the old one. Names follow the lobby's rules (`names.ts`).
- **Storage** (no TTL): `lb:<board>` a sorted set, the player id with the best score (a time in ms; a stunt score negated; plus the
  submission time as a fraction below 1, so the earlier of two equal results ranks first; `ZADD LT` keeps a player's best);
  `lbent:<board>` a hash, player id → the entry (value, run id, car, paint, build, time); `lbplayer:<id>` the name; `lbname:<NAME>` its
  holder; `lbrun:<runId>` the run with its input log. Only runs that are some board's entry are kept: a run replaced on every board by
  its player's better one is deleted.
- **Builds:** an entry stays on its board when the build changes. Its ghost replays only on builds whose game turns its log into the
  same run: the build that played it, and each build the re-validation carried it over to (`validBuilds` on the entry and the run).
  The pages offer an entry's ghost on those builds only.
- **Re-validation after a deploy** (`lib/server/revalidate.ts`, `POST /api/leaderboards/revalidate`): the new deployment's verifier
  replays every kept run's log from the board's direct start. If the replay ends at the same tick with the same result (race time
  and best lap, or stunt score), the new build joins the run's and its entries' `validBuilds`. If not, the run is flagged
  (`result_mismatch`, `end_mismatch`, `bad_log`, `missing`, with the stored and replayed values); its entries keep their values and
  ranks, and their ghosts are not offered on the new build. A step replays at most `maxRuns` (default 20, at most 50) within 40 s,
  and records every outcome under `lbreval:<build>`. Runs already recorded or already valid are skipped, so the job is idempotent,
  and it resumes where an interrupted one stopped. `GET` reports without replaying. It needs `authorization: Bearer
<LEADERBOARD_ADMIN_TOKEN>` (unset: 503 `revalidate_not_configured`) and is rate limited (`revalidate`, 12 a minute per IP); its
  replays share the instance's replay slots with submissions. The deploy step:
  `LEADERBOARD_ADMIN_TOKEN=... npx tsx dev/revalidate-ghosts.ts --url https://<deployment> [--json report.json]` steps it until
  done, waits out 429 / 503, and prints the flagged runs.
- **Filler** (`dev/leaderboard-filler.ts`, owner decision 2026-12-05): every board players post to holds 5-7 filler entries, so a
  new player meets a field to beat. Each is a real run: the match module drives the board's run with the drone pilot's steering and
  the gas held (varied by car, steering gain, lifts off the gas, TIME TRIAL or a race with the drones), and it is posted through
  `submit` like any player's run, so its replay, ghost and RACE GHOST work. The filler is picked from the slower runs of the search
  (at least 6% slower than the faster of the search's best run and the fastest drone, at least 4% slower than the best run, at most 30% slower; a stunt score 12-65% of the best) under names in the game's own form.
  `generate` / `pick` / `seed` / `remove` re-run it; the planned runs are `dev/leaderboard-filler/plan.json`, the seeded players
  `dev/leaderboard-filler/manifest.json` (the players' secrets stay outside the repository).
- **Build id:** the match module's own `rush2049_match.build-id.json` (web/build.sh: a hash of the content of the game's sources,
  the build scripts and the resources, written when the module links).

## Invites (off: online play is public, `lib/server/invites.ts`)

Online play is public (owner decision 2026-12-05): any browser makes a lobby session and plays online, with no invite. The page has no
invite prompt, and an old invite link (`/i/<code>`, `?invite=`, `#invite=`) just opens the page. The invite system below stays as an
operator's switch: `ONLINE_INVITES=on` in the project's environment brings the gate back (the ONLINE screens then show ONLINE PLAY IS
CLOSED to a browser without an invite). With the switch on:

**What is public:** the page and the game, offline play, the boards: their reads, their ghosts, and their writes (claiming a name,
submitting a run; rate limited per IP and per player, every run verified by a replay), and `/api/health`. **What needs an invite:** a
lobby session (`POST /api/session`), and with it everything a session does: rooms, quick match, signalling and TURN credentials; the
room list and room reads.

**Links:** `https://<host>/i/<code>`; `https://<host>/?invite=<code>` and `https://<host>/#invite=<code>` work too, through the
page's script (`web/shell/shell.js`), which also drops the code from the address bar. The `#invite=` form never reaches a server
log, since browsers do not send the fragment. A code is 24 random bytes (192 bits), 32 URL-safe characters. It is shown once, when
it is made; Redis keeps only its SHA-256.

**The session:** opening a link makes a server-side session, `isess:<sha256 of the cookie>` in Redis, for 30 days (never past the
invite's expiry). The cookie is `rush_invite`, `HttpOnly; Secure; SameSite=Lax; Path=/`. The link's response redirects to `/` with
`Referrer-Policy: no-referrer`. The same browser opening its link again costs no use. A lobby session made with the cookie carries
its invite, so the bearer token stops working when the invite does.

**An invite** has a label (who it is for), its creation time, optional max uses (browsers), an optional expiry, and a revoked flag.
Revoking or expiring an invite ends every session made under it: each instance re-reads an invite at most every 10 s
(`inviteCacheMs`).

**Safety:**

- Redemptions are rate limited per IP (10 in 5 minutes, failures included).
- Codes and session ids are looked up by their hash, never compared as strings.
- No code or session id is logged.
- The room list is `private, no-store` while invites are on, so the CDN never serves it to an uninvited browser.

### Operator note

You make, list and revoke invites with `scripts/invites.mjs`, run from `online/` after `npm install`. It talks to the
deployment's Redis with the same environment variables as the functions (`KV_REST_API_URL` / `KV_REST_API_TOKEN`, or the
`UPSTASH_REDIS_REST_*` pair). It reads them from the shell, or from the file `vercel env pull` writes (`.env.local` in `online/`),
or from `--env-file <path>`.

```sh
cd online
vercel env pull .env.local          # once: the project's env vars, Redis included (keep the file out of git)
node scripts/invites.mjs create --label "ALEX" --host https://<deployment>                    # unlimited, no expiry
node scripts/invites.mjs create --label "BLAKE" --max-uses 2 --expires 14d --host https://<deployment>
node scripts/invites.mjs list       # id, status (active, revoked, expired, used up), uses/max, created, expires, label
node scripts/invites.mjs revoke i2b3c4d5e6f7
```

**Remote admin.** When the Redis variables are Vercel "sensitive" env vars, `vercel env pull` writes them blank and the script
above can't reach Redis. Then use the deployment's admin API (`lib/server/admin.ts`) instead: set `ADMIN_TOKEN` on the project
(32 random bytes, base64url: `node -e "console.log(require('crypto').randomBytes(32).toString('base64url'))"`) and redeploy.

```sh
export ADMIN_TOKEN=...                       # or --token <token>; or ADMIN_TOKEN in --env-file / .env.local
node scripts/invites.mjs create --label "ALEX" --max-uses 2 --expires 14d --remote https://<deployment>
node scripts/invites.mjs list --remote https://<deployment>
node scripts/invites.mjs revoke i2b3c4d5e6f7 --remote https://<deployment>
```

`INVITE_REMOTE=https://<deployment>` can stand in for `--remote`. The same operations are on a page at `https://<deployment>/admin`:
paste the token (it is kept in that tab's sessionStorage only), then create an invite (label, max uses, expiry) and copy its
link, list the invites, and revoke one. The page itself holds no secrets.

| method | path                | body                          | answer                                                                       |
| ------ | ------------------- | ----------------------------- | ---------------------------------------------------------------------------- |
| GET    | `/api/admin/list`   | –                             | `{invites}`: each record with `uses` and `status`, never a code              |
| POST   | `/api/admin/create` | `{label, maxUses?, expires?}` | 201 `{id, code, link, invite}`; `expires`: `14d`, `48h`, `90m`, a date or ms |
| POST   | `/api/admin/revoke` | `{id}`                        | `{invite}`; 404 `invite_not_found`                                           |
| GET    | `/admin`            | –                             | the admin page                                                               |

Every call needs `Authorization: Bearer <ADMIN_TOKEN>`, compared by SHA-256 in constant time. With `ADMIN_TOKEN` unset, all of
these paths answer 404. Failed auth is rate limited per IP (10 in 15 minutes; past that, 429 without a check). The answers are
`no-store`, carry no CORS headers, and no token or code is logged. The link's origin is `INVITE_BASE_URL` if set, else the host
the request came to. `vercel.json` rewrites `/api/admin/:action` to `api/admin.ts` and `/admin` to `api/admin-page.ts`.

`create` prints the link once; send it to the tester. `--expires` takes `14d`, `48h`, `90m` or a date. `INVITE_BASE_URL` can
stand in for `--host`. Locally, `npm run dev` makes one invite at start and prints its link (`ONLINE_DEV_INVITE=<code>` chooses the
code) only with `ONLINE_INVITES=on npm run dev`; without it the dev server needs no invite, like production.

## Peer protocol (`lib/protocol`)

How a game frame drives it is shown at the top of `session.ts`. In short:

- `setLocalInput(pad, now)`
- `update(now)`: returns datagrams `{to: seat, bytes}` for the data channels.
- `receive(seat, bytes, now)` for incoming datagrams.
- `takeRollback()`: restore the snapshot before that tick and re-simulate from it.
- `inputsFor(t)`: canonical inputs if known, else a prediction.
- `hashDue()` / `submitHash()`.
- `drainNotices()`: host changes and desync verdicts.

Time is a number passed in, and addresses are seat numbers. There is no DOM, no WebRTC and no Node API, so the
same logic can run in the web host and be called from (or ported to) the Wasm game.

**Wire format: binary, versioned.** Every message is `[u8 version][u8 type][body]` (version: `PROTOCOL_VERSION`, now 3), big-endian. JSON isn't used
here, for three reasons:

1. **Size.** A 16-seat canonical tick is 83 bytes in binary and ~600-900 in JSON. The host sends 15 peers 60 ticks/s
   with redundancy, and each packet should fit one unfragmented datagram (12 ticks ≈ 1,010 bytes).
2. **Exactness.** Inputs are fixed-width integers and hashes are u64, which JSON can't carry without strings.
3. **Portability.** It is trivial to read and write from C.

Lobby and signalling traffic stays JSON over HTTP.

| type           | direction        | body                                                                                  |
| -------------- | ---------------- | ------------------------------------------------------------------------------------- |
| 1 INPUT        | peer → host      | seat, epoch, ack (`next`), first tick, ≤255 × 5-byte pads (each resent up to 8 times) |
| 2 CANON        | host → peer      | epoch, epoch base tick, seat count, first tick, n × {substituted u16, events, pads}   |
| 3 CANON_SYNC   | peer → new host  | as CANON (ticks the new host lacks)                                                   |
| 4 HELLO        | peer → host      | seat, epoch, `next`                                                                   |
| 5 HOST_CLAIM   | new host → peers | claimant seat, epoch, `next`                                                          |
| 6 SYNC_REQ     | new host → peer  | tick range                                                                            |
| 7 HASH         | peer → host      | tick, u64 state hash                                                                  |
| 8 VERDICT      | host → peers     | tick, every vote (each peer computes the majority itself)                             |
| 9/10 PING/PONG | peer ↔ host      | clock sync to the host's clock                                                        |
| 11 WATCH       | spectator → host | `next`: the first tick it needs (0: no state yet, send a snapshot first)              |
| 12 SNAPSHOT    | host → spectator | tick, total, offset, a piece of the snapshot image of the state after that tick       |

**Spectators** (`spectate.ts`, protocol 3). A room member with no seat in the running match (it joined during the race) can watch it.
It offers the timeline host a link of its own (signal `offer` with `{watch: matchId, sdp}`): one reliable, ordered data channel `watch`,
link ids from `SPECTATOR_LINK_BASE` (64) so they never meet a seat. It sends WATCH; the host (`SpectatorFeed`) answers with a snapshot of
the state after the newest tick every peer's hash agreed on (the app's: web/online `spectate-snapshot.ts`), then streams every canonical
tick after it as CANON. The spectator (`SpectatorStream`) simulates canonical ticks only, `PlaybackClock`'s delay (45 ticks) behind the
newest one, and sends no input and no hash: the match, its timeline and its votes are the racers'. After a host change it offers the new
host and its WATCH says where it is (no new snapshot); a tick that comes again with other inputs than one it already simulated (a split's
losing side) makes it start over. Several spectators waiting together share one snapshot.

A pad is 19 button bits plus stick x/y as s8. The host rejects unknown bits and sticks beyond ±90.

**Input timeline (host).**

- The host finalises tick T as soon as every connected human seat's input for T has arrived, or when its clock
  reaches T + 5. Input delay is 2 ticks.
- A missing input becomes "repeat last". That means the seat's **newest input received so far**, even one that
  arrived too late for its own tick, so a player on a slow link still steers, only with more delay. The tick
  records which seats were substituted.
- Drones, parked and empty seats are never waited for, and their input is neutral.
- Timeline events (AI takeover, park, human return, host change) are stamped on a tick and apply at its start on
  every peer.
- To the host's peers, CANON packets carry the new ticks plus the last 3 again, and anything unacknowledged is
  retransmitted after 120 ms. A peer that falls behind catches up at up to 48 ticks per update.

**Prediction and rollback (every peer).**

- Non-canonical ticks are predicted: the peer's own seat uses its scheduled pad, other humans repeat their last
  canonical input, everyone else is neutral.
- Each prediction is remembered. When the canonical tick differs (inputs or any event), it becomes the rollback
  point.
- A peer never predicts more than 10 ticks past its last canonical tick; it stalls instead.

**Drops and reconnects.**

- After 2 s of silence the host stamps `AI_TAKEOVER` on the seat in race and circuit, or `PARK` (neutral input) in
  battle and stunt (owner Q6 is still open).
- When that seat talks again, the host stamps `HUMAN_RETURN` and streams it the canonical ticks it missed (fast
  forward).

**Host migration.**

- A peer that hears nothing from the host for 750 ms (3x that before tick 0) picks the next seat in the fixed
  migration order that is still human at its last canonical tick, and sends that seat HELLO.
- The candidate claims the host role (epoch + 1) and collects the other peers' HELLOs for up to 1 s. It fetches
  any canonical ticks it lacks (SYNC_REQ), stamps `HOST_CHANGE` and the old host's `AI_TAKEOVER`, and resumes the
  timeline. Peers keep predicting meanwhile, so the stall is short.
- A higher epoch always wins. For equal epochs, the earlier seat in the order wins.
- If a peer holds ticks from an older epoch at or after the new epoch's base (it was on the losing side of a
  split), it drops them, refetches them and rolls back.
- A claimant that hears from nobody steps back down instead of starting a timeline of its own. The exception is a
  2-human room, where it can't tell a dead host from a cut link: it goes on alone, and the epoch rule merges the
  two sides when the link returns (tested).

**Desync detection.**

- Every 30 ticks each peer sends a 64-bit FNV-1a hash of its state after that canonical tick.
- The host relays all the votes. The majority wins; a tie goes to the group holding the earliest seat in the
  migration order.
- A peer in the minority gets a `desync` notice and re-syncs: it rebuilds from the match start through the
  canonical log. Dropping repeat offenders to AI is left to the app.

## Environment variables

| var                                                       | where                                      | what                                                                                                                                                                                                                                                                                                                                    |
| --------------------------------------------------------- | ------------------------------------------ | --------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `UPSTASH_REDIS_REST_URL`, `UPSTASH_REDIS_REST_TOKEN`      | set by the Upstash Marketplace integration | Redis. `KV_REST_API_URL` / `KV_REST_API_TOKEN` are accepted too. **When unset, an in-memory store is used** (local dev and tests; on Vercel that would be per instance, so production needs Redis).                                                                                                                                     |
| `CLOUDFLARE_TURN_KEY_ID`, `CLOUDFLARE_TURN_KEY_API_TOKEN` | you add them                               | Cloudflare Realtime TURN key. Unset: `/api/turn` answers 503 `turn_not_configured` (STUN only).                                                                                                                                                                                                                                         |
| `RUSH_MATCH_MODULE`, `RUSH_RESOURCES`                     | you set them                               | The leaderboards' verifier: the Wasm match module (`web/build/rush2049_match.mjs`, with its `rush2049_match.build-id.json` beside it) and the game's resources folder (`Rush2049-Mac/Resources`). Unset: the boards can be read, and submissions answer 503 `verifier_not_configured`. A deployment has to ship both with the function. |
| `LEADERBOARD_ADMIN_TOKEN`                                 | you set it                                 | The admin token of the ghost re-validation (`POST /api/leaderboards/revalidate`, `dev/revalidate-ghosts.ts`). Unset: it answers 503 `revalidate_not_configured`.                                                                                                                                                                        |
| `ONLINE_INVITES`                                          | optional                                   | `on`: the old invite gate (online play needs an invite link). Unset (production, `npm run dev`, tests): online play is public.                                                                                                                                                                                                          |
| `ONLINE_DEV_INVITE`                                       | local only                                 | The code of the invite the dev server makes at start (32 base64url characters; default random).                                                                                                                                                                                                                                         |
| `INVITE_BASE_URL`                                         | your shell, for the admin script           | The deployment's URL, used to print invite links (`scripts/invites.mjs create`); `--host` does the same.                                                                                                                                                                                                                                |
| `ONLINE_ALLOWED_ORIGINS`                                  | optional                                   | Comma-separated origins allowed to call the API cross-origin (CORS). Not needed when the web build is served by the same project.                                                                                                                                                                                                       |

## Local development and tests

Node 24 is the deploy target (`engines`); the tests also run on Node 22.

```sh
cd online
npm install
npm test            # vitest: unit tests, 16-player HTTP integration, 16-peer network simulation
npm run lint        # ESLint (typescript-eslint, type-aware; tests relax only the any-related rules)
npm run format      # Prettier (write); npm run format:check to verify
npm run check       # typecheck + lint + format check + tests: run before every commit
npm run typecheck   # tsc --noEmit
npm run dev         # API on http://127.0.0.1:8787 with the in-memory store (PORT=... to change)
```

`vercel dev` also works once the project is linked, but nothing needs it.

The tests never touch Redis or Cloudflare: `vitest.config.ts` blanks those env vars. The Upstash client is tested
against a fake `fetch` that checks the REST commands, pipelines and Lua scripts.

What the tests cover:

- **Unit:** names and the blocklist, sessions, room rules (visibility, codes, seats, kick, host transfer, settings
  validation, start, finish, rematch, AI fill per mode), host succession, presence reaping, TTL expiry, quick
  match, build mismatch, rate limits, signalling (membership, size limits, long-poll cap), TURN (minting, port-53
  filtering, not-configured error), the wire format, the host timeline, prediction, votes, migration order,
  clock sync, and 2-peer sessions (takeover and return, split-brain merge).
- **Invites (`test/invites.test.ts`):** codes (192 bits, unique, stored only as a hash); the link's cookie and redirect; `?invite=`
  and `POST /api/invite`; bad links; the per-IP rate limit; max uses; expiry; the gate on sessions, rooms, signalling, TURN (no
  upstream call without a session), the boards' writes open without one; revocation ending cookie and token sessions, also on another instance
  after `inviteCacheMs`; public by default, on Vercel too, and `ONLINE_INVITES=on`; CORS with credentials; no code or session id in any log line; and
  `scripts/invites.mjs` create / list / revoke against a stand-in for Upstash's REST API, with the lobby taking its link. Every
  other HTTP test opens an invite link first (`test/helpers/client.ts`).
- **Leaderboards (`test/leaderboards.test.ts`):** the input log codec; a submission accepted, and rejected with a changed time, an
  edited input, another build, a log that ends early or goes on after the end, a practice run or a bad pad; board ordering (lower
  times first, each player's best, ties to the earlier run, stunt scores higher first, directions apart); runs deleted once replaced;
  name ownership; the submission rate limit. A stand-in verifier computes the result from the pads.
  `test/leaderboards-real.test.ts` does the same round trip with the real game (a race; a stunt, also with its score tampered; races backward and mirrored) (`RUSH_MATCH_MODULE=../web/build/rush2049_match.mjs
RUSH_RESOURCES=../Rush2049-Mac/Resources npx vitest run test/leaderboards-real.test.ts`; skipped, saying so, without the variable).
- **Integration (`test/integration.test.ts`):** runs the API in a local HTTP server, and 16 players with distinct
  IPs go through it:
  - browse with filters, concurrent joins (distinct seats under optimistic concurrency), heartbeats, ready-up and
    start;
  - an offer/ICE/answer exchange with the host;
  - a private room by code (full room, wrong path);
  - quick match;
  - kick and host transfer;
  - a rematch vote that starts race 2. Its match request then drives a protocol simulation with a host drop.
- **Protocol simulation (`test/protocol-sim.test.ts`):** 16 peers over a seeded network: pair latency 30-200 ms,
  ±15 % jitter (reordering), 2-5 % loss per peer, skewed local clocks. Five seeds. Each run includes:
  - a host tab closing mid-race (migration to seat 1);
  - a peer losing its connection (AI takeover), then coming back (human return);
  - a forced one-off state corruption on one peer.

  The test checks that every surviving peer holds the identical canonical timeline (64-bit digest), and that
  every fake game state equals an independent replay of it. It also checks that only the corrupted peer was
  flagged and that it re-synced, that no seat's pad froze, and that packets stay ≤ 1,200 bytes. Further cases:
  battle parks instead of using AI, AI and empty seats are never waited for, and runs are deterministic per seed.

## Deploying (owner steps; nothing here has been deployed)

1. **Vercel project.** Import the repo in Vercel (or run `vercel link` inside `online/`):
   - set **Root Directory = `online`**, Framework preset "Other";
   - the Node.js version comes from `engines` (24.x);
   - no build command is needed: the functions in `api/` are compiled by Vercel, and `public/` is the static output.
2. **Redis.** In the project's dashboard go to Storage → Marketplace → **Upstash Redis**, create a database (pick
   the region nearest your function region) and connect it to the project. That sets `UPSTASH_REDIS_REST_URL` /
   `UPSTASH_REDIS_REST_TOKEN` (or the `KV_REST_API_*` names) for all environments.
3. **TURN.** In the Cloudflare dashboard go to Realtime → TURN Server and create a TURN key. Then, in Vercel →
   Settings → Environment Variables, add `CLOUDFLARE_TURN_KEY_ID` and `CLOUDFLARE_TURN_KEY_API_TOKEN` (the key's API
   token) as **Sensitive**, for Production (and Preview if wanted).
4. Stage the web app into `public/` (build output, not committed): `online/scripts/stage_public.sh` builds the browser app
   (`web/build.sh app page`; emsdk as in web/README.md) and writes `public/index.html` plus `public/b/<build>/` (the app, its
   resources and the built-in remaster pack, about 55 MB). `vercel.json` serves `public/b/` as immutable. Then deploy from `online/`
   with the CLI (`vercel deploy --prod`): the upload is the working tree (`.vercelignore` does not exclude `public/`), and Vercel
   compiles `api/`. A Git-integration build would not have `public/`, since the web build needs emsdk. CLI uploads are capped at
   100 MB of source files on Hobby and 1 GB on Pro (https://vercel.com/docs/limits).
   The leaderboards' run verifier ships with the function: `online/scripts/stage_verifier.sh <deploy folder>` (after `web/build.sh
match`) writes `verifier/` (the match module, its build id, the game's resources), which `vercel.json` includes with
   `api/leaderboards.ts` and `lib/server/run-verifier.ts` uses when `RUSH_MATCH_MODULE` is unset. Without it submissions answer 503
   `verifier_not_configured`. The app and the match module must come from the same build (the same build id).
5. Deploy. `GET /api/health` should show `"store":"upstash","turnConfigured":true,"onlinePublic":true`. Leave the deployment public
   (no Vercel password or deployment protection): online play is open to everyone, within the rate limits above.
   Production answers on https://rush.gross.is (the project's main domain) and on the older alias
   https://san-francisco-rush-2049-decomp-onli.vercel.app; both are project domains, so every production deploy serves both. Nothing in
   the code names a host: the page's lobby is its own origin (`stage_public.sh`), a room link is the page's own address, and the invite
   cookie (unused while invites are off) is host-only. The page's canonical and link-preview URLs (`web/shell/index.html`) name
   rush.gross.is. `ONLINE_ALLOWED_ORIGINS` is not set: the page calls its own origin, so neither host needs CORS.
6. Optional: Vercel Firewall rate-limit rules for `/api/*` as a second layer, and a spend cap on the Upstash
   database.

## Cost estimate (rough, unverified; re-check current prices)

Per plans/online.md lobby and signalling touch Vercel and Redis; gameplay never does. Assume one race cycle
is ~3 min in the lobby (room read every 3 s) plus ~5 min racing (a heartbeat every 15 s). Per player that is
~110 function invocations and ~600 Redis commands. A full 16-player room is then ~1,800 invocations and ~10k
commands per race.

| item                                                                                                                                        | per 16-player race                        | per 1,000 races                                                         |
| ------------------------------------------------------------------------------------------------------------------------------------------- | ----------------------------------------- | ----------------------------------------------------------------------- |
| Upstash Redis, pay-as-you-go (~$0.20 per 100k commands)                                                                                     | ~$0.02                                    | ~$20 (a fixed-price plan may be cheaper at volume)                      |
| Vercel functions (Pro includes a monthly allowance; then ~$0.60 per 1M invocations plus tiny active CPU, since waiting on Redis is not CPU) | ~$0.001                                   | ~$1-2 beyond the allowance                                              |
| Cloudflare TURN (~1 TB/month free, then ~$0.05/GB)                                                                                          | relayed peer ~1.5 MB, relayed host ~20 MB | normally inside the free tier (1 TB ≈ 50,000 races with a relayed host) |

The levers are the lobby poll interval (the largest share), the heartbeat interval and the list cache. Signalling
long polls cost ~4 Redis commands per second of waiting, and only while connections are being set up.

## Not built yet

- **The game side.** The web build (Emscripten/Wasm, WebGL2, AudioWorklet, the game's extracted resources bundled), snapshots and rollback
  inside the game (`gcb_step` match stepper, dirty-page snapshots), the sim/view split, and the canonical match
  start from a match request. These are plans/online.md phases 0-2.
- **16-player data.** Widening the per-player tables (plans/online.md refactor), 16 grid slots and spawns,
  and 16-row results. This is phase 3.
- **The browser host glue.** RTCPeerConnection setup driven by `/api/signal` and `/api/turn`, mapping data
  channels to seats, the clock offset to the server, and wiring the ONLINE screens (references/front-end-screens.md, still demo data) to
  these endpoints.
- Mid-race join into an AI seat (the protocol supports fast-forward from the log, but the lobby has no
  endpoint for it yet), replays, and a desync → AI-drop policy.

## Known limits

- In a room with only two humans, a network split makes both sides continue (see host migration); the higher
  epoch wins on reconnect.
- A host that is cut off but keeps running stays a "zombie" until it hears a higher epoch. Peers ignore its ticks.
  The real web host should also close its data channels and re-read the room from the lobby
  (`setHostHint`).
- The lobby's host and the timeline's host follow the same order rule, but are updated independently. During a
  migration they can briefly differ.
- Sessions are anonymous bearer tokens. There are no accounts. Leaderboard identity is a browser-held secret: clearing the browser's
  storage loses the player's name and entries for good.
