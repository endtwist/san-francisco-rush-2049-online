# netstart: the online start's camera and the race's frame drops

Branch `online/netstart` from `origin/online/racefix` (38671d4d7). Not deployed. The player's report (production 44210b4f2881d283, a
2-player race New York - Irvine, ~70-90 ms round trip, home Wi-Fi): "the start caused some funky camera motion, but seemed to get better";
"not sure if completely consistent framerate, seemed like it had some drops".

## How it was measured

- `RUSH_NET_TRACE=1` (new, tests only): every display frame of the race (its interval, work, frame handoff, draw, the two frames it blends,
  the draw clock, view 0's eye from the frame header, the local and first remote car as drawn, the JS heap) and every worker step (time,
  ticks, re-simulated ticks, rollback depth, snapshot saves and restores, window, time-sync lag, clock offset). online_e2e writes them to
  `page<i>_trace.json`; `web/test/net_trace.mjs` splits the race into its first 10 s after tick 0 and the rest.
- `online_e2e --chrome-trace S`: a Chromium trace of both pages and their workers; `tools/ctrace*.mjs` summarise it.
- Link (`conditions.txt`): 15 ms + 0-10 ms jitter per hop, both ends (one way 30-50 ms, round trip ~80 ms), 0.5 % loss per hop, two 250 ms
  main-thread stalls of the peer page (ticks 1200 and 2100), high quality forced on both pages (`RUSH_SLOW_DEVICE_BENCH_MS=1000`: the CPU bench
  under this machine's load turned it off on one page at random). Metal (ANGLE Metal Renderer: Apple M3 Max in every report).
- Before: the racefix build (`03baad7c8b315778`) with this branch's traced page bundle (the page code differs only by the trace). After:
  this branch. Pairs run back to back, alternating order (r3 and r5 after first).
- **The machine was shared**: a Blender lane held the GPU at 93-100 % utilisation for the whole lane (ioreg Device Utilization) and the load
  average moved between 8 and 75. Absolute frame times are this machine's under that load; the before/after pairs are what compares.

## Causes found

### The start's camera (production and racefix)

1. **The warm-up's last frames were the race's first frames.** Before tick 0 the worker simulates the race's first 120 ticks (the renderer
   warm-up) and the page draws them; the drawing instance keeps the last pair (ticks ~111-119). The race's first display frames drew that pair
   until the race's own frames came: the camera showed the countdown's fly-in two seconds on, then jumped ~380-440 ft back to its start. Also
   the warm-up's last built frame was left in the worker and posted by the race's first step as a race frame (tick 113 at race tick ~20).
   Every traced run before: 2-5 such frames per page at the start (`p0_nyc` is the production build, on time: 2 frames, then a 380 ft
   jump). With racefix's start (tick 0 ten fields after the first frame) this is in the visible fly-in. Clips: `clips/clip_b` (first frame
   the grid at the end of the fly-in, then the fly-in's start) against `clips/clip_a`.
2. **A loaded page started 400-800 ms late** (`b0_nyc`: "racing (443 ms after tick 0)", netfix's runs up to 779 ms): the page drew every
   warm-up frame, however long the draws took, and took the worker's "warmed" only after them. The race then began with ~27 ticks to catch up
   plus the first canonical rollback (depth 29), and the picture froze ~200 ms and jumped, in the fly-in.
3. The lobby clock estimate was one /api/health answer with no round-trip correction, taken while the page loads the game; a peer's
   timeline clock starts from it, so its first PONG stepped it (48 ms = 3 ticks in `p0_nyc`), the simulation paused and the draw
   extrapolated the fly-in camera ~2 ticks past its frames.

Not a cause at 80 ms: the prediction window and the start window. The first canonical rollback on time is 2-11 ticks (`rollback depth` rows),
the window 26 (host) / 40 (peer) until measured, no deep rollbacks (over 12) at the start in any on-time run, no holds.

### The frame drops

4. **Synchronous GL reads every frame.** The high-quality passes (reflection, backdrop, look, the multisampled target) saved and restored
   the framebuffer, viewport and clear colour with glGetIntegerv / glGetFloatv. In Chromium each is a synchronous round trip that waits for
   the GPU process to run every command before it, and the GPU process waits for the GPU while it presents. Chromium trace (`chrome/`):
   before, the pages' animation frames spent **47-53 % of their time** blocked in those calls (GetIntegerv 0.6-0.7 a frame, 5.9-9.7 s per
   20-25 s); 530-552 animation frames over 16 ms, 319-340 of them mostly waiting. After: 0 ms, 74-77 over 16 ms.
5. **A new ~930 KB ArrayBuffer per frame** from the worker (30 a second): ~28 MB/s of external memory for the page's and the worker's GCs.
   Before: a full mark-compact on the page every 1.5-2 s (12-20 in 20-25 s, up to 18.5 ms each), ~5 heap drops over 1 MB a second.

