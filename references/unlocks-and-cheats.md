# Unlocks, cheats and developer leftovers

This file covers how Rush 2049 decides what is unlocked (tracks, arenas, cars, circuits and car parts),
the 21 cheats of the CHEATS screen with their button codes, the hidden main-menu entries left over from
development (DEBUG, PATH EDITOR, WEB SITE, EXIT GAME) and the build stamp on the MIDWAY screen. The last
section describes the "unlock all" option, which is an addition of this project's apps and not part of
the original game.

Code: `game/unlocks/unlocks.c` (progression), `game/unlocks/cheats.c` (code matcher, circuit progress),
`game/frontend/fe10_cheats.c` (CHEATS screen), `game/debugmenu/debugmenu.c` (main-menu leftovers). The
profile fields the rules read are described in `controller-pak-and-saves.md`.

## Game button bits

Codes and menus use the game's own button bits (remap table 0x8011FAD4; see `input-and-controls.md`):

| Button | Bit | Button | Bit |
|---|---|---|---|
| START | 0x1 | D-Up | 0x400 |
| A | 0x2 | D-Down | 0x800 |
| B | 0x4 | D-Left | 0x1000 |
| Z | 0x80 | D-Right | 0x2000 |
| L | 0x100 | C-Up | 0x4000 |
| R | 0x200 | C-Down | 0x8000 |
| | | C-Left | 0x10000 |
| | | C-Right | 0x20000 |

Words: edge (newly pressed) 0x8015694C, held 0x80156944, auto-repeat up / down 0x80149784, all ports
OR-ed together.

## Unlock arrays

The game keeps one byte per item per player (1 = unlocked). Player p's array is at base + p * n.

| Array | Address | n | Items |
|---|---|---|---|
| tracks | 0x80150DD8 | 19 | 0-5 TRACK 1-6, 6-13 battle arenas DM1-8, 14-17 STUNT 1-4, 18 OBSTACLE |
| cars | 0x80150E30 | 13 | the 13 cars |
| circuits | 0x80150E88 | 4 | BEGINNER, INTERMEDIATE, ADVANCED, EXTREME |
| transmissions | 0x80150EB8 | 8 | |
| engines | 0x80150ED8 | 9 | |
| tires | 0x80150F00 | 5 | |
| frames | 0x80150F40 | 6 | |
| circuit placed this session | 0x80150F7C | 4 (s8) | kept until the profile is saved |

None of these arrays is saved. They are rebuilt from the player profile and the cheats by
`unl_recompute` (0x800F2A28), which runs when the PLAYERS screen is left and after each race.

| Function | ROM | What it does |
|---|---|---|
| `unl_recompute` | 0x800F2A28 | rebuilds every player's arrays from the profile and the ALL CARS / TRACKS / PARTS switches |
| `unl_any_circuit` / `unl_any_track` | 0x800F7564 / 0x800F7644 | item unlocked for any active player |
| `unl_frame_unlocked`, `unl_tire_unlocked`, `unl_trans_unlocked`, `unl_engine_unlocked`, `unl_car_unlocked` | 0x800F75B0 / 75D0 / 75EC / 7604 / 7620 | one player's array entry (car select) |
| `unl_snapshot`, `unl_diff_new` | parts of `results_flow_update` 0x800F5F90 | copy the arrays before the race (snapshots at 0x801426A0.., 0x801426F0.., ...) and flag players whose arrays changed (s8 0x80142694[p]) |
| `unl_bitcount` | 0x800B78A4 | count the set bits among the low n bits (coin counting) |
| `unl_circuit_progress` | 0x8039B120 | placing in a circuit opens the next one at once (session flag), for player 0 when the standings show |

After a race the results flow snapshots, recomputes and compares. A player with a change gets the
CONGRATULATIONS! YOU JUST UNLOCKED: screen, with hint lines such as PLACE IN CIRCUITS TO UNLOCK RACE
TRACKS, COLLECT COINS TO UNLOCK CARS and ACCUMULATE MILES TO UNLOCK CAR PARTS.

