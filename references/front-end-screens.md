# Front-end screens and the game-state machine

This file describes how Rush 2049's menus work: the bitmask game-state machine and its dispatcher, the
front-end code overlay, the input words and text system the menus use, and each screen from power-on
to the race and back (title, main menu, players, mode, circuit, track and car select, options, audio,
video, records, pause, results, high-score entry). The last section covers the ONLINE screens, which
are an addition of this project's apps built on the game's menu machinery and not part of the original
game.

Code: `game/frontend/` (screen handlers, draw callbacks, text system), `game/boot/boot_menu.c`,
`boot_mode.c`, `boot_players.c` and `boot_frontend.c` (main menu, SELECT MODE, players screen, title
screens), `game/modes/` (state change), `game/hud/` (the blit system the screens draw with, see
`hud-and-minimap.md`). The CHEATS screen and the hidden main-menu rows are in `unlocks-and-cheats.md`;
the Controller Pak manager screen in `controller-pak-and-saves.md`.

## The front-end overlay

Most menu code is not in the main code segment. It lives in a separately loaded code overlay, called
image A:

- Chunk header with magic `FEDCBA98` at 0x8038A3E0, size 0x30F80; the code starts at 0x8038A400. It is
  inflated from ROM 0xB5C534 (194,128 bytes); the ROM pointer is at 0x8002B020.
- It is resident only while the menus are up. During a race the area holds the battle overlay (image B,
  which shares the addresses) or the heap's unload fill pattern 0x7FFF0BAD.
- Overlay data is reloaded with the code, so tables in it (for example the main-menu row enable table)
  return to their ROM values every time it loads.

Screens of the main image (OPTIONS, AUDIO, VIDEO, the results screens, pause) are always resident.

## The game-state machine

| Word | Meaning |
|---|---|
| 0x801174B4 | current game state, one bit set |
| 0x801174B8 | next game state. `set_next_game_state` (0x800B5570) is a single store to it. |
| 0x801174BC | state-entry latch. A handler that sees latch == current sets it to 1; any other value means the state was just entered from another one. The title stores 0x10 here so that state 4 forwards to the main menu. |
| 0x80157244 | link / abort flag: most screens leave to state 4 when it is set |
| 0x8002EB70 | s16 count of RSP tasks in flight; the state change spins until it is 0 |

The main thread runs `while (1) game_loop();`. `game_loop` (0x800FD464):

1. runs the state change `playgame_state_change` (0x800CA3B4): next becomes current, plus the enter
   actions of the new state;
2. if `state & 0x7C03FFFE`, calls the dispatcher `fe_screen_dispatch` (0x800FD238);
3. if `state & 0x03FC0000` (race states), calls `race_state_update` (0x800FBF88);
4. renders: `controller_missing_ticker` 0x800FBC30, `UpdateActiveObjects` 0x800F733C,
   `PhysicsObjectList_Update` 0x800B0868, `view_records_update` 0x800B811C and the UI driver
   `ui_frame_draw` 0x800A04C4;
5. returns 1 only when state == next afterwards. If a handler requested a new state, it returns 0
   without rendering and the loop calls it again at once, with no video frame in between.

Two states therefore never reach a rendered frame: 0x40000 (its handler always sets next = 0x80000)
and 4 when entered from `race_teardown` (0x800D5A04), which ends the attract demo race: it sets
next = 4, runs the state change and calls the state-4 handler directly, so the visible sequence is
0x8 -> 0x10.

The dispatcher calls one handler per state:

| State | Handler | ROM | Screen |
|---|---|---|---|
| 0x2 | `fe_startup_screen` | 0x8039A2A0 | start-up (MIDWAY legal screen) |
| 0x40000000 | `fe_pak_check_screen` | 0x8038A400 | title |
| 0x4 | `fe_after_title` | 0x8038F454 | screen after the title, forwards to the main menu |
| 0x8 | `attract_state_run` | 0x800FD024 | attract / demo |
| 0x10 | 0x80097694 / 0x800965BC, then `fe_main_menu` | 0x80390418 | MAIN MENU |
| 0x20 | `fe_players_screen` | 0x8039842C | PLAYERS ("PLAYER 1") |
| 0x40 | `fe_mode_screen` | 0x80399D10 | SELECT MODE |
| 0x4000 | `fe_cir_screen` | 0x8039C140 | CIRCUIT select |
| 0x80 | `fe_track_screen` | 0x8038E5DC | SELECT TRACK |
| 0x100 | `fe_car_screen` | 0x803A1EAC | car select |
| 0x2000 | `fe_rec_screen` | 0x80394058 | RECORDS and TOTALS |
| 0x200 | `options_menu_input` | 0x800DB1E0 | OPTIONS |
| 0x400 | `fe_mainui_frame` | 0x800D91A0 | name-entry / control board |
| 0x800 | `audio_options_input` | 0x800D7634 | AUDIO |
| 0x1000 | `video_options_screen` | 0x800B8C14 | VIDEO |
| 0x04000000 | `fe_pak_screen` | 0x803990D0 | Controller Pak manager |
| 0x08000000 | `fe_cheats_screen` | 0x8039C910 | CHEATS |

State 0x10000000 is produced only by the hidden DEBUG row and has no handler. Race states: 0x40000
race load, 0x80000, 0x200000 first race frame, 0x400000 racing; 0x800000 and 0x02000000 follow after
a race. See `race-rules.md`.

A plain run from power-on with A presses goes 0x1 -> 0x2 -> 0x4 -> 0x8 (title, about video frame 242),
START -> 0x10, then A at each screen: 0x20 -> 0x40 -> 0x80 -> 0x100 -> 0x40000 (not rendered) ->
0x80000 -> 0x200000 -> 0x400000.

## Shared menu globals

| Address | Meaning |
|---|---|
| 0x8014A108 | s16 number of human players (also the row index into per-player-count tables) |
| 0x8014A110 | game mode: 0 SINGLE RACE, 1 PRACTICE, 2 GHOST RACE, 3 CIRCUIT, 4 STUNT, 5 OBSTACLE, 6 BATTLE |
| 0x8014978C | s8 venue (track index 0-18) |
| 0x8014A118 + 0x4C i | player record i: +1 port (5 = none), +4 edge word, +8 current word, +0xC repeat word, +0x48 the player's car / profile object |
| 0x80146108 | option bytes (41), defaults from `option_default_get` |
| 0x80140BDC | language (1-based) |
| 0x80156994 | s8 Expansion Pak present |

Input words, all ports OR-ed together unless noted:

