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
| `src/star-transport.ts` | `StarTransport`: the host offers one `RTCPeerConnection` per other human seat, peers answer; data channel `rush`, unordered, `maxRetransmits: 0`. ICE is held back until its offer or answer is posted, and queued until the remote description is set. The peer connection comes from an injected factory. |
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
`env.rush_snapshot_restore(tick)` and `env.rush_snapshot_hash(outPtr)`. Tested against a mock module with the same
semantics (`test/mock-match-module.ts`), including three NetMatch peers with rollbacks.

The module is built with `-sMEMORY64=2`: wasm32 underneath, but its pointer, `size_t` and `long` parameters are i64,
which JavaScript passes as BigInt. The web host calls lane wasm's u32 wrapper exports under the names above and
passes every argument as a u32 number. `checkedMatchExports` wraps every call: an export that still takes or
returns a BigInt throws an `ExportSignatureError` naming it. `test/export-signatures.test.ts` checks this against
real hand-assembled Wasm modules.