## Unlock conditions

### Coins

Each race track record holds a u16 coin word and so does each stunt track record: two bytes of 8 coin
flags each. Counts are set bits summed over the 6 race tracks (at most 48 per byte) or the 4 stunt
tracks (at most 32 per byte). The two bytes are the two kinds of coin; which colour is which byte is not
known.

### Cars

Names come from the pointer table 0x80110D70 in car-select order.

| Index | Car | Condition |
|---|---|---|
| 0-5 | FORMULA 1, 8-BALL, ROCKET ZX, MAGNUM, SUPER GT, BRUISER | always |
| 6 | LOCUST LX | race coins, low byte: all 48 |
| 7 | GX-2 | race coins, high byte >= 24 |
| 8 | MINI XS | race coins, high byte >= 36 |
| 9 | VENOM | stunt coins, low byte: all 32 |
| 10 | CRUSHER | stunt coins, high byte >= 16 |
| 11 | EURO LX | stunt coins, high byte >= 24 |
| 12 | PANTHER | every coin: race 48 + 48, stunt 32 + 32 |
| all | | ALL CARS cheat |

### Tracks and arenas

| Track | Condition |
|---|---|
| TRACK 1-4, DM1-4, STUNT 1 | always |
| TRACK 5 | placed in BEGINNER (any of the three placing words at profile +0x68A / +0x68C / +0x68E nonzero), or the session flag 0x80150F7D |
| TRACK 6 | placed in INTERMEDIATE (+0x6A6..+0x6AA) and an Expansion Pak present (s8 0x80156994); or session flag 0x80150F7E |
| STUNT 2 / 3 / 4 / OBSTACLE | total stunt points (4 x s32 at profile +0x518 + 0x40 k) >= 100,000 / 250,000 / 500,000 / 1,000,000 |
| DM5 / 6 / 7 / 8 | total battle points (8 x u16 at profile +0x614 + 0xC k) >= 100 / 250 / 500 / 1000 |
| all 19 | ALL TRACKS cheat |

Without an Expansion Pak, TRACK 6 can only come from the ALL TRACKS cheat.

### Circuits

| Circuit | Condition |
|---|---|
| BEGINNER | always |
| INTERMEDIATE | placed in BEGINNER |
| ADVANCED | placed in INTERMEDIATE, Expansion Pak only |
| EXTREME | placed in ADVANCED; without the pak, placed in INTERMEDIATE (ADVANCED is skipped) |
| all 4 | ALL TRACKS cheat |

### Car parts

Miles = sum of the 12 s32 mileage words at profile +0xE4 + 0x60 k, divided by 10 (truncating). Part
names are listed in string order.

| Part | Always | Unlocked at miles |
|---|---|---|
| transmissions | AUTOMATIC, MANUAL | SPORT AUTO, SPORT MAN. 200; PRO AUTO, PRO MAN. 500; BATTLE and BATTLE MAN. never (forced to 0 even with ALL PARTS) |
| engines | 3.2L HP V6, TURBO 350, 6.2L V8 | 5.0L HP V6 250; TURBO 400 500; 7.0L V8 800; 6.5L HP V8 1200; TURBO 500 1600; 8.0L V10 2000 |
| tires | RADIALS | ALL TERRAIN 100; SLICKS 300; OFF ROAD 600; PRO SLICKS 1200 |
| frames | LIGHT, STANDARD, HEAVY | LT. ALLOY 150; STD. ALLOY 400; HVY. ALLOY 700 |
| all | | ALL PARTS cheat, except the two BATTLE transmissions |

### Quirks of unl_recompute

- With ALL TRACKS on and no Expansion Pak, "ADVANCED locked" is written once after the player loop to
  index [n][2], a player slot past the active ones. ADVANCED therefore stays open for every real player.