| Word | Contents |
|---|---|
| 0x8015694C | edge (newly pressed) |
| 0x80156944 | held |
| 0x80149784 | auto-repeat, used for the D-pad directions in lists |
| 0x8014A118 + 0x4C i + 4 | one player's edge word (players screen and car select read this) |

Bits: START 0x1, A 0x2, B 0x4, Z 0x80, L 0x100, R 0x200, D-Up 0x400, D-Down 0x800, D-Left 0x1000,
D-Right 0x2000, C-Up 0x4000, C-Down 0x8000, C-Left 0x10000, C-Right 0x20000. Most screens accept A or
START (`& 3`) to confirm and B to go back.

Menu sounds are played through three main-image helpers: 0x800B5FC4 (A / B / START; it plays sounds
0x25, 0x26 or 0x2E), 0x800B5F4C (up / down) and 0x800B5F88 (left / right). In the code they carry the
names `menu_input_sound_play`, `menu_input_sound_updown` and `menu_input_sound_leftright`. Lists elsewhere play sounds
0x28 (up) and 0x27 (down) with `snd_play` directly.

## Strings and menu definitions

The UI context is at 0x8017A4E0:

| Offset | Contents |
|---|---|
| +0x04 | pointer to screen strings: +0x9C the main-menu title (START GAME), +0xA0 the current screen title, +0xC8 / +0xCC / +0xD0 / +0xD4 page titles, +0xFC results title, +0x328 / +0x32C MPH / KPH, +0x338 lap text, +0x2A8 / +0x2AC pak status, +0x360 pause confirm heading, +0x388 no-pak text |
| +0x0C | menu-definition table (0x8019D8BC) |
| +0x10 | string pointer table 0x8019D934 (374 strings) |

Some string indices: 13 TRACK, 15 LAPS, 147 / 148 OFF / ON, 167-177 the main-menu rows, 184-190 the
seven modes, 196-198 YES / NO dialog, 200-202 REPAIR / RETRY, 262 SPLIT, 263 TURNS, 264 + type the
trick names, 271 + id the stunt bonus messages, 300 NEXT RACE, 301 RACE RESULTS, 304-307 BEGINNER ..
EXTREME, 350-355 1ST .. 6TH, 371-373 NORMAL / ADVANCED / EXTREME.

The definition table holds the first string index of each menu as a u16 at a fixed offset:

| Offset | Strings | Menu | Draw functions that read it |
|---|---|---|---|
| +0x04 .. +0x18 | 34-155 | car part sub-screens (RIM, COLOR, ...) | `fe_cd_names` 0x803A44FC |
| +0x28 | 167-177 | MAIN MENU and PLAYERS (JUST PLAY ...) | `fe_menu_draw_3d` 0x803ADDA8 |
| +0x2C | 184-191 | SELECT MODE | `fe_md_mode_draw` 0x803A6B50 |
| +0x30 | 196-198 | YES / NO dialog | `fe_cir_draw`, `fe_pak_draw_delete`, `fe_md_9088`, `fe_records_list` |
| +0x34 | 200-202 | REPAIR / RETRY | |
| +0x38 | 205-220 | race statistics | `fe_records_totals` 0x803AD0D4 |
| +0x3C | 224-232 | records (best ...) | `fe_records_stats` 0x803ACA94 |
| +0x40 | 239-248 | circuit records | `fe_records_p8` 0x803AC54C |
| +0x44 | 256-260 | car statistics | `fe_records_p12` 0x803AAF0C |
| +0x48 | 262-264 | stunt list | `fe_td_text` 0x803AECE4 |
| +0x58 | 304-308 | difficulty (BEGINNER ...) | `fe_cir_draw`, `fe_records_p10`, `fe_records_page` |
| +0x64 | 330-333 | totals | `fe_records_list` 0x803AA3D8 |
| +0x68 | 335-348 | RACE STATS | `fe_records_page` 0x803AD57C |
| +0x6C | 350-356 | results (1ST ...) | `fe_cir_standing_text`, `fe_cir_draw` |
| +0x70 | 362-371 | PAUSED | |

Car names come from the pointer table 0x80110D70, indexed in car-select order.

## UI driver and text system

`ui_frame_draw` (0x800A04C4) resets the UI state, builds the UI display list (cursor 0x801497C8),
switches on the UI mode 0x80146618 and walks the UI element list (0x80140BF0, count 0x801613AC),
calling each active element's draw callback with its argument. Screen draw callbacks are such
elements; they return 1.

Text routines (main image):

| Function | ROM |
|---|---|
| `text_font_set` (font in s2) | 0x800B4200 |
| `font_size_set` | 0x800B42F0 |
| `text_color_set` | 0x800B74A0 |
| `set_text_rgba` | 0x800B7360 |
| `text_draw` (x, y, string) | 0x800B71D4 |
| `text_width` | 0x800B3FA4 |
| `text_line_height` | 0x800B3F50 |
| `text_depth_set` | 0x800B65B4 |
| `text_shadow_set` | 0x800BEA3C |
| `text_sprintf` (calls `vsprintf` 0x80002CD0) | 0x800B4360 |
| `screen_fade_set` | 0x800ED66C |
| `title_pos_calc` (3D anchor to screen) | 0x800A6244 |

- Fonts 1-9 are digit-only, 12 is the small letter font, 0, 10, 11 and 13 the larger ones. Titles use
  13, menu rows 10 or 11, tables 12.
- Palette colours: 1 white, 3 grey, 5 red, 0xA subtitle, 11 green, 0xE yellow digit, 14 yellow, 0x16
  the animated highlight of the selected item. Unselected main-menu rows use RGBA E0E0E0FF.
- Shadow / underline colours are the words 0x801146BC (0xE0E000FF) and 0x801146C0 (black); screens copy
  them to 0x80118E28 / 0x80118E2C.
- Justification words 0x80118E20 / 0x80118E24 (1 = centred).
- Text is drawn under the font lock, message queue 0x801461D0.

`title_pos_calc` takes five arguments (the last a stack pointer to an s16[2] output) and projects a 3D
anchor through the graphics state 0x80150B70 (3 x 3 matrix at +0x00..+0x20, camera position at
+0x24..+0x2C):

```
v = node - camera;  w = max((M * v).z, 2.5)
x = (v.x / w) * scr[+0x1C] * scr[+0x24] + scr[+0x2C]
y = scr[+0x30] - (v.y / w) * scr[+0x20] * scr[+0x28]
```

with screen records at 0x8017A510 + index * 0x48 (constants 320, 220, 160, 110), clamped to s16 against
the f32 limits 0x80123BD4 / 0x80123BD8. Menu text coordinates are those of a 320 x 220 frame; a draw
position is the top-left of the first glyph.