Measured and not a cause: the frame handoff (putPending ~1 ms p95), snapshot saves (5-10 ms p95 under this load, inside the worker's own
steps), worker GC (small).

## Fixes (commits)

- `b707ec8dd` Renderer: `gl.h` `gl_state_*`: every glBindFramebuffer / glViewport / glClearColor of the renderer goes through a shadow of
  that state, and the passes read the shadow (the first read of a value never set asks GL once). View only; native builds compile it too.
- `b3771bcde` Online page and worker:
  - the race's first frame (kept from the warm-up, its texel flush cleared) becomes both frames of the drawing instance's pair after the
    warm-up and is drawn: from tick 0 the screen holds the fly-in's start until the race's own frames come;
  - the warm-up's last built frame goes as a warm-up frame;
  - warm-up frames that arrive past the warm-up's deadline are not drawn (their texels are kept), so the page is at tick 0 on time;
  - frame messages reuse a pool of buffers the page sends back (`frame-buffer`);
  - the lobby clock: the shortest of 5 /api/health round trips, its server time at the trip's middle;
  - `RUSH_NET_TRACE=1` (tests).
- `70c81e387` online_e2e `--chrome-trace`, `--stall-at T1,T2`, the trace files; `web/test/net_trace.mjs`.

No game code, no netcode window logic and no match module change: the simulation, hashes and replays are the racefix build's.

## Before / after

`agg_r2-5.md`: four pairs, both pages, median (min-max) over the 8 page runs of each side. Full per-run tables: `tables_r2-5.md`,
`runs/*.trace.md`.

Pairs r2, r3, r4, r5: median (min-max) over 8 before and 8 after page runs

| figure | first 10 s before | first 10 s after | rest before | rest after |
|---|---|---|---|---|
| frame p50 ms | 16.7 (16.7-16.7) | 16.7 (16.7-16.7) | 16.7 (16.7-16.7) | 16.7 (16.7-16.7) |
| frame p95 ms | 33.4 (33.4-66.7) | 33.3 (16.8-50) | 33.4 (33.3-50) | 33.4 (33.3-100) |
| frame p99 ms | 50 (33.4-166.7) | 33.4 (33.3-100) | 50.1 (33.4-66.7) | 83.4 (33.4-183.3) |
| frame max ms | 50.1 (50-266.6) | 50.1 (33.4-166.6) | 300 (133.3-816.6) | 250 (183.4-633.4) |
| frames over 20 ms | 130 (105-142) | 39 (21-138) | 951 (175-1121) | 320 (251-760) |
| frames over 33 ms | 8 (2-38) | 5 (0-38) | 103 (15-243) | 132 (28-376) |
| frame work p95 / max ms | 30.9 / 44.3, 29.2 / 60.5, 40.6 / 234.7, 40.5 / 236.2, 65.1 / 216.1, 59.1 / 258.9, 25.9 / 43.8, 26.6 / 41.3 | 15.6 / 33.3, 15.5 / 27.6, 21.2 / 36.6, 21.7 / 54.3, 15.7 / 29.4, 16.2 / 42.2, 18.8 / 56.5, 19.9 / 36.5 | 20.3 / 84.4, 19.7 / 82.9, 40.9 / 808.2, 40 / 810.8, 31.7 / 239.8, 31.6 / 389.1, 29.7 / 156.1, 28 / 130.6 | 15.5 / 99.8, 15.6 / 123.6, 15.1 / 127.5, 17 / 166.4, 13.9 / 633.7, 13.5 / 571, 18.3 / 217.9, 17.5 / 238.6 |
| frame handoff p95 ms | 1 (0.7-1.4) | 1.2 (0.9-1.3) | 1.1 (0.7-1.2) | 1.1 (0.9-1.3) |
| main-thread GC (heap drops > 1 MB) | 19 (14-23) | 13 (12-19) | 172 (154-210) | 89 (80-105) |
| long tasks (> 50 ms) | 1 (0-25) | 0 (0-1) | 17 (2-90) | 1 (1-3) |
| frames of a future tick (stale warm-up frames) | 4 (3-5) | 0 (0-1) | 0 (0-0) | 0 (0-0) |
| picture held max ms | 133.4 (100.1-266.6) | 133.3 (100-183.4) | 366.6 (133.3-833.3) | 266.7 (250-633.4) |
| camera jumps > 2 ft (wall clock) | 12 (7-23) | 16 (8-40) | 134 (32-288) | 141 (45-186) |
| camera jumps > 1 ft (game time) | 3 (2-6) | 2 (2-4) | 15 (4-26) | 12 (4-29) |
| local car jumps > 1 ft (game time) | 0 (0-3) | 0 (0-0) | 10 (3-14) | 10 (2-29) |
| remote car jumps > 1 ft (game time) | 0 (0-4) | 0 (0-0) | 9 (3-13) | 10 (2-31) |
| worker step p50 / p95 ms | 7.8 / 24.5, 8.4 / 23.5, 11.1 / 38.8, 10.4 / 34.6, 11.1 / 27.8, 10.3 / 28.8, 12.6 / 40.5, 12.5 / 43.3 | 11.8 / 34.9, 11.6 / 33.7, 19.6 / 62.2, 16.8 / 55, 11.6 / 37.3, 11.6 / 34.3, 14.5 / 52.6, 15.4 / 49.6 | 10.2 / 25.1, 9.6 / 22.7, 14.4 / 35.1, 12.7 / 30.4, 13.5 / 30.1, 12.4 / 27, 16 / 40.4, 14.3 / 36.8 | 12.9 / 33.2, 11.4 / 31, 14 / 33.2, 13.4 / 32.8, 12.5 / 33.1, 10.3 / 24.2, 13.7 / 38.2, 13.7 / 35.8 |
| rollback depth p95 / max | 5 / 6, 8 / 13, 5 / 6, 10 / 12, 5 / 6, 9 / 9, 6 / 7, 10 / 14 | 6 / 7, 10 / 11, 8 / 10, 12 / 14, 6 / 7, 11 / 11, 8 / 10, 12 / 14 | 5 / 7, 8 / 12, 5 / 8, 7 / 10, 5 / 7, 7 / 10, 5 / 9, 7 / 13 | 5 / 8, 7 / 10, 5 / 7, 7 / 13, 5 / 7, 8 / 13, 5 / 8, 7 / 12 |
| rollbacks deeper than 12 | 0 (0-1) | 0 (0-2) | 0 (0-1) | 0 (0-1) |
| time-sync lag max (ticks) | 1.6 (0.3-4) | 2.3 (0.4-5.6) | 3.1 (0.5-10.6) | 4.1 (1.2-11.3) |