- The car loop re-reads the player count (s16 0x8014A108) on every pass.
- A player slot without a profile keeps its previous car and part arrays; only its tracks are reset.

## What car parts change

Parts change physics tables, not the race model. The selected part index goes into the car-type bytes
and indexes float tables in the main code segment:

- Transmission (car +0x9): gear ratios at 0x80110EC0, 8 rows x 6 (neutral, 1-4, reverse). Forward
  gears: AUTO / MAN {3.1, 1.78, 1.29, 1.0}; SPORT ends {..., 1.30, 1.02}; PRO {..., 1.25, 0.98};
  BATTLE {..., 1.40, 1.10}. Read by `transmission` 0x800E2C70. A per-gear multiplier table at
  0x80110F80 (8 x 6) is read by 0x800BCBB8.
- Engine (car +0xC): 0x80111130 [9][3] = 1.0, 1.0, 1.0, 1.03, 1.06, 1.10, 1.13, 1.16, 1.20 (read by
  0x800BCBB8) and 0x801110C4 [9][3] = 2.2 .. 2.6 (read by `enginetorque` 0x800E2D18). The second index
  (car +0xB, 3 columns) is probably the handling setting.
- Tires (car +0xD): 0x801111E0 [5][3] (all 0.2, read by `antispin_gain_get` 0x800D0A34) and 0x8011121C
  [5] = {1.0, 0.9, 0.8, 1.0, 1.0} (read by `carsetup` 0x800D0BA0).
- The car-select garage shows part models ENGINE01-05G1, FRAME01-03G1, TIRE01-04G1 and TRANS01-02G1
  from the resource `fe_garage` (number 56).

Each car's part choices are saved in the profile: the s8 at +0x744 + car * 0x10 + option (option 1
engine, 2 tires, 3 frame), read with `profile_car_part_get` 0x800CDA60 and written with
`profile_car_part_set` 0x800C7578. Physics details are in `car-physics.md`.

## Getting the CHEATS menu

Two ways:

1. **Button code on the main menu.** Hold L + R + C-Up + C-Right and press Z. This is code record 21,
   armed when the main menu is entered. It sets s8 0x801164A1 and a CHEATS item appears under VIDEO.
2. **Developer name.** When a Controller Pak profile named `000F1CC5 EJK` (string at 0x801211CC,
   compared with `strcmp`) is loaded, `profile_load` (0x800CCEFC) switches the CHEATS item on, sets
   ALL CARS, ALL TRACKS and ALL PARTS to 1 and sets byte 0x801148E4 to 1. The results flow reads
   0x801148E4: in game mode 2 (GHOST RACE) with a ghost pending, it calls
   `results_screen_mode_set(4)` instead of saving the ghost.

Cheat switches are not saved. They are not in the 0x810-byte profile, and the defaults init
`options_defaults_init` (0x800DE45C) zeroes them.

## The code matcher

`unl_cheat_code_step` (0x8038F648, front-end overlay) checks one code record per frame.

| What | Address |
|---|---|
| Code records | 0x803B3460, 22 records of 0xA4 bytes: `u8 len; u32 hold[20] @+4; u32 press[20] @+0x54`. Records 0-20 are the cheats, 21 the CHEATS-menu code (0x803B41D4). |
| Current record | 0x803B4278 (0 = none) |
| Step index | 0x803B4280 |
| Deadline | f32 0x803B427C |
| Clock | f32 0x8002EB90 (seconds) |

Step i passes on the frame where every button of `hold[i]` is held, every button of `press[i]` is
newly pressed, and no other button is pressed or held. Any other new press resets the code to step 0,
and so does more than 1.0 s between steps.

## The CHEATS screen (state 0x08000000)

`fe_cheats_screen` (0x8039C910). All 21 items are listed from the start, but an item's value can only
be changed after its own code has been entered while it is highlighted.