## Power-on screens

- **Start-up (0x2):** `fe_startup_screen`; the MIDWAY legal text is drawn by `fe_startup_text`
  (0x803A6A28), which also shows the build stamp (see `unlocks-and-cheats.md`).
- **Title (0x40000000):** `fe_pak_check_screen` with its "press start" text callback `fe_pak_check_text`
  (0x803AF744).
- **After the title (0x4):** `fe_after_title` with its box callback `fe_after_title_text` (0x803AE51C).
  With no input the game goes on to the attract mode by itself; song 6 starts here.
- **Attract (0x8):** `attract_state_run` (0x800FD024) is the demo / attract-exit handler: an init counter
  that wraps at 6 and 5, exit on a button press or a deadline (`viScheduleTick` with 30.0).
  `attract_demo_race` (0x800FCDF8) runs the demo race; `attract_slots_setup` (0x800EC190) sets six cars
  (count 0x801543CA = 6, slot records 0x80153E88, flags 0xB0) and advances the demo track number
  0x801163F4, wrapping at 6. `attract_text_draw` (0x8010A53C) draws the overlay text.

## MAIN MENU (0x10)

Handler `fe_main_menu` (0x80390418), draw callback `fe_menu_screen` (0x803AE1C0, element argument
0x80146290) which calls `fe_menu_draw_3d` (0x803ADDA8).

Input (edge word 0x8015694C):

- START selects PLAYERS and activates it; A activates the selected row; B goes back (state 4).
- D-Left / D-Right on PLAYERS lower / raise the player count, capped by the leading run of connected
  controllers.
- D-Up / D-Down move the selection, skipping disabled rows, wrapping at 10.
- At the end of every frame, while the CHEATS row is still hidden, the handler runs the button-code
  matcher for the CHEATS code.

Rows and their next states: PLAYERS 0x20, RECORDS 0x2000, OPTIONS 0x200, AUDIO 0x800, VIDEO 0x1000;
the hidden rows are described in `unlocks-and-cheats.md`. Activation sets 0x803B6A70, frees the ten row
objects and jumps through the table 0x803B9404; afterwards 0x803B65DC = 0 so the next frame re-runs the
set-up `fe_menu_enter` (0x8038FFD8). `fe_menu_update` (0x8038F79C) animates the rows each frame.

Data: ten 0x3C-byte row records at 0x803B6610 (+0 string id into the table 0x803B65F0, +4 object
handle, +8 f32 highlight eased to the selected or unselected level, +0xC a 0x24-byte transform, +0x30
x y z); set-up flag 0x803B6A48 (no drawing while 0); snap flag 0x803B6A4C; scale 0x803B6A50, row
spacing 0x803B6A54, origin 0x803B6A58..64; selected row 0x803B6A68; marker follow speeds 0x803BAC1C /
0x803BAC60.

Drawing (`fe_menu_draw_3d`):

1. Title: projected from the node 0x803B68D4, font 13, colour 1, string `*(*(0x8017A4E4) + 0x9C)`,
   centred.
2. Font 10. For each of the ten rows that is enabled: highlight timer from the row record; rows whose
   timer is below the fade constant are skipped; underline in the shadow colours; colour 0x16 when the
   timer is at least pi/2 (1.5708), else RGBA E0E0E0FF; position = projected row anchor with x - 35;
   left-aligned text.
3. On the PLAYERS row, a sub-selector projected from node 0x803B6898 with x - 18: four boxes with the
   digits 1 to 4 (drawn with `sprintf("%d")`, centred), x step 16; the current player count in colour
   0x16, the others 0.

Row y positions in the 320 x 240 frame are 56, 78, 99, 120 and 142.

## PLAYERS (0x20)

`fe_players_screen` (0x8039842C) runs a sub-state per player (s8 0x803BACE0[p], jump table 0x803B94EC,
7 cases). Its parts:

| Function | ROM | Role |
|---|---|---|
| `fe_players_pads` | 0x80394834 | pad status per frame |
| `fe_players_rows` | 0x80394564 | the rows |
| `fe_players_enter` | 0x80394B00 | sub-state switch |
| `fe_players_choose` | 0x80396FA0 | sub-state 0: choose a profile |
| `fe_players_name` | 0x803968C0 | sub-state 3: name entry (also the CONTROLLER PAK row and CREATE PLAYER) |
| `fe_players_car` | 0x80395E8C | sub-state 4: profile / car choice |
| `fe_players_entry` | 0x80397AD8 | a player's 3D entry |
| `fe_players_setup` | 0x80397FFC | set-up (flag 0x803B5ED0) |
| `fe_players_leave` | 0x803949CC | leaving the screen |

Confirm request 0x803B5ED4: 1 = all players ready, go to SELECT MODE; 2 = back. Per-player locked flag
0x8015418C; default car-object slot per player 0x80146150; car-object list head 0x8012E6E0.

Drawing: `fe_players_draw` (0x80394DD8) and the panels callback `fe_md_players_draw` (0x803A9EEC) with
`fe_md_panel` 0x803A7B58, `fe_md_wait` 0x803A87D4, `fe_md_name` 0x803A8B74 and `fe_md_9088`
0x803A9088 (car / ghost panel). The name-entry board is `fe_mainui_frame` (0x800D91A0; board
`fe_mainui_board` 0x800D816C, set-up `fe_mainui_setup` 0x800D8C58): a cursor over the letter grid and
the player's control configuration. Creating a player writes a new profile note to the Controller Pak.

## SELECT MODE (0x40)

`fe_mode_screen` (0x80399D10), set-up `fe_mode_setup` (0x803998C0, flag 0x803B4678), per-frame
animation `fe_mode_animate` (0x803993EC), draw `fe_md_mode_draw` (0x803A6B50, element argument
0x801463D0).

- Modes: SINGLE RACE, PRACTICE, GHOST RACE, CIRCUIT, STUNT, OBSTACLE, BATTLE (strings 184-190).
- Enable table: s8 0x803B4679[players * 7 + mode], read by `fe_mode_enabled` (0x80399394). The player
  count is read with `lh -0x5EF8($t6)` with $t6 = 0x80150000, which is 0x8014A108. With one player
  BATTLE is disabled; OBSTACLE is disabled until the course is unlocked.
- Selection 0x803B469C. D-Up moves to selection - 1 (wrapping to 6), D-Down to + 1 (wrapping to 0),
  each followed by a loop that skips disabled modes.