The rest of the race includes the two deliberate 250 ms stalls of page 1 (one frame each). The worker's steps in the first 10 s are slower
after (p50 11.6-19.6 ms against 7.8-12.6): the page's thread no longer sleeps in GL waits, and on this CPU-starved machine its drawing takes
that time from the worker; in the rest they are the same.

The traced pair `t1` (Chromium traces, both pages): animation frames waiting on the GPU process 47 / 48 % before, 0 / 0 % after; renderer
main-thread tasks over 16 ms 626 / 630 before, 118 / 111 after; main-thread mark-compacts 15 / 12 before, 4 / 8 after.

## Tests

- Unit tests (match module of the racefix build, unchanged): online 225 passed, 1 skipped (`revalidate-real`: needs three match builds);
  web/online 126 passed.
- online_e2e on the after build: race (default link, 40 + 0-30 ms per hop, to the finish) PASS, 0 mismatches; battle (45 s) PASS, 0
  mismatches; stunt to the end 0 mismatches, flagged only by the ghost-car blink check (3 of 660 runs, identical on both pages: game side,
  as in netfix's gatex_stunt); a whole race on the NYC link PASS, 0 mismatches, results equal. Every pair r2-r5, t1 and the clip runs: 0
  mismatches, 0 desyncs.
- Native (`logs/det.log`, `native/`; the racefix lane's binaries: no game, bridge or tool source differs): the online native match (net_game
  x2) passes; rollback_test race from the online start and the solo start 0 mismatches; `--host-view-jitter` 0 mismatches; view seat 0 and 2
  identical hash files; 8 humans on the autopilot to the race's end, 10855 rollbacks, 0 mismatches.
- Replays: the match module and the game code are unchanged, so every leaderboard run validates as on racefix (no re-validation run).

## Not fixed / open

- **Steady 60 fps on this machine is not shown**: with another lane holding the GPU at ~99 %, frames still miss vsync after the fix, now
  without the page's thread blocked (frame work p95 14-22 ms against 20-65 ms). Frames over 33 ms in the rest of the race are no better
  (median 132 against 103, both ranges wide); frames over 20 ms are a third. A measurement on an idle GPU is still to be done.
- The race's first ~0.4 s: under this load the worker's first frame builds take 25-45 ms each (the fly-in's whole-track view), so the start
  frame is held ~100-180 ms before the fly-in moves (`picture held max`, unchanged). On a machine not shared with Blender these are a
  quarter of that.
- Local-car corrections from rollbacks (contacts with the remote car) still move the camera 1-2 ft a few times a race; the camera is not
  eased (car_view_smooth eases only the other cars).
- The skipped unit test (`revalidate-real`) needs three match builds; the match module is unchanged here.

## The performance gate

`web/test/perf_gate.mjs` (load-independent figures: synchronous GL waits, thread CPU time, page allocation, full GCs, CPU long tasks, stale warm-up frames). Results, thresholds and verdicts: `gate/README.md` (before FAIL x3, after PASS x3).