- Revealed flags: s8 0x8011648C + i (i = 0..20). Index 21 (0x801164A1) is the main menu's CHEATS flag,
  so the 22 bytes form one array.
- Value mirror: s16 0x801164A4 + 2 i. The real switch is a game global (table below).
- D-Up / D-Down (repeat word) move the cursor, wrapping over 0..20, and arm that item's code record.
  Sounds 0x28 (up) and 0x27 (down).
- D-Left / D-Right change a revealed item: toggle, step 0..2 or 0..3, or step the fog colour 0..8.
- START or B leaves to the main menu (state 0x10); sound 0x2E for START, 0x26 for B. The abort flag
  0x80157244 leaves to state 4.

In the code column, "hold X Y" means keep X held and press Y. Steps are separated by commas.

| # | Item (values) | Code | Switch | Read by |
|---|---|---|---|---|
| 0 | CAR COLLISIONS (ON / OFF) | hold L Z, hold R Z, hold L Z, hold R Z | s8 0x8017A4D8 (0 = ON) | `phys_phase_a_tail` 0x800CED3C |
| 1 | CONE MINES (OFF / ON) | hold Z C-Down, hold L C-Left, hold R C-Up, hold Z C-Right | s8 0x8013FECC | `venue_ids_init_and_spawn` 0x800B338C, `mines_object_hit` 0x8010DCFC |
| 2 | CAR MINES (OFF / ON) | hold L+R Z, hold C-Down+C-Left Z, hold C-Up+C-Left Z, hold C-Up+C-Right Z | s8 0x8013FECD | `car_draw_cb` 0x80093B20, 0x800B338C, 0x8010DCFC |
| 3 | TRACK ORIENTATION (NORMAL / UPSIDE-DOWN) | hold L+R C-Right, hold L+R C-Left, hold L+R C-Up, hold L+R C-Down, hold L+R Z | mirror only, s16 0x801164AA | `race_prepare_step` 0x800FB2C8 |
| 4 | AUTO-ABORT (OFF / ON) | C-Left, C-Up, C-Right, C-Down, Z, L, R, Z, Z | s8 0x801403D0 | `race_car_reset_check` 0x800CF69C |
| 5 | SUPER SPEED (OFF / ON) | Z, hold L+R Z, C-Down, hold L+R C-Down, C-Up, C-Up, C-Up | s8 0x801427A1 | `init_road` 0x800CF374, `update_resurrecting_car` 0x800D000C, `positions` 0x800D0424, `initialize` 0x800D1004 |
| 6 | INVINCIBLE (OFF / ON) | C-Right, L, R, R, L, hold C-Down+C-Left Z | s8 0x80142B00 | `crash_detect` 0x800E0B20 |
| 7 | INVISIBLE CAR (OFF / ON) | C-Up, C-Down, C-Left, C-Right, L, R, Z | s8 0x80140418 | six object and car-render functions (0x8008D120, 0x8008D93C, 0x80091874, 0x800924F4, 0x800930A4, 0x80093B20) |
| 8 | INVISIBLE TRACK (OFF / ON) | C-Right, C-Right, hold L+R C-Left, C-Left, C-Left, hold L+R C-Right | s8 0x8014061A | `trk_scenery_cull` 0x8009EBC0 |
| 9 | BRAKES (ON / OFF) | C-Down, C-Down, hold L+R C-Up, C-Up, C-Up, hold L+R C-Down | s8 0x8013F2FC (0 = ON) | `car_pedal_input` 0x800E6460 |
| 10 | SUPER TIRES (OFF / ON) | Z, Z, Z, L, R, C-Up, C-Up, C-Left, C-Right, C-Down | s8 0x80142DB0, ON = 2 | 0x800BCBB8 (`== 2` picks the constant at 0x80123E1C), `forces1` 0x800E23A4 |
| 11 | MASS (NORMAL / HEAVY / MASSIVE) | hold R C-Down, hold L C-Up, hold R C-Left, hold L C-Right | s8 0x80143F1C (0..2, wraps) | `car_mass_scale_calc` 0x800D0B14 |
| 12 | SUICIDE MODE (OFF / ON / HUMANS) | hold R C-Right, hold R C-Up, hold R C-Left, hold R C-Down, hold L C-Down, hold L C-Left, hold L C-Up, hold L C-Right | s8 0x8017A634 (0..2) | `setFBCollisionForce` 0x800CE358, `car_object_collide` 0x800FD9F8 |
| 13 | BATTLE PAINT SHOP (OFF / ON) | Z, Z, Z, C-Down x3, C-Left x3, C-Right, C-Up, C-Left, C-Down | mirror only, s16 0x801164BE | car select (`fe_car_row_ok` 0x8039D494, `fe_car_frame` 0x8039EF08, `fe_car_screen` 0x803A1EAC) |
| 14 | ALL CARS (OFF / ON) | C-Left x3, C-Up x3, C-Right x3, C-Down x3, hold L+R+C-Up+C-Down+C-Left+C-Right Z | mirror only, s16 0x801164C0 | `unl_recompute` |
| 15 | ALL TRACKS (OFF / ON) | hold L+R+C-Up+C-Right Z, hold L+R+C-Down+C-Left Z, hold L+R+C-Up+C-Left Z, hold L+R+C-Down+C-Right Z | mirror only, s16 0x801164C2 | `unl_recompute` |
| 16 | ALL PARTS (OFF / ON) | hold L+R Z, C-Down, C-Up, C-Left, C-Right, hold L+R Z | mirror only, s16 0x801164C4 | `unl_recompute` |
| 17 | RESURRECT IN PLACE (OFF / ON) | hold Z C-Down, hold Z C-Right, hold Z C-Up, hold Z C-Left, hold Z R, hold Z L | s8 0x801407B0 | `race_respawn_place` 0x800D3B28 |
| 18 | FRAME SCALE (0..3) | C-Left, C-Left, hold L+R C-Right | s8 0x801613AB (0..3, wraps) | `car_matrix_frame_scale` 0x800E8CB8, `fe_car_model` 0x80390DCC, `fe_md_cheats_draw` 0x803A5358 |
| 19 | TIRE SCALING (OFF / ON) | hold Z+C-Down+C-Left R, hold Z+C-Up+C-Right L, Z, Z, Z | s8 0x801407D0 | `fe_car_row_ok` 0x8039D494, `fe_car_setup` 0x803A0FD8 |
| 20 | FOG COLOR (NORMAL, BLACK, RED, GREEN, BLUE, YELLOW, WHITE, ORANGE, PINK) | hold C-Up+C-Right L, hold C-Down+C-Left R, C-Right, C-Left, C-Right, C-Left | s8 0x801427A0: 0 = NORMAL, colour k (1..8) stored as k + 18 | `race_prepare_step` 0x800FB2C8 |