- Confirm 0x803B46A0: 1 for A, 2 for B. On A the jump table 0x803B9560 stores the mode (= selection)
  into 0x8014A110 and requests 0x80, except CIRCUIT, which requests 0x4000. B requests 0x20.
- Draw: 7 rows, the selected one in colour 0x16, the others 1; fade-in records at 0x803B42F4 (64 bytes
  per row, f32 timer at +8; thirteen records, 0-6 the modes, the rest fixed scenery); the 3D flying
  title is placed with `title_pos_calc`.

## CIRCUIT select (0x4000)

`fe_cir_screen` (0x8039C140), with `fe_cir_setup` (0x8039BE48), `fe_cir_models` (0x8039A4D4),
`fe_cir_layout` (0x8039BB80) and `fe_cir_build` (0x8039B560) creating 12 model records (0x803B30C0,
0x40 bytes each); `fe_cir_row_ok` (0x8039A448) tells whether a circuit is offered; `fe_cir_leave`
(0x8039B00C); circuit codes with `fe_cir_code_input` (0x8039B214).

`fe_cir_draw` (0x803A5948) draws nothing until the models are built (0x803B33C0 == 1). Then the title
and one of: the name-entry keyboard (s8 0x803B3414), the YES / NO box (s8 0x803B3418), or the four
circuit rows (highlight and alpha, race count, circuit kind) plus one message: circuit complete,
points needed, kind information pages, or none. The message box is sized from the line widths.
`fe_cir_standings` (0x803A5658) draws the circuit standings. Placing in a circuit opens the next one
(`unl_circuit_progress`, see `unlocks-and-cheats.md`).

## SELECT TRACK (0x80)

`fe_track_screen` (0x8038E5DC) runs once per frame. It reads the edge, held and repeat words, moves the
track and venue cursors over the offered rows, applies the choice to the option bytes and the game
mode, and confirms or backs out:

- A -> car select (0x100), after `fe_track_leave` (0x8038B940). On confirm it writes the profile
  through `profile_track_set` (by the game-mode jump table 0x803B93A8) and calls `profile_option_set`
  20 times per player.
- B -> SELECT MODE (0x40), or CIRCUIT (0x4000) when the mode is 3.
- The link flag 0x80157244 leaves to state 4.

Set-up `fe_track_setup` (0x8038DFEC): tests which venues and rows are offered (`fe_track_venue_ok`
0x8038B834, `fe_track_row_ok` 0x8038ACB0), creates the screen objects (`fe_track_screen_objects`
0x8038C93C) and the venue models (`fe_track_venue_models` 0x8038CD14), and sets the screen words,
cursors and sounds from the race options and the player count.

Per frame: `fe_track_frame` (0x8038C5EC), `fe_track_rows` (0x8038BBB4), `fe_track_light` (0x8038A634),
and the venue model's load / animate / draw (`fe_track_venue_load` 0x8038AEB0, `fe_track_venue_anim`
0x8038B3EC, `fe_track_venue_draw` 0x8038A820). Screen words from 0x803B7718, camera 0x803B9A90, frame
time 0x8002EB94.

Draw callbacks: `fe_td_venue_box` (0x803AE63C), `fe_td_arrow` (0x803AE940) and `fe_td_text`
(0x803AECE4, element argument 0x80146690), which draws the row texts such as LAPS 3.

Quirk: `fe_track_venue_draw` builds a row colour in a stack word of which it writes only bytes 0..2.
The alpha byte is whatever was left in that stack slot, which is the value the up / down sound call
saved there (on the set-up frame, a zero spilled by the set-up's last call).

## Car select (0x100)

`fe_car_screen` (0x803A1EAC). On the first frame (flag 0x803B28A8 clear) it runs `fe_car_setup`
(0x803A0FD8), which requests the screen's resources (0x3E, then 0x50 and 0x3D in attract mode,
otherwise a venue-dependent set), builds each player's records, option lists, models and UI boxes, and
sets the cursors and defaults from the player count and the language.

Each frame it reads each player's own edge word (player record +4), moves that player's cursor over
the rows of the option list (car, colour, transmission, engine, tires, frame and so on; row kinds
0..18), changes the row's value with D-Left / D-Right, and handles confirm and back. A confirm marks the
player ready (0x803BA028[p]); when every player is ready and the counter 0x803BA030 has reached 10, the
next state is 0x40000 (race load).

| Function | ROM | Role |
|---|---|---|
| `fe_car_frame` | 0x8039EF08 | per-frame update |
| `fe_car_leave` | 0x8039D05C | leave path |
| `fe_car_model` | 0x80390DCC | the car's 3D model (reads the FRAME SCALE cheat) |
| `fe_car_wheels` | 0x80390A28 | wheels |
| `fe_car_snd_alloc` / `fe_car_snd_release` | 0x80390BC0 / 0x80390D2C | screen sounds; the release waits for a resident resource |
| `fe_car_stats` | 0x8039E444 | stat values |
| `fe_car_tint` | 0x8039ED20 | colour tint |
| `fe_car_ghosts` | 0x803A0498 | ghost slots and ghost-list compaction |
| `fe_car_rows_setup`, `fe_car_rows_build`, `fe_car_rows_update`, `fe_car_row_ok` | 0x8039FF04, 0x8039E3BC, 0x8039D6A4, 0x8039D494 | option rows (BATTLE PAINT SHOP and TIRE SCALING cheats are read here) |
| `fe_car_ghost_next`, `fe_car_stat_factors`, `fe_car_slots_reset`, `fe_car_models_reset` | 0x8039E200, 0x8039D300, 0x8039156C, 0x80391470 | helpers |

Draw callbacks: `fe_cd_bars` (0x803A3DA4, stat bars), `fe_cd_colour` (0x803A3A6C, bar colour),
`fe_cd_cells` (0x803A4134, list cells), `fe_cd_labels` (0x803A4340, one-player labels) and
`fe_cd_names` (0x803A44FC, names, stat rows, ghost list and the waiting text).

The car-select statics were compiled with cross-function register allocation: several take the player
in t4, fp or s1 / s2, or in the caller's stack word.

## OPTIONS (0x200)

The OPTIONS screen is in the main image and is built from 3D "pill" objects plus a text layer.

- `options_menu_setup` (0x800DABDC) creates the models, blits and 14 row records; `options_menu_leave`
  (0x800DA0BC) tears them down.
- `options_menu_input` (0x800DB1E0): pressed / held masks from the attract-mode words in demo states,
  otherwise the current player's pad. Cursor 0x80116D9C over 14 rows, skipping rows whose enable byte
  (0x80116D14) is 0; scroll offset 0x80149DA2, window rows 0x80149B84. Left / right: row 0 cycles the
  language (0x8013FEC8, 0..5) and applies it; other rows flip a byte of the option table 0x80146108. On
  exit: `options_menu_leave`, then `pause_panel_setup(1)`.
