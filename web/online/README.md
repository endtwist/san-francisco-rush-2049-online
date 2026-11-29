# web/online: the web host's online module

The TypeScript half of online play in the web build: the lobby client, WebRTC in the star topology, TURN,
the protocol library's `NetSession` driven against the game's input timeline, and the host side of the
in-game ONLINE screens. It is standalone until the web build (lane "wasm") exists, and drops into `web/`
as it is. It imports the protocol library from `../../online/lib/protocol`, and the lobby's types and
(tests only) its dev server from `../../online`.

| file | what |
| --- | --- |
| `src/lobby-client.ts` | `LobbyClient`: one method per endpoint of `online/README.md`; errors are `LobbyError {status, code, body}` (status 0: no answer). |
| `src/turn.ts` | `iceServers()`: minted TURN credentials; on 503 `turn_not_configured` the body's STUN servers; when the lobby is unreachable a public STUN list. |
| `src/signalling.ts` | `SignalChannel`: posts offers / answers / ICE to `/api/signal` and long-polls this player's mailbox until stopped. |
| `src/star-transport.ts` | `StarTransport`: the host offers one `RTCPeerConnection` per other human seat, peers answer; data channel `rush`, unordered, `maxRetransmits: 0`. ICE is held back until its offer or answer is posted, and queued until the remote description is set. The peer connection comes from an injected factory. The lobby's `host` message (a new host term) moves the star: every link closes, the new host offers to every other human seat (`setHost`). |
| `src/net-match.ts` | `NetMatch`: `matchInfoFromRequest` → `NetSession`, and the frame loop of `session.ts` against `GameTimeline`. |
| `src/online-types.ts` | The ONLINE screens' contract (`game/boot/online_link.h`) in TS, with the C names; `ScreensPort`. |
| `src/state-layout.ts` | `OnlineState` / `OnlineAction` in the exact C byte layout, for the Wasm build to write into and read from linear memory. |
| `src/screens-host.ts` | `LobbyScreensHost`: takes the screens' actions, makes the lobby calls, polls the room and the list, publishes `OnlineState` (rooms, seats, match request, status line). |

## Tests

```sh
npm install
npm test          # vitest
npm run typecheck
```

- `lobby-client`, `turn`: every endpoint against a local lobby (the `online/` dev server on its in-memory store), and the three ICE sources.
- `star-transport`: a host and 4 peers over a fake in-memory `RTCPeerConnection` whose SDP and ICE go through the real `/api/signal`; datagrams flow both ways.
  A second run: the host goes silent, three peers report it (`/api/rooms/:id/host-lost`), and the star re-forms around the new host from the lobby's `host` message.
- `snapshots`: `LinearMemorySnapshots` over a plain memory with misaligned ranges and a growing sim zone: the start and the newest kept tick as images, older kept ticks as the pages the next save changed (an undo log), every restore exact.
- `net-match`: three `NetMatch` peers over a 40 ms in-memory link with the protocol tests' fake game; every canonical tick and the state hash agree.
- `state-layout`: compiles a C program against `online_link.h` and compares every offset and size (skipped only when there is no `cc`).
- `screens-host`: battle settings (teams, points, minutes), join by code, change car, settings, kick, hand over host, start, match done, quick match, errors.
- `e2e-lobby`: 2, 4, 8 and 16 players create, browse, join, ready and start; every player gets the same match request.

## Provisional

- `GameTimeline` (`net-match.ts`) is the smallest boundary the protocol needs. Lane "rollback" defines the real one between the web host and the Wasm game.
- `ScreensPort` has an in-memory implementation only (`MemoryScreensPort`). The Wasm one writes `encodeState()` into linear memory for `online_link_publish` and reads posted actions with `decodeAction()`.
- `ping_ms` of the room list is -1 (unknown); results are not filled (they come from the race, not the lobby).

## The game behind NetMatch in the web build (`src/wasm-game-timeline.ts`)