The labels come from the English string table. ALL CARS, ALL TRACKS and ALL PARTS take effect at the
next `unl_recompute`, not at once.

Quirk: the screen's set-up copies the fog byte into the mirror without removing the +18 offset, so the
FOG COLOR value reads 0 for any stored colour until the item is changed.

The OBSTACLE course is locked on a fresh profile; the usual way in without a million stunt points is
ALL TRACKS (item 15).

## Circuit codes

Circuits also have a password system (strings CIRCUIT CODE, WRITE IT DOWN!, ENTER CODE). A circuit
session is packed into a bit stream:

- `code_bits_begin` (0x800F42C8): a stream of `a` data bits plus a `b`-bit checksum field, byte count
  `(a + b + 7) / 8`, at most 32 bytes, buffer 0x8012E618. On first use it builds the inverse of the
  32-symbol permutation at `*0x80116FE4` into 0x80116FE8.
- `code_bits_write` 0x800DC1AC / `code_bits_read` 0x800DC57C: up to 32 bits, least significant bit
  first, cursor 0x801170F4.
- `code_bits_checksum` 0x800DC120: for every set bit, `1 << (i & 7)` shifted right by the width until
  it is below `1 << width`, summed.
- `circuit_code_build` (0x800DC628): an 86-bit stream with a 14-bit checksum: session bytes +8 (3 bits), +5 (1 bit),
  +9 (5 bits), word +12 (20 bits), byte +7 (3 bits), then the 9-bit score of each of the six ranking
  entries at 0x80154450.
