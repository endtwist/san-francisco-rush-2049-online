# racefix: the online race's countdown and the drones' finish times

Branch `online/racefix` from main 3c6774a36 (production 44210b4f2881d283). Final build `03baad7c8b315778` (app and match module).
Raw runs (page logs, report.json, whole-run videos and sound) stay in `~/Source/rush-2049-online-lanes/racefix/runs`; this folder keeps
the clips, contact sheets, chosen full-size frames, results screens and the check logs.

## 1. No countdown

**Cause** (`Rush2049-Mac/Sources/GameCoreBridge/gcb_online_match.c`): an online match's tick 0 was 60 fields after the race's first
frame (`start_after = 60`, since the online start was written: 9b737df6a / a57c49ccf). The game's countdown is 3.5 s from that frame
(`race_state.c` pre_go: the intro camera, "3", "2", "1", GO), so its first second ran inside the canonical start, which nobody sees or
hears: no intro fly-in, the "3" on screen for half a second and its call never played (the sound trace: `logs/sound_start_after_60.log`
has no id 75). What was left was 2.5 s that opened mid-countdown.

**Not a netsmooth / netfix regression**: the previous ship build (uisheen-ship b165386c6) shows exactly the same start (the
`prev_p1_*` runs in the lane folder; the same "2" at the same tick in both). The speculative tick, the warm-up's return to the start and
the start-window changes do not move or hide it: the frames and the sounds are the game's own on the drawn ticks. A completely blank
countdown did not reproduce here; with only 2.5 s left, a page whose first frames stalled or that came on screen late would show little
or none of it.

**Fix**: tick 0 is 10 fields after the race's first frame. The whole countdown is in the drawn and mixed ticks: the intro camera, "3" from
the first frame with its call at tick 19, "2" at 79, "1" at 139, GO at 199 (`logs/sound_start_after_10.log`). Ten rather than one: at 1
(and 2) the grace blink of a re-placed car showed a body for a single field (online_e2e short runs in 4 of 5 races with a re-placement); at 10 the race clock
stands on every tick where it stood at 60 modulo the 10 fields the drawn frames and the blink repeat in (1 of 4 races; base 0 of 5 here,
netfix's README had the same flag in 4 of its 18 races on base code). Open: see the last section. Every mode's online start
moves the same way; solo runs (TIME TRIAL, leaderboards) keep their own start (web_match.c, 60), so no recorded run changes.

Evidence (real Mac frames, Metal, worker path as production, clip with the page's sound):
- before: `base_p1_av/` (1 human + 7 AI), `base_p2_av/` (2 humans): `page<i>_start.mp4`, `_sheet.png`, frames `_12` .. `_32`
- after: `final_p1_av/`, `final_p2_av/` (both pages)

## 2. Unfinished drones have no time

**The original**: it never times a car still racing. The race ends once every human has finished and slowed
(`race_all_finished_check`), the drones still on the road, and its race results table lists the human players only (`fe10_ptres.c`:
`num_humans + 1` rows; one short of the laps reads "DNF"). Nothing projects a time and the race does not run on.

**Fix** (online only, `gcb_online_match.c` `projected_time_ms`): online results list every car, so a drone still racing at the race's end
finishes at race time x race length / its distance (its own average pace kept to the line; `app_race_length`: the first lap plus
`lap_length` per lap after it, the distance a car has at its finish). Taken from the race's end tick, which is canonical, so every page has
the same times (online_e2e compares them: equal on both pages). All unfinished cars share the race time, so their times fall in place
order and after every real finish; a projection is never before the row above it. A player who left still reads DNF. Leaderboard runs
use their own result (`web_solo_result`), untouched.

**Time digits**: the results' times were in font 12, whose digits are unevenly spaced ("3:20.10 8", `base_p1_av/results_times_4x.png`).
They are now in the game's results font (font 3), as the original's standings draw them (`final_p1_av/results_times_3x_fontcheck.png`).
The NEXT RACE coin is the online/roomname lane's, left alone.

Evidence: `base_p*_av/page*_results.png` ("-" for 4th-8th) and `final_p*_av/page*_results.png` (every car timed).

## Checks (final build, `logs/final.log`)

- online unit tests 225 pass, 1 skipped; web/online 126 pass (RUSH_MATCH_MODULE = this build)
- replay re-validation (`revalidate_check.ts`): three runs posted on production's build 44210b4f2881d283, re-validated on 03baad7c8b315778:
  3 valid, 3 carried, 0 flagged (`logs/final_revalidate.log`)
- native: online native match (two net_game peers through NetSession) pass; rollback_test from the new start (`--start-after 10`): race
  2 humans with forced rollbacks, `--host-view-jitter`, view seat 0 vs 2 identical, 8 humans on the autopilot to the race's end: 0
  mismatches
- online_e2e (Metal): 1 page + AI and 2 pages, worker path with sound and video: PASS, 0 mismatches. 2 pages on the page path: 0
  mismatches, equal results, flagged only by the ghost-blink check (1 of 118 runs of a re-placed car's body shorter than two fields,
  identical on both pages)

## Open

- The ghost-blink check (NEW blink style, render/ghost_car.h GHOSTING_BLINK): a single-field body run in 1 of 4 races at the final start
  (4 of 5 at start 1 or 2, 0 of 5 on base here). Display only, identical on every page, no hash effect; the phase of the blink against the
  drawn fields depends on the start offset. Not fixed.
- A page that comes on screen late (its start-up past the lobby's startAt) still shows the countdown from where the clock is.