`WasmGameTimeline` implements `GameTimeline` over the game's online match calls (gcb.h "the online match",
gcb_match.c) through the Wasm exports; `LinearMemorySnapshots` is the snapshot store those calls use (save /
restore / hash of the linear memory ranges the web glue reports, the sim zone last, its growth zeroed on restore).
`MatchModuleExports` is the export list the web build has to provide (lane wasm):
`memory`, `_malloc`, `_free`, `_gcb_web_match_begin`, `_gcb_web_snapshot_ranges` (both small C glue of the web host),
`_gcb_match_advance`, `_gcb_match_rollback_to`, `_gcb_match_state_hash`, `_gcb_match_reset_to_start`,
`_gcb_match_simulated_tick`, `_gcb_match_over`; and the module imports `env.rush_snapshot_save(tick)`,
`env.rush_snapshot_restore(tick)` and `env.rush_snapshot_hash(outPtr)`.

The snapshots are an undo log (measured in the 4-page browser race: 70-75 MB kept instead of 173-211 MB for a start plus
four full copies; a save costs 2.1 ms, a restore 1.1 ms). The start and the newest kept tick are images in memories that mirror
the game's address space (only the pages written are resident; the start's zero pages are never written). An older kept tick holds
only the anchor's bytes that the next save overwrote, about 0.4 MB. A save compares every 4 KB page of the ranges with the anchor
in a 183-byte Wasm helper (SIMD over two memories). A compare in JS costs about 20 times a copy of the state; this one costs
about as much as the copy. The ring is sized from the protocol: `ringFor(rollbackWindow 10, saveEvery 5)` = 5 kept ticks.
A rollback deeper than that goes back to the start. Tested against a mock module with the same
semantics (`test/mock-match-module.ts`), including three NetMatch peers with rollbacks.

The module is built with `-sMEMORY64=2`: wasm32 underneath, but its pointer, `size_t` and `long` parameters are i64,
which JavaScript passes as BigInt. The web host calls lane wasm's u32 wrapper exports under the names above and
passes every argument as a u32 number. `checkedMatchExports` wraps every call: an export that still takes or
returns a BigInt throws an `ExportSignatureError` naming it. `test/export-signatures.test.ts` checks this against
real hand-assembled Wasm modules.

## Host migration in the browser (the lobby as arbiter)

The star has no links between peers, so the peers cannot agree among themselves on a new host (when they tried, two of them
each claimed it and the match split into two timelines). The session runs with `hostArbiter: 'lobby'`
(`online/lib/protocol/session.ts`, `host-term.ts`):

- a peer that hears nothing from the host for `hostTimeoutMs` (1.2 s in the page, `RUSH_HOST_TIMEOUT_MS`) posts
  `/api/rooms/:id/host-lost` (notice `host-silent`, repeated while the host stays silent);
- the lobby moves the term when a majority of the other human seats have reported the same host and term within 3 s. The new
  host is the first reporter after the old host in the match's migration order. The term is the protocol's epoch. Only the
  lobby moves it, so two hosts can never share a term;
- every member's signal mailbox gets the lobby's `host` message ahead of the new host's offers, and the star re-forms around the
  new host (`StarTransport.setHost`);
- every report carries the reporter's canonical log length. The term carries `resumeAt`, the longest any reporter holds; a
  report against the old host that arrives after the change and holds more raises it, and the lobby sends the term again;
- the new host gathers HELLOs (or INPUTs) for up to `gatherTimeoutMs` (1.5 s). It fetches any canonical ticks a peer holds beyond
  its own (SYNC_REQ), and it waits for every tick below `resumeAt`, however late the peer holding them re-links (up to 4 x the
  budget, for a reporter that died meanwhile). Only then does it resume, so no tick the old host made canonical is replaced.
  `truncatedTicks` in the session's stats counts the canonical ticks a peer ever dropped. The protocol sims check that it stays 0
  when the survivor with the most ticks re-links after the budget. The first tick of the new term carries HOST_CHANGE, plus
  AI_TAKEOVER for the old host's seat when it did not answer;
- a host whose own tab was frozen for longer than `hostTimeoutMs` finalises nothing until the lobby confirms its term (notice
  `host-check`, `GET /api/rooms/:id/match`). If the term has moved, it becomes a peer of the new host, drops the ticks the new host
  does not share, and gets its car back through HUMAN_RETURN.