- `circuit_code_pack` (0x800F45F8) records a circuit race result into the session and levels it up.

The circuit select screen reads codes with `fe_cir_code_input` (0x8039B214). The screen itself is in
`front-end-screens.md`; circuit race rules are in `race-rules.md`.

## Hidden main-menu entries

The main menu (state 0x10) has ten items, strings 167 to 176 of the string table, plus JUST PLAY (177):

| # | Item | Shipped game | What A does (when forced on) |
|---|---|---|---|
| 0 | PLAYERS | shown | state 0x20 |
| 1 | RECORDS | shown | state 0x2000 |
| 2 | OPTIONS | shown | state 0x200 |
| 3 | AUDIO | shown | state 0x800 |
| 4 | VIDEO | shown | state 0x1000 |
| 5 | WEB SITE | hidden | empty jump-table case 0x803909B8: the menu tears itself down and rebuilds, still in state 0x10 |
| 6 | CHEATS | hidden until the code above | state 0x08000000 |
| 7 | DEBUG | hidden, and needs L held | state 0x10000000, which has no handler: black screen, input ignored, soft-lock |
| 8 | PATH EDITOR | hidden | empty case, same as WEB SITE |
| 9 | EXIT GAME | hidden (drawn below the screen if forced on) | sound command 1 (stop music), sound command 7 (stop all voices), then `exit_game_hook` 0x800EE7AC, which is an empty `jr ra`. The menu rebuilds. |

How the items are gated:

- The enable table is overlay data at 0x803B65E4, inflated from ROM 0xB5C534: `01 01 01 01 01 00 00
  00 00 00`. No code writes it and it is reloaded from ROM whenever the front-end overlay loads, so
  items 5, 7, 8 and 9 cannot appear without patching memory.
- `fe_menu_row_enabled` (0x8038F744) reads the table. Item 6 follows its unlock byte 0x801164A1 instead.
  Item 7 also needs game button 0x100 (L) in the held word 0x80156944.
- Activation sets 0x803B6A70 = 1, frees the ten item objects and jumps through the table 0x803B9404.
  Afterwards 0x803B65DC = 0, so the next frame re-runs the menu set-up `fe_menu_enter` (0x8038FFD8).

State 0x10000000 is dead: the dispatcher `fe_screen_dispatch` (0x800FD238) has no branch for it, the
state-change function `playgame_state_change` (0x800CA3B4) has no enter action for it, no read of the
state word 0x801174B4 tests bit 28, and the only place that produces it is the DEBUG case
(`lui $a0, 0x1000` at 0x80390984).

These entries are dropped items of a menu shared with other builds of the game. There is no debug menu,
path editor or web browser in the N64 ROM. EXIT GAME's empty function looks like a stubbed "quit to OS".

The two sound commands of EXIT GAME are posted by 0x800C87F4 (opcode 1) and 0x800C878C (opcode 7): each
takes the command lock 0x80142728, allocates a command block and posts it to the sound-command thread
(see `audio-musyx.md`).

### Path editor traces

- The AI path code draws the error "Corrupt Maxpath Data" (string 0x80120E50) at (0x50, 0xA0) when its
  path-distance check fails (code near 0x800E4F54).
- While a track is loaded, RAM 0x80151FE0 holds the source path of the checkpoint / route file, for
  example `Art/Track1/Paths/track1cp.txt`. The path arrives inside a compressed track resource.

These are the files a PC-side path editor would write; the N64 build only reads their compiled form.

