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