- `options_menu_anim` (0x800DA2C0): the selected row's pill flips from angle 0 to pi at 4 pi per second;
  past pi/2 its texture switches from BUTTON to BUTTON_SELECT (texture names at 0x80121058 / 0x80121048),
  and the row text is hidden mid-flip (angles 0.698 to 2.444). Scrolling uses a speed limiter
  (`|delta| * 60 / 10`, clamped at 540) and fades rows by alpha in the bands y 100..140 and
  -120..-160.
- `options_screen_draw` (0x8010AEAC): font 13, the title and the visible rows through `options_row_draw`
  (0x8010A7A4: label at x - 105, value at x + 40; selected row colour 0x16), the CONTROLLER n REMOVED
  warning and the fade. In list mode (0x80116D0C == 1) it draws only the HUD option list
  (`options_hud_list_draw` 0x8010A8D0: PLAYER ARROWS, LAP TIMES, TRACK MAP, RADAR and so on).
- `options_title_box_place` (0x800DA174) places the title box (0x80116DA4), centred at x 152, y 6: the
  "CONTROLLER %d" string with the player number when 0x80116DA8 is set, otherwise string +0xC8.

Pill pieces (model-name table 0x801164E8): BUTTON_S3G1 label pill, BUTTON_S1G1 value pill, BUTTON_S2G1
title pill, CURSORG1, AB_BUTTONG1 (A / B badge) and ARROW_FGG1. Geometry: title (0, 115, 200); label
pill (-90, y, 300); value pill (150, y * 31 / 30, 310); B badge (-75.1, 55.2, 100). The cursor spins at
2 pi per second (Z turn then X tilt of pi/2), scale 0.4, depth 225. Objects are created with
`res_record_find_by_name` 0x80092E2C (model by name) and `scene_node_create` 0x8008E26C (flags 0x42000 for
pills), shown and hidden with `scene_node_show` / `scene_node_hide`.

`options_defaults_init` (0x800DE45C) resets the four player records (port 5, inactive), the control
mapping and the 41 option bytes, and switches the cheats off.

### The UI models (resource 54) and the remaster pack

Resource 54 (`fe_menu_art`) holds 16 models, one level each, all unlit (vertex colours white; combiner TEXEL0 x SHADE): AB_BUTTONG1
(the A / B ball: a dome 218 units in radius and 45 high, 15 sides, 75 triangles), ARROW_FGG1 / ARROW_BGG1 (flat quads),
BUTTONG1 and BUTTON_S0G1..S8G1 (the pills, half widths 1279..3839: a stadium plate, rim of radius 272 at y -80..50 standing
above an inner face of radius 210 at y -64..35 on both sides, ends of 8 straight sides from 0 to 81 degrees, 156 triangles),
CURSORG1 (the coin: faces at y 87 / -35 out to radius 243, chamfered to a rim of radius 320, 18 sides, 140 triangles) and BAR_*.
None binds a texture: the screen sets it on the node (A1, B1, BUTTON, BUTTON_SELECT, BUTTON_TITLE, CURSOR, CURSOR_B,
ARROW_LRG_LR_FG). Every one maps its texture as a plane: s, t are linear in x and z (largest error 0.09 texel); the pills' s is
a function of |x| (the left half, mirrored), stretched in the middle of the wider pills. With the node's -pi/2 tilt the picture
shows the texture's rows bottom up (A1 and B1 are stored upside down for that); a selected pill after its half turn shows its
back, rows top down. The title pill's stud at each end is in the pack's 2x BUTTON_TITLE art, not in the N64 texture.

