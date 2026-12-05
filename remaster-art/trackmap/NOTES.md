# The track-select screen (SELECT TRACK): what it is

Measured on frame dumps of the screen (headless runner `tools/playable/run --frame-dump-at`: boot, title, main menu, PLAYERS,
SELECT MODE, SINGLE RACE, then SELECT TRACK (state 0x80) at field 540; dumps at fields 600 / 640 / 660, read with
`tools/render/rdl_dump --pack`) and the decomp (`game/frontend/fe10_track*.c`, `references/front-end-screens.md` "SELECT TRACK").

The frame buffer is 320 x 220, shown as the 4:3 picture (a texel is 0.917 as wide as it is high on screen).

## The draws, in the order the game issues them (field 640, track 1 selected)

| # | what | texture | how |
|---|------|---------|-----|
| 0-1 | two clears of the whole frame | - | fill, no z |
| 2-5 | the four race tracks' outlines on the map (track 1 blue-white, the others green, teal, red) | - | 3D ribbons (`fe_track_venue_models`: copies of the overlay's venue models, `build_ribbon`), shade colour, fog blender, z on |
| 6 | the selected track's outline again, large, over the preview disc | - | the same ribbon, its own transform (`fe_track_venue_draw`) |
| 7-11 | cursor, the A / B balls, the two arrows | CURSOR, A1, B1, ARROW_LRG_LR_FG | the menus' 3D UI objects |
| 12-15 | the moving glow | BACKGROUND_SFX (`CD7A821D1B4104BD`) | the main menu's four mirrored quads (remaster-art/menubg/NOTES.md), the same keys, scroll and colour |
| 16-22 | the row pills and the title pill | BUTTON_SELECT, BUTTON, BUTTON_TITLE | the menus' pills |
| 23-57 | **the picture** | BACKGROUND2_A (28 strips, x 0..255) + BACKGROUND2_B (7 strips, x 256..319) | texture rectangles, combiner T0 (colour and alpha), blender IN*A + MEM*(1-A), z compare on (the 3D drawn before it stays in front) |
| 58-95 | the title and the row texts (SELECT TRACK, TRACK / TRACK 1, LAPS / 3, BACKWARD / OFF) | the font | text rectangles, prim colour (yellow on the selected row) |
| 96-103 | the track's preview picture (the round view of the track) | TPIC1 (8 strips, 128 x 128 at x 176, y 32) | texture rectangles; its alpha makes it a disc |
| 104-107 | fog over the preview | FOG (4 strips) | prim (150, 150, 190), alpha from the FOG row (`fe_track_light`: fog_level x 192 / 3; 0 here) |

So the background is exactly the menus' construction with another picture: the glow quads first, the picture over them, its
transparent texels showing the glow. Everything else (outlines, preview, fog, pills, balls, arrows, cursor, text) is the game's UI
over it and is not redrawn here.

## The picture: BACKGROUND2 (resource 54)

- 320 x 220 texels in 35 strips (keys in `tools/content/screens/screens_textures.json`, screen `select_track`), stored bottom row
  first, one 256-entry RGBA5551 palette (44 colours used).
- Alpha: 1 bit; 4.3 % of the texels are transparent. What shows in them is the moving glow.
- **The ground:** navy, blue only, in six horizontal bands: 66 (rows 0-120), 57 (121-142), 49 (143-162), 41 (163-183), 33 (184-214),
  24 (215-219): a vertical ramp quantised to the palette.
- **The map of San Francisco** (left, x 13..125): the peninsula from the Golden Gate to about Millbrae, north up, its land a
  single-hue blue ramp (blue 0..198, green about a quarter of it) with the speckle of the aerial picture it was made from: bright
  for the built city, black patches for the parks, hills and reservoirs. Golden Gate Park is the dark band across the north-west;
  the Presidio, Lake Merced, McLaren Park and San Bruno Mountain are dark patches.
  The registration below puts the picture's top edge at the north shore (37.81 N) and its bottom at about 37.60 N; 7.6 texels per
  km east-west, 7.9 north-south.
  - holes (the glow shows in them): the coastline all round, one texel wide, the Embarcadero's piers as little steps; the Golden
    Gate Bridge from the top edge to Fort Point; the Bay Bridge's west span from Rincon Point to Yerba Buena Island (a few texels
    of land) and on to x 137; the freeways as 1-2 texel lines: Highway 1 / 19th Avenue (x about 50), I-280, US-101 and the Central
    Freeway, stylised (they are not where OpenStreetMap has them, only near);
  - a dark rim, one texel, outside the coast and along the bridges (the band colour darkened by about a fifth on average).