## The build stamp

Hold exactly C-Up + C-Down + C-Left + C-Right on controller 1 on the MIDWAY legal screen at boot. The
game draws `Built 07-17-00 02:26:18`.

- Draw callback `fe_startup_text` (0x803A6A28), MIDWAY screen element 0x803B4280.
- Condition: `*(u32 *)0x80156978 == 0x3C000` (the four C buttons in the game-side current word).
- Format string `"Built %s %s"` at 0x803B87E8; the date and time strings are at ROM 0x2F060 / 0x2F06C,
  loaded to 0x8002E460 / 0x8002E46C.
- The same callback draws an extra line when the Expansion Pak is present.

## Not known

- The exact effect of each cheat inside the functions that read it (only SUPER TIRES' `== 2` test was
  read).
- The physics table for frame parts; the engine / tire field mapping (+0xC / +0xD) rests on table row
  counts.
- Which coin colour each byte of a coin word counts.

## Addition of the apps: "unlock all"

This is not part of the original game. The apps of this project have an option, `RUSH_UNLOCK_ALL`, that
unlocks everything for the current session without touching the save. In this (online) version it is on by
default in the web app and the Mac app, and opt-in on Windows (`RUSH_UNLOCK_ALL=1`). Off switches:
`RUSH_UNLOCK_ALL=0`; on the Mac also the user default `UnlockAll` = NO; on the web `?RUSH_UNLOCK_ALL=0`
(the page writes `/unlock/off`) or a build made with `WEB_UNLOCK_ALL=0 web/build.sh`.

It uses the game's own mechanism, the same one the developer-name backdoor uses: it sets ALL CARS
(s16 0x801164C0), ALL TRACKS (0x801164C2) and ALL PARTS (0x801164C4) to 1. It does not set the CHEATS
menu byte 0x801164A1 or 0x801148E4, so ghost saving behaves as normal.

- Once per game frame, between frames: if any of the three switches is not 1, all three are set and a
  recompute is owed. Entering the main menu (state 0x10) also owes one.
- An owed recompute runs the game's own `unl_recompute` only in a front-end menu state and only when
  every active player's profile handle chain points into RAM.
- Result: every track, arena, stunt arena and OBSTACLE, all 13 cars, all 4 circuits, every car part
  except the two BATTLE transmissions. The CONGRATULATIONS screen does not appear for these, because
  the arrays are already full before the race.
- The apps' option also reveals the CHEATS menu (main-menu row 6, s8 0x801164A1) and every item of the
  CHEATS screen (s8 0x8011648C + i), as their button codes would. Every cheat stays off until it is switched
  on there. The headless runner's `--unlock-all` does not reveal them, so its scripted sessions see the main
  menu they always saw.
- The developer quick start (`RUSH_VENUE`) takes no CHEATS step with the option on, and walks the car
  list in its ALL CARS order.
- Nothing reaches the Controller Pak: the switches and arrays are not part of the profile. Turning the
  option off brings back the real progress. Each car's stored set-up keeps the parts chosen, as with
  the original CHEATS screen.
- Online: a match (and a leaderboard run) starts the race directly (`gcb_match_config_from_online`), with
  any of the 13 cars and any track, circuit, battle arena or stunt arena the room names; its Wasm instance
  never sets the option, so no unlock state differs between peers. The option opens the choices on the
  page: the ONLINE screens' CHANGE CAR runs the game's own car select, which lists all 13 cars with it on.
- Not unlocks, so unchanged: mirror and backward (track options, always offered), the paint jobs (each
  car's paints are always offered; in BATTLE the cars wear team colours unless the BATTLE PAINT SHOP cheat
  is on, which the revealed CHEATS menu now offers), and the BATTLE transmissions (the game forces them
  off even with ALL PARTS).

The code is `Rush2049-Mac/Sources/GameCoreBridge/gcb_unlock_all.h`, shared by both apps.