`tools/remaster/ui_blender/build.sh` remakes them for the pack (view only, in the pack's `local/` folder, committed):
`ui_meshes.py` writes smooth models of the same size, pivot and texture map (the ball and coin with 128 sides, pill ends as
semicircles of 64) as `<pack>/local/models/<NAME>.glb`, game-textured (`extras.rhle_n64_tile` 0), so the screen's texture and
the pills' BUTTON / BUTTON_SELECT switch work as before, and both renderers draw them in place of the game's triangles
(`hle_models.c`, `RHLEModels.swift`: `<pack>/local/models` is searched after the pack's `models`). `ui_render.py` (Blender,
Cycles) renders each texture as a picture of the piece modelled and lit, seen straight on and framed on the texture's
rectangle; `ui_pieces.py` and `menu_hd.py` install them at 8x. Without the pack the game's models and textures are drawn.
The pills' walls take one texel of the rows above the pill (t < 9, never on the face), which `ui_pieces.py` makes near black;
the N64 walls take the rim's outermost row, a light band under or over a pill. The pills' bands follow the N64 art's: the
face is t 12 .. 29 (the inner face's rows), so the game's labels sit on it as on the N64 pills (measured on the main menu and
the room lobby: the face's centre within 1.5 px of the N64's at 1920 x 1080).

With the hosts' high-quality look (on by default with the pack; `gcb_set_view_detail`, and the web's simulation worker through
`gcb_view_build_settings_set`) `boot_menu_remaster_set(1)` turns on two remaster-only changes to the ROM's screens (off, and in the
ROM oracle tests, they are the ROM's):
- Labels on the pills' faces. `title_pos_calc` asks `title_label_face` (boot_online.c) whether the point is a pill's transform
  (a scene node of BUTTONG1 / BUTTON_S0G1..S8G1): then its y is the projection of the middle of the face the pill shows (model y 35,
  or -64 for the back face a selected pill shows after its half turn, whichever is nearer the camera), rounded, and is noted
  (`title_label_y`, `_yf`, `_back`). `pp_text_draw` at that y moves the text so its capitals' middle lands on the face's exact middle:
  the font's own offset of its capitals (`label_cap_dy`: fonts 10, 11, 13), the whole pixels on y and the quarter pixels on the glyphs'
  texture rectangles (`draw_rect_y_quarters`, the rectangle's 10.2 fixed point). One mechanism for the main menu, OPTIONS, the players
  screen, track select and the online screens (`label_y_rec`). Horizontal placement is the game's. Measured at 1920 x 1080 (capitals'
  centre minus the lit face's centre): -0.5 .. +1.0 px on every pill of those screens (were -7.5 .. +10).
- The main menu's player-count coin round: `fe_menu_update` scales the CURSORG1 coin behind 1 2 3 4 by 0.6 in x and the bar's scale in
  y and z, an oval (also on the N64, where the coin's mottled texture hid it; the remaster's ringed coin shows it); the remaster uses the
  bar's scale in x too.

The title screen on any window (high quality, the pack's `local/wide/<KEY>.png` + `<KEY>.cover` from `tools/remaster/title_wide.py`):
the backdrop (`hle_backdrop.c`, `RHLEBackdrop.swift`) draws the wide title picture over the whole target at its own aspect, as the
page's loading screen does (`web/shell/site.css` `.loader-art`: as wide as the window, top on top; its vignette, bottom fade,
brightness and saturation in window terms), and the title's own strips are not drawn; PRESS START and the copyright line are the
game's, as before. Wider than 16:9 the picture stays as high as at 16:9 (9/11 of it shown: the logo and the cars), its sides
extended (mirrored, blurred and darkened outward). 4:3 shows the whole height. Measured against the page at 1920 x 1080: mean
difference 2.7 / 255 outside the text, no offset. Without the files, or with high quality off, the title is the ROM's 4:3 picture.

The menus' background (every front-end screen but track select): four mirrored quads of the scrolling cloud texture
BACKGROUND_SFX (`view_frame_quads_create`, scrolled by `screen_point_lists_scroll` from `fe_screen_dispatch`), and over them the
320 x 220 picture BACKGROUND_A / _B in 35 texture-rectangle strips whose transparent texels are the circuit traces, so the glow
moves in them (remaster-art/menubg/NOTES.md). The pack redraws both (`tools/remaster/menubg.py`: the picture at 8x with its holes,
the glow at 8x) and a wide picture of it, `local/wide/<KEY>.png` + `.cover` with "layers 1": on a target wider than 4:3 (high
quality) the backdrop covers the target with it and shows the background's under-layers (the glow quads, drawn alone into the 4:3
picture and mirrored about its edges) through its holes; a 4:3 target draws the game's own strips. Without the files, or with high
quality off, the sides are as before.

The track-select background (SELECT TRACK): the same construction with another picture, BACKGROUND2_A / _B (a map of San
Francisco, its coastline, freeways, bridges and circuit callouts as holes over the glow, the emblem on the right), under the
game's track outlines, preview disc, fog strips, pills and text (remaster-art/trackmap/NOTES.md). The pack redraws it
(`tools/remaster/trackmap.py`: the picture at 8x, the city's streets and parks from OpenStreetMap fitted to the picture's own coast,
the black patches, lines and emblem traced from the texels) and its wide picture `local/wide/148F5538BCFC1B8E.png` + `.cover`
("layers 1", as the menus'). The backdrop looks a wide picture up by the picture's own draws only, not the glow quads under it,
which every menu screen shares (keyed by those, the track-select screen found the main menu's wide picture).

## AUDIO (0x800)

`audio_options_input` (0x800D7634): pending flag 0x8011062C, row 0x80110638 (0..4), song number
0x80110640, the two volume bytes 0x80146115 (option +13) and 0x80146114 (0, 5 or 10 steps), and a
toggle at 0x80146117 (option +15). Volume changes are sent through `snd_master_volume_queue` (0x800C9210, arguments
in f20, f22, s1, s2). Changing the music row starts the chosen song (`music_start_selected` 0x800D6160,
its one parameter in t0), so this screen works as a jukebox for all twelve songs (see
`audio-musyx.md`).

The page draws through `audio_options_draw` (0x800FF298): title "CONTROLLER %d %s" in the pad-config
states, otherwise string +0xD0, centred at y 10; four rows with the selected one (0x80110638) in colour
0x16, labels right-aligned at x `0x8011065C - 5` and values at + 5, upper-cased: the two numbers from
0x80146115 and 0x80146114, the setting named by 0x80110640 and the choice 0x80146117.
`audio_options_slide_draw` (0x800FEE04) draws the slide-in variant from the records at 0x801102B4 + 0x40 i.
`audio_options_title_box_set` (0x800D67C0) places its title box (0x80110648) and `audio_options_exit` (0x800D6698)
tears the page down.

## VIDEO (0x1000)

`video_options_screen` (0x800B8C14); draw callback `fe_video_draw` (0x8010F218). It draws a test pattern
into the 2D display list: 32 grey bars 8 pixels wide, a black bar, then white, black, red, green and
blue rectangles. Then either the screen-adjust view `fe_video_adjust` (0x8010EA08, two box widgets per
player) when 0x8011AC94 is 1, or the title ("CONTROLLER %d" in the pad-config states, otherwise string
+0xD4) and, for each player with 0x8011AD40[k] set, the name and a value line.

## Controller configuration

`prompt_box_update` (0x800DD4AC) runs the prompt boxes of the controller set-up: 44-byte rectangle
records at 0x80153FD8 + row * 88 + col * 44 with row states 1..16. Its helpers draw a box title
(`prompt_box_title_draw` 0x800DC88C), a title with three option lines (`prompt_box_title_three_options_draw`
0x800DC99C) or two (`prompt_box_title_two_options_draw` 0x800DCDF4); `prompt_box_text_draw` (0x800DD0C0) draws the
box text. The pad-config states are marked by bit 0x7C0000 of the state word and 0x8011064C.

## RECORDS and TOTALS (0x2000)

`fe_rec_screen` (0x80394058): set-up `fe_rec_setup` (0x80393B3C), page and row movement (`fe_rec_page`
0x803931C0, `fe_rec_rows` 0x80393004, `fe_rec_page_kind` 0x80392F28), records input with delete
(`fe_rec_records_input` 0x8039338C, which calls `profile_progress_erase` to erase a profile's progress),
pak note counts (`fe_rec_pak_counts` 0x803930B8), drawing (`fe_rec_draw` 0x803923B0,
`fe_rec_records_draw` 0x803915E8) and `fe_rec_leave` (0x803932E4). Screen words 0x803BA7D0..0x803BA880.

The page draw callback `fe_records_page` (0x803AD57C) dispatches to `fe_records_list`, `_time`, `_laps`,
`_counts`, `_stats`, `_totals` and the numbered pages `fe_records_p7` .. `fe_records_p12`. The data
comes from the global records tables (see `controller-pak-and-saves.md`).

## Pause menu

`pause_panel_setup` (0x800B4FB0) stores the panel kind in 0x801170FC, clears the old panel
(`pause_panel_clear` 0x800B4E68; kind 0 also writes each player's options back to the profile) and, for
kinds 1, 6, 7 and 8, lays out the boxes and starts the panel's multi-blit.

- `pause_menu_draw` (0x8010B7FC): the rows at the panel position (0x80117280, 0x80117282), selected row
  in another colour. The PAUSED strings are 362-371.
- `pause_confirm_draw` (0x8010B9C8): kinds 7 and up, a heading and two choices.
- `pause_rumble_status_draw` (0x8010BC84): kind 6, the RUMBLE PAK page. With no pak on any player it
  draws string +0x388; then each player's name and status (+0x2A8 without a pak, +0x2AC with one) at
  the per-player layout 0x80117100, in the player's colour.
- `pause_msg_box_update` (0x800B438C): sizes the message box behind the pause and controller messages.
  "CONTROLLER %d %s" when s8 0x80117350 is set; otherwise the pause-state text (kinds 7 / 8), nothing
  (kind 6), or "<player> <text>". The box (0x8011734C) is created once, then moved to the text width
  plus 8 around (0x80117280, 0x80117282), or hidden when the width is 0.

## After the race

`results_screen_step` (0x800F64D4) is the per-frame step of the post-race screens.

- First frame (0x801148A4 == 0): `results_flow_update` (0x800F5F90): sends sound command 1, snapshots
  the unlock arrays, recomputes and compares them, picks the screen mode, starts the name entry
  (`name_entry_init` 0x800F2888), packs or builds the circuit code, and sets the race state. Then
  `pak_note_scan(1, 0)`.
- Abort flag set: mode 0.
- Otherwise it switches on the screen state 0x80140B20, calling `results_standings_text`,
  `unlocks_msg_update` and `GetHighScoreName`, and changes mode with deadlines and button presses.

`results_screen_mode_set` (0x800F1210) changes the mode (current 0x80140B20): 0 frees the results
boxes, 1 and 3 create the per-player boxes, 2 and 4 build their panels (4 also matches each ghost
slot for the ghost save), 5 prints the standings text. It ends by creating a multi-blit from the table
0x801148A8.

`postrace_screen_draw` (0x80105480) draws by screen state:

| State | Screen |
|---|---|
| 1 | new unlocks message (`unlocks_msg_draw` 0x80103D28) |
| 2 | the entered name (0x80143EF0, at most 22 characters) centred in two rows, one glyph at a time |
| 3 | each player with the entry flag (0x80143F18[i]) set: `highscore_name_entry_draw` (0x80104704) |
| 4 | ghost save (`ghost_save_draw` 0x80104B14) |
| 5 | top-5 table for the track 0x801148D0: rank ("%d"), team colour from 0x80151AC0, name, time, score right-aligned at x 0x130 |

### High-score name entry

- `name_entry_init` clears the entry buffers for each human player, copies the player's saved name in
  and sets the entry flags 0x80143F18.
- `GetHighScoreName` (0x800F207C) handles one player: repeat word 0x80149784 and pressed word
  0x8015694C move through the letter grid. Name bytes 0x80143A50 + 13 p, cursor s16 0x80144010 + 2 p,
  length 0x80144C40 + 2 p, owner table 0x80151AC0 (15 bytes). The entry times out when its deadline
  passes. The name is checked with `FilterBadChars` (0x800F1D04) and added to the name table
  (`name_table_find_or_add` 0x800F084C).
- `highscore_name_entry_draw` (0x80104704, player in s5): the title, the name typed so far, the
  54-character grid of `*0x80117420` in rows of 9 with the cursor cell in colour 0x16, and SPC / DEL /
  END (cursor -3 / -2 / -1), every text centred, laid out by the player count.

### Results menu and tables

- `results_menu_input` (0x800F87A0): A or B acts on the selected row (0x801391E0); some row actions tear
  the race down. Up / down move over enabled rows with sounds 0x28 / 0x27, then
  `results_menu_boxes_set` (0x800F857C) rebuilds the row boxes.
- `results_menu_row_enabled` (0x800F84B0): game mode 3 turns off rows 1 to 4 (and 5 when the player's
  car byte is 0); mode 1 turns off rows 0, 1, 2 and 5.
- `results_menu_draw` (0x8010221C): title (+0xFC) in font 13, the enabled rows in font 10, then the
  per-mode table.
- `results_player_panel_anim` (0x80100564): each player's panel: place and name, then the "press start"
  prompt or the results menu rows from the scroll position (0x8014A100[i]) to 11, row 8 skipped,
  selected row (0x8014A0F8[i]) in colour 0x16. `results_menu_row_blit_update` (0x800FF724) positions those rows;
  `game_results_exit` (0x800FFDE8) draws a player's overlay with the 12-row split-time table.
- `results_standings_text` (0x800F0914): the 5 standings rows (0x80143F20, 10 bytes each) with names
  (0x80143FE0[i]) and m:ss.mmm times. Rows without an entry get a random name from the 55-entry table
  0x801147C8 and a random time.
- `results_order_build` (0x80105B74): the finishing order (table 0x80142DB4) by place (race record
  byte +238), human players first. `results_sort` (0x800F7F3C): order table 0x80143F54; in stunt mode
  a bubble sort of the human players by total points (+20 of the 120-byte records at 0x80152038), ties
  with the leader counted at 0x80150B60.
- Tables: `results_standings_stunt_draw` (0x80101D84; one row per player: name, best stunt, total, boxed
  in the player's colour blue, red, yellow, green), `results_stunts_table_draw` (0x80102448; 13 rows by
  players + 1 columns: POINTS, BEST STUNT, then the stunt names and per-player counts),
  `results_standings_battle_draw` (0x80101904; 2-player battle: (s8 0x80152744 + 1) rows by 3 columns,
  boxes tinted by team, DRONE for computer rows, score s8 0x80152BBB[car], kills summed from
  0x80149428) and `results_kills_table_draw` (0x80102980).
- `results_cell_box_draw` (0x80100D5C) fills one table cell with RDP commands in the 2D list (cursor
  0x80149438), colour from four bytes, usually {0, 0, 0, 0xC0} tinted.
- `results_boxes_free` (0x800F1114) releases the boxes and sets the next state.

No main-menu row leads to a credits screen.

## Addition of the apps: the ONLINE screens

The ONLINE screens are not part of the original game. They are new screens of this project's apps,
off by default (`RUSH_ONLINE=1`, or the Mac user default `Online`), built entirely on the game's own
menu machinery. With the option off nothing of it runs. The code is `game/boot/boot_online.c`. The data
is demo data; there is no networking yet.

How they are wired in:

- MAIN MENU row 5, the ROM's hidden WEB SITE row, is enabled (byte 0x803B65E4 + 5 set while the
  overlay is resident) and its label is pointed at a host string ONLINE.
- A on it runs the ROM's empty case: the menu tears itself down and stays in state 0x10. The host then
  requests state 0x10000000, the unused DEBUG state, which has no handler in the ROM.
- An extra branch at the dispatcher `fe_screen_dispatch` runs the ONLINE screens for that state, then
  the dispatcher's two trailing calls (`screen_point_lists_scroll` 0x800FC9F8 and `pak_note_scan(0, 0)`
  0x800C813C); every
  other state runs the game's dispatcher unchanged.
- B on ONLINE frees the screen and requests 0x10; the game's main menu rebuilds itself.
- Host data lives in the unused page 0x807E0000: the UI descriptor, 40 pill records in the OPTIONS
  layout and a per-frame string pool.

The screens:

| Screen | Contents |
|---|---|
| ONLINE | rows BROWSE ROOMS, CREATE ROOM, JOIN BY CODE, QUICK MATCH, NAME with a value pill; a status line |
| CREATE ROOM | label / value rows like OPTIONS: ROOM NAME, VISIBILITY, MAX PLAYERS (2-16), MODE (RACE / CIRCUIT / BATTLE / STUNT), TRACK, LAPS, AI FILL, AI LEVEL, CATCH UP, then CREATE ROOM; scrolls with the OPTIONS fade past 7 rows |
| BROWSE ROOMS | MODE and REGION filters, a table of rooms (ROOM, MODE, TRACK, PLAYERS n/16, PING, STATUS) in the results-table cell style, 8 rows visible |
| ROOM LOBBY | room title, an info line, 16 seats in two columns of 8 (number, handle, car, HOST / READY / WAIT, while the room races RACING or WAITING for a player who joined during the race; AI DRIVER, OPEN or CLOSED for empty seats), rows READY (the host: START RACE), CHANGE CAR, ROOM SETTINGS (the host only; also the R button), LEAVE ROOM. While the room races, READY / START RACE and ROOM SETTINGS are off (dimmed, never selected) and a page not in the race shows RACE IN PROGRESS with the race's time and that it joins the next race; that page's first row is WATCH RACE (selected), which shows the race as a spectator (web/README.md "Spectators"), and staying in the lobby waits for the next race as before |
| ONLINE RESULTS | 16 places in two columns of 8 with the game's PLACE / TIME headers and 1ST .. 6TH strings; rows NEXT RACE, CHANGE CAR, LEAVE ROOM |

Game pieces reused: the OPTIONS pill models, textures (BUTTON, BUTTON_SELECT, BUTTON_TITLE, B1, CURSOR,
and the main menu's A1 badge), the OPTIONS row flip, scroll limiter, edge fade and cursor; the UI
element made from a copy of the OPTIONS descriptor 0x80116D4C with a host draw callback; the text
routines and fonts (13 title, 11 rows, 12 tables) under the font lock; `results_cell_box_draw` for
tables; the menu sounds; the edge and repeat words for input. Game strings are used where they exist
(TRACK, LAPS, OFF / ON, NORMAL / ADVANCED / EXTREME, BEGINNER .. EXTREME, NEXT RACE, RACE RESULTS,
1ST .. 6TH, PLACE, TIME); new text is drawn with the ROM font from a host string table. Network play
itself is described in `online-play.md`.

## Addition of the apps: online records

NEW, not original behaviour (game/frontend/records_online.c, the contract game/frontend/records_link.h, the host side
Rush2049-Mac/Sources/GameCoreBridge/include/gcb_records.h). With no host installed (records_link_has_host() == 0) none of it
runs and the screens are the original ones; the web build's online page (web/online/src/records-host.ts) installs one over the
lobby's leaderboards, the Mac app's RUSH_RECORDS_DEMO=1 a development one with made-up boards.

- **RECORDS opens on the online board**: with a host installed, fe_rec_screen's set-up goes on as A on the pak page's first row
  does (every profile's records and totals into the tables, records_page 1) and turns the online board on
  (records_online_open). B on the online board leaves RECORDS for the MAIN MENU; the pak page is reached from the pak's record
  pages (R, then B), as before.
- **RECORDS, the record pages** (records_page 1): R (game bit 0x200, unused on these pages) switches between the Controller
  Pak's page and the online board; a line "R: ONLINE RECORDS" says so on the pak's pages. Online, the input of the pages is
  the view's own (fe_rec_screen calls records_online_page_input first): the TRACK row steps over the track values that have
  boards (0, 2 .. 10: race tracks 1-6, a mirrored record's odd value maps to its mirrored board; 20-23: stunt arenas 1-4), the
  second row, labelled BOARD, over RACE TIME, BEST LAP, MIRROR TIME, MIRROR LAP, BACKWARD TIME, BACKWARD LAP (a stunt arena has
  its STUNT SCORE). The page (fe_records_page, in place of its page drawer) shows "ONLINE <board>" in font 11, LOADING while the
  host fetches, the top 10 in font 12 (rank, name, value; the player's own row and the selected one in colour 0x16; NO GHOST for
  an entry whose run does not replay on this build), the player's line (best and rank of the total) and a hint or the posting
  of the last run. Down from the BOARD row walks the entries, A opens "RACE <NAME>'S GHOST?", A again posts
  RECORDS_ACT_RACE_GHOST; B goes back up, then leaves RECORDS.
- **The post-race top-5 table** (results_screen_mode 5) of an instance whose host set board_run (the match instance of a board
  run): "ONLINE <board>", the posting (POSTING, POSTED with the rank and NEW BEST, NOT POSTED with why, RUN NOT FINISHED), the
  board's top 5 and the player's line. R switches to the pak's table and back (results_screen_step, before its left / right).
- The view's statics and the mailbox are view regions (gcb_view_regions), as the ONLINE screens' are.

- **TIME TRIAL** (NEW): MAIN MENU row 8, the ROM's hidden PATH EDITOR (an empty jump-table case like WEB SITE's), is enabled and
  labelled TIME TRIAL while the online option is on and a records host publishes `trials` (boot_online.c main_menu_row5,
  boot_online_row_label). A on it opens the online screens' TIME TRIAL screen (state 0x10000000, OPTIONS-style label / value rows):
  TRACK, DIRECTION, CAR (the game's car select, state 0x100, as CHANGE CAR; player 1's car choice is put back after), GHOST, START
  TRIAL, with the board's lines under them; B goes back to the MAIN MENU. START posts RECORDS_ACT_TRIAL. A trial on a race track is
  the player's car alone (the web host's run setup leaves the 5 drones out; a normal race is unchanged). The post-race table of a
  board run shows the run against its ghost on a line under the posting.