- **The callouts:** circuit-style holes off the map, one texel wide, level runs with 45-degree chamfers, ending in square pads of
  2-3 texels: from the coast's features out to the right, and two brackets framing the left and right of the screen.
- **The emblem** (right, about x 188..294, y 32..138): the Rush emblem as on the main menu's picture (stood upright), an embossed
  disc shaded from the upper left, its grooves black, three-bar marks either side, a dark bar under it. No legible text anywhere in
  the picture. In play the preview disc (TPIC, x 176..303, y 32..159) covers most of it.

## What moves

- The glow's scroll (12.2 texels a second, s and t, mirrored per quadrant: measured s, t 47.84 -> 55.97 -> 60.03 at fields
  600 / 640 / 660), seen through every hole of the picture: the coastline, the freeways, the bridges and the callouts shimmer.
- The selected track's outline (draws 2 and 6): a white highlight runs along it (its vertex colours, ~108 white vertices moving
  along the ribbon from frame to frame); the preview disc's outline turns with the venue model (`fe_track_venue_anim`).
- Changing track: the outlines' colours, the preview picture and its outline change; the fog row fades the FOG strips in.
- Nothing in the picture itself: no palette animation, no colour cycling; prim, shade and palette are the same in the three dumps.

## The redraw (tools/remaster/trackmap.py)

- `trace` builds `vectors.json` from the N64 picture: the land (the region the water cannot reach without crossing a hole; plus
  Yerba Buena Island) as potrace curves; its tone (the texels' brightness low-passed, on the texel grid); its black patches (the
  brightness low-passed 0.6 texel, upsampled 4 x, below blue 40, traced as curves); the map lines (each hole's centre line on or at
  the land: Douglas-Peucker 0.45 texel, then corner-keeping Chaikin, a width each from its texels); the callouts (as the menus'
  traces, `menubg.trace_traces`); the emblem's outline and colour levels (as `menubg.py`).
- `osm` builds `osm.json`: OpenStreetMap's streets, parks, grass and lakes (BBBike extract `SanFrancisco.osm.shp`), projected into
  the picture's texels by an affine fit of the OSM coastline (`osm_coast.json`, Overpass `natural=coastline`) to the picture's coast
  (iterated closest points: median 1.6 texels), then a thin-plate-spline warp of the real coast onto the picture's stylised one
  (median 0.84 texel), so the city fills the land as drawn. The data is (c) OpenStreetMap contributors, ODbL: a credit is owed
  wherever the picture ships.
- `render` draws at 8x (2560 x 1760) with cairo, float intermediates, dithered to 8 bits:
  the ground as the smooth ramp through the bands' steps; the rim as a soft shadow along the map lines; the land: the streets (1),
  blocks (0.5), parks (0.07) and lakes (0) of the city, scaled so their broad low-pass is the texels' tone, the texels' fine tone
  where the map has nothing (the stylised edges, the open hillside), the black patches over them, through the palette's blue ->
  green ramp; the emblem; the holes as alpha (the map lines and callouts antialiased).
- Wide (4032 x 1680, 2.4:1): the same source on the wider canvas. The real geography beyond the 4:3 frame is the Pacific (left)
  and the bay with the East Bay (right). The original draws only the city, and the East Bay would sit under the emblem and
  callouts inside the 4:3 frame, where the picture is navy. So the sides are the ground ramp continued with new callouts in the
  picture's style (seeded), all inside what the narrowest 21:9 window (2.33:1) shows, so none is cut by the edge of the window.
  The renderers' "layers" cover (hle_backdrop.c, RHLEBackdrop.swift) is used as for the menus: the glow, mirrored about the 4:3
  edges, moves behind the sides' holes too. The wide picture is installed as `local/wide/148F5538BCFC1B8E.png` (BACKGROUND2's
  first strip; the renderers look a wide picture up by the keys of the background they cover).
