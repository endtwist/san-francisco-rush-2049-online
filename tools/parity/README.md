# tools/parity — the rebuilt track's parity judge

The rebuilt stretch of TRACK 4 (tools/rebuild, drawn by render2) must drive and frame exactly as the game's own track: the game's physics
and collision stay authoritative, only the look changes. This judge measures that. It fails on any check past its tolerance
(tools/parity/config.json) and writes a report with its images.

    tools/parity/run.sh --quick [--export DIR] [--url URL]      A + 12 frames of the first lap: after each change
    tools/parity/run.sh [--export DIR] [--url URL]              A + the whole recorded drive (a frame every 0.5 s): before a hand-back
    tools/parity/run.sh --geom-only --export DIR                A alone (also the last step of tools/rebuild/export_v2.py)
    tools/parity/run.sh --selfcheck                             B with the game against itself: must pass (no false positives)

`--out DIR` (default /tmp/parity-report/<time>) gets report.md, geom_*.png, contact_*.jpg, geom.json, frames.json and the logs.
Exit status 0 only when every check passes.

## The loop

1. The scene lane, after each export: `export_v2.py` runs part A itself (step `parity`; or `run.sh --geom-only --export DIR`).
   The renderer lane, after each build it serves: `run.sh --quick --url <its server>`.
2. Fix what the report names (positions are glTF metres with Blender beside them; every table row is a place to go and look).
3. Before handing anything to the owner: the full `run.sh --export <the export render2 draws> --url <the build>`. Nothing goes to the owner
   unless it passes. A check is not loosened to pass: a tolerance changes only with the owner's word, in config.json, in its own commit.

## A. Geometry against the game's own data (geom.py, no rendering, about 4 minutes)

The game's ground is what its physics reads: the road / collision resource (`Rush2049-Mac/Resources/data/res/142_road_TRACK4.bin`,
references/tracks-and-roads.md, parsed by tools/xtrack/n64road.py) and its wheel ground query (0x800C6AA0, the decompiled
tools/track/mirror/track_collision.c run by tools/xtrack/ground_cmp.c). The stretch is the layout's centre line (tools/rebuild/track4_layout.json).

1. **surface**: the game's ground every 0.5 m along and 0.25 m across, out to the game's walls (type 5 polys); per sample the rebuilt
   visible ground (highest up-facing rebuilt triangle): height difference (3 cm) and normal angle (1 degree); holes (no rebuilt ground).
   Heat map geom_1_surface.png.
2. **edges**: per station and side, the game's kerb (its ground's first step) and wall against the rebuilt kerb and the first rebuilt
   solid at car height (0.3-1.2 m). geom_2_edges.png.
3. **keep-out**: every rebuilt solid (all but the level ground) sampled every 0.1 m, over the whole course (the drivable polys a car reaches
   from the road's spine without crossing a wall, anywhere on the track, not only the stretch: the backdrop past the stretch's end stands
   where the lap comes back): in the car's volume (0.15-1.6 m over the game's ground) or within 0.25 m of the chase camera's envelope
   (the game camera's offsets behind, over and beside the car, measured from the game's own camera over the recorded drive, at every
   course cell and heading +- 35 degrees; the recorded eye path too). Lists the intruding objects by node / material.
4. **landmarks**: the N64 scenery the stretch replaces (the layout's own drawn triangles, trees, lamps) against the rebuild: building
   line and height per station and side, trees and lamps by position, rebuilt solids that close a view the N64 street left open (rays
   from the game's eye path), N64 triangles the runtime's corridor rule leaves drawn in the rebuilt street.

## B. In game, deterministic (record.c, replay.mjs, frames.py)

- **The drive**: `record.sh` (tools/parity/record.c, the headless bridge) starts TRACK 4 by the game's own quick start and drives three
  laps like a keyboard player: the road-graph pilot's line with digital steering, weaving, runs off the line into each wall, braking and
  reversing, a crash into the scenery at speed, the start's pack of AI cars. It writes the pad as a pad script (the replay) and a trace
  (every field: the player's car, the game camera's eye; every car every 6 fields). Recorded once into $PARITY_CACHE (`--record` again).
- **The replay**: the web build plays the script back at a fixed step (the same race every run) and captures the same game fields in
  both renderers: the reference (the game's renderer, high quality, `RUSH_REBUILD=0`: the original track) and render2.
- **The checks** per sampled frame: 5 cars (render2's lift off the game's place and its contact with the rebuilt ground in cm and px, the
  image shift that lines the car up with the reference's, its hue and saturation), 6 layout (edge-map F1 and skyline against the
  reference), 7 visibility (player car drawn by render2 every frame, no frame left to the game's renderer, clipEye / clipCar), 8 sanity
  (black, white blots, smear / flicker, sharpness outside the stretch). Contact sheets: reference | render2 with the failing checks.

The build under test needs the parity hooks of this branch (online/parity): `RUSH_SHOT_FIELDS` (web/src/web_main.c), the page's
`window.rushBootScriptLines` (web/shell/shell.js), the pad script's 8192 lines (Rush2049-Win/src/game.c), render2's own picture of a
captured frame and its cars' contact (render2/web/r2_game.js `shot`, `render2_car_contacts`).

Rules for running it: nice 19, two compile jobs, one browser at a time; nothing of the game's art goes into git (the reports stay in /tmp).
