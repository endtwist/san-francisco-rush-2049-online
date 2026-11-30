# Remaster pack: car models

This is optional and view-only, and it is off unless a pack is set (RUSH_PACK=<dir> or the Mac user default Pack). The car bodies
come from the Dreamcast edition, built on the user's machine from their own disc images by
`tools/remaster/build_pack.sh --dc DIR`, which runs `tools/remaster/car_models.py`. Nothing built from a disc is in the repository.

## Source: Dreamcast, not arcade

| | N64 | Dreamcast | arcade (TE) |
|---|---|---|---|
| cars | 13 | the same 13 (`CAR<n>.LZS`, n = N64 car index + 1) | 11, other pairings, 3 N64 cars without a match |
| objects | CAR<n>FRAME1 (2 LODs), HOOD, SHEEN, TRIM, BRAKE, HULK | the same names, 1 LOD | CARBODY, HOOD, WHEEL, BRAKE (own wheel set) |
| units | 1/16 ft | ft; x16 matches the N64 bounds within 1-2 units | ft; x16 |
| body triangles | about 180 | 181-468 | 150-300 |
| texels per car | 20-26 k | 92-406 k | 80-225 k per livery |
| paint | 3 of 32 colours into a 256-colour palette | default livery + 8 paint jobs (`CAR<n>PJ1..8`; 9-12 repeat 5) | colours baked into each `COL<m>` |

The Dreamcast bodies sit on the N64 wheel positions, so the N64 wheels, lights, shadow and collision are unchanged. The
Dreamcast FRAME1 reaches further forward than the N64 one (max z 79-123 against 62-101; the other bounds agree). In the
review frames the extra length shows as the front of the car, with no gap or overlap against the N64 wheels.

## How the renderer picks a body

- The live object map names every scene-node record (`RdlObjMapEntry.name`, game/render/rdl_driver_native.c), so a car's draws
  carry `CAR<n>FRAME1` and `CAR<n>SHEEN` even though the frame's recorded pages don't hold the records.
- Each object call records TLUT entries 32, 64 and 96 at the call (`RdlObjCall.paint_color[3]`). For a body, these are the primary,
  second and third paint colours `car_paint_palette_build` wrote. `gcb_paint_index` turns each into an N64 paint index (0..31,
  `paint_colors_rgba5551`).
- RHLEModels looks up `<OBJ>[_LOD<n>]@paint<k>-<s>-<t>.glb`, then `@paint<k>`, then the repaintable `<OBJ>[_LOD<n>]@paint.glb`, then
  the unpainted files, in `<pack>/models` and then `Resources/models`. The SHEEN shell takes the paint of the body call before it.
  With no file, the game's own geometry is drawn. The pack holds only `@paint` files.
- A repaintable model's materials name a paint map (`extras.rhle_paint`). The texture drawn is
  `fixed.rgb + w1 C1 + w2 C2 + w3 C3` (clamped, fixed alpha), where `fixed` is the base colour texture, w1..w3 the paint map's red,
  green and blue, and C1..C3 the call's TLUT entries 32, 64 and 96 (the RGBA5551 colours `car_paint_palette_build` wrote, each 5-bit
  field / 31). It is built on the CPU the first time a colour triple is drawn, then kept: one model per car and triple, so a 16-car
  race builds at most 16. Recolouring at load was chosen over pre-baking: 32 x 32 x 32 triples per car would be about 400,000
  textures, and a shader path would need the paint maps bound beside every car draw.
- The pack's `CAR<n>SHEEN@paint.glb` is empty: the N64 environment-map shell has the N64 body's shape, so it is not drawn over
  the Dreamcast body. HOOD is written too, although the N64 draws no hood in a race view.

## Paint maps (`tools/remaster/car_paint.py`)

How the N64 paints: a body texture is 8-bit indices into the car palette. Entries 32..63, 64..95 and 96..126 are the primary, second
and third paint: the colour itself (entries 32 and 33), then `rgba5551_lerp(8 j, colour, black)` = colour x (255 - 8 j) / 256. Other
entries (the grey ramp 1..31, 127 up) are fixed. So an N64 paint texel is the paint colour times a shade <= 1, times the vertex
colour (the car material is unlit).

For each Dreamcast car (`CarPaint`):

1. Design, per texture. The liveries are grouped by the art of each texture (`design_family`): a recolour keeps the art's edges
   where they are, so two liveries are of one design when their edge maps overlap by 60% (Jaccard) or more. The default
   livery's group is used (`CarPaint._design`): the N64's art follows the default livery (MAGNUM's rear panel with red fins is in
   its default livery only; its paint jobs have a light bar there), and paint jobs with new art (flames, checks, numbers) are
   left out per texture. When no paint job shares a texture's default art, nothing changes across the group and that texture's
   paint comes from the N64 labels alone (step 4).
2. Primary weight. Over that group each texel is fitted as `texel = a x livery paint colour + f` with f grey (`fit_paint`, least squares
   over the liveries). Texels that do not change across the group have `a = 0`. The fit keeps the Dreamcast's shading and its
   antialiased edges. Mean residual on CAR2: 0.007 of full scale.
3. N64 labels. Each Dreamcast texel's point on the body (its triangle, by barycentric position in UV) takes the palette index of the
   nearest N64 texel on the N64 body (`tools/content/meshes/car_NN_mesh.json`, with the 8-bit indices of the N64 resource's own
   textures), preferring N64 faces that point the same way.
4. Regions. Each Dreamcast texture is split into regions of one colour (`regions`); the changing and the unchanging texels of a
   region are decided apart, each with the N64 labels under it (at least 24 covered texels):
   - a region that changes across the liveries is primary, unless 60% or more of it is the N64's second or third (then that slot);
   - a changing region with a light fixed part (mean f > 0.3: paint over a white design) where the N64 paints 80% or more primary
     is painted whole from its luminance (MINI XS's white roof with stripes only some paint jobs fill);
   - an unchanging region that the N64 paints (50% or more of one slot) takes that slot, with its luminance over the region's 90th percentile as the weight (a dark panel where the N64 paints a band takes the band's full colour): the
     Dreamcast's white stripes become the N64's second colour;
   - an unchanging region the N64 paints in several slots (together 50% or more; a band and its lines drawn on a panel the
     Dreamcast keeps plain) takes the N64's slots texel by texel;
   - an unchanging region over N64 fixed texels whose colour differs from the N64's (`fixed_to_n64`: mean CIELAB distance or mean
     chroma difference over 10) takes the N64's a*, b*, keeping its lightness detail. Its lightness moves to the N64's too, except
     over dark N64 surfaces (L* < 25: the N64's black glass, drawn under the SHEEN shell that the Dreamcast body does not have).
     This is what makes the Dreamcast's blue windshields dark grey.
   - stripes the N64 paints in its second or third colour over what the Dreamcast drew as plain body (BRUISER's racing stripes):
     the N64's second / third labels are smoothed (Gaussian, 1.5 texels) and cut at their middle with a soft edge, and the primary
     texels under them hand that share of their paint weight to the stripe's slot, keeping the body's shading.
5. Brightness. For each slot, over the surface where both the Dreamcast region and the N64 paint that slot, the median of
   (weight x Dreamcast vertex shade) is scaled (one scale per slot: the fit's where it was measured) to the median of (N64 ramp shade x N64 vertex shade), clamped to 0.25..2. A slot with
   under 400 texels takes the slot's other weight source, else the primary fit. `car_paint.json` lists the scales per car.

6. Reviewed corrections (`PAINT_FIXES` in `car_models.py`, `PaintFix` in `car_paint.py`). Where a car's Dreamcast art differs
   from the N64's in a way the rules above read wrong, a short list per car overrides the decisions for chosen texels: by texel
   rect (with the texture size it was measured on, checked), surface height, and CIELAB hue, chroma or lightness of the default
   livery's texel. A fix paints the texels in one slot (weighted by their luminance), paints them by the N64's labels texel by
   texel (`n64=True`: the N64's unpainted texels, such as MAGNUM's fins, are filled from the nearest painted ones, optionally
   along the texel row, and the slot edges are soft), leaves them unpainted (lights, chrome), or recolours them (a*, b* and mean
   lightness to a target, or to the N64's colour under them). Each fix says what it is for; `car_paint.json` lists them per
   texture. The fixes:
   - MAGNUM: the rear band and its lines follow the N64's labels across the tail, filled along the rows where the N64 has its
     red fins, and the Dreamcast's round tail-light pods (and their highlights) sit unpainted on the band; the side vent panels
     take the N64's band and lines.
   - VENOM: the rear face is third colour up to the top of the tail lights (height 34.5, as on the N64) and body colour above,
     one straight edge; the tail lights and the exhaust tips are unpainted.
   - CRUSHER: the bed cover takes the N64's black, keeping the Dreamcast liner's grain; the windshield is dark grey glass (the
     paint jobs showed through it); the rear bumper corners take the second colour like the N64's lower body.
   - EURO LX: the rear panel follows the N64's bands (second-colour bumper, body-colour strip, third-colour boot face), so the
     dotted decal on the boot face stays in the boot's colour; the number plate, plate lamps, emblem and tail-light bar are
     unpainted.
   - PANTHER: the inner tail lights are the N64's bright red, the outer ones keep their amber, the grille between them and the
     outlets under the bumper are neutral dark grey, and the blue-tinted windows are dark grey glass.

   Differences left (review sheets, every primary and the yellow/magenta trim): MAGNUM's tail lights are the Dreamcast's round
   pods on the band, not the N64's fins, and the band's lower line is thin across the centre panel, with a few light specks at
   its lower corners; VENOM's third colour on the rear is a little brighter than the N64's; CRUSHER's tailgate keeps the
   Dreamcast's RUSH lettering and white marker lights (the N64's are red); EURO LX's boot face shows the dotted decal faintly in
   the boot's colour, and its number plate reads RUSH; PANTHER's lights are round, the N64's square.

## Review

`RUSH_DEV_PAINT_CYCLE=1100:20` repaints car 0 through the 32 primary colours (a dev run that changes game state;
`RUSH_DEV_PAINT_TRIM=1100:s:t` also sets the second and third colours). Two runs at the same fields, one N64 and one with the pack
(`RUSH_UNLOCK_ALL=1` for the locked cars), give side-by-side crops of every car and paint.

Cars 6-12 are locked: the quick start opens them through the CHEATS menu and races from about field 2300, so their review runs start
the cycle at 2500 (`RUSH_UNLOCK_ALL=1` reorders the car list under the quick start's presses: it raced other cars). PANTHER (car 12)
races later still: its cycle starts at 2800, or the first eight paints fall before the race.

Result (every car, every primary, with its own trim and with second/third = yellow/magenta): all 13 cars read as the N64's paint
jobs in more detail. MAGNUM, VENOM, CRUSHER, EURO LX and PANTHER do so with their `PAINT_FIXES`; the differences left are listed
there under "Differences left". `REVIEWED_KEEP_N64` in `car_models.py` (empty) would keep a car's N64 body; `--all-cars` writes
such cars anyway for review.

## Cost

Models build on a background queue in the app (`RHLEModelLibrary.buildsInBackground`): until a car's model is ready the game's
own body is drawn, so no frame waits for a GLB read or a repaint (43-58 ms per car in the debug app). Race frames with the car
bodies measure as without them (RUSH_PERF_LOG; 16-car race: encode p99 4.6 against 4.0 ms, frame gap p99 26.2 against 26.0 ms).

## Not covered

- Web and Windows hosts: they have no GLB substitution, and the web pack picker copies only `textures/`.
- Wheels: the Dreamcast car files hold no wheel object. With high quality the N64 wheel is drawn round (below).
- Wreck (HULK) and damage objects are not replaced.

## High quality: round wheels and rounded N64 bodies

Both are view-only and on only with high quality (RUSH_HQ / View > High Quality); with it off the frames are the game's own, byte
for byte. Neither needs the pack. Collision uses its own data, so the sim is unchanged.

**Wheels.** Every car draws one shared wheel, `WHEELWHEEL1_LOD`: 12 sides, 44 triangles at level 0 (cars-and-models.md "The wheel").
`tools/remaster/smooth_wheel.py` measures it from the extracted car mesh (x -7..7, mean vertex radius 14.88, tread s affine in x,
one 8-texel tread period per side) and writes `Resources/models/WHEELWHEEL1_LOD_LOD0.glb`. The new wheel has 32 sides and tyre
shoulders of radius 2 units (640 triangles). The hubcap points take the s, t of the N64 face triangle under them, the tread keeps
the N64's own t at each N64 side, and the shoulders carry the tread image. Its materials name the tile they sample
(`extras.rhle_n64_tile`: 0 hubcap, 2 tread), and the renderer draws each one with the state, tiles and textures of the call's
draw on that tile. So the hubcap the game loads is the one drawn: RIM01..RIM21, or the blurred RIMB1..RIMB3 at speed (there is no
separate blur wheel model). The spin and steer come with the call's matrix. `extras.rhle_high_quality_only` keeps the model out
when high quality is off. Level 1 (20 triangles, far away) stays N64.

**Bodies.** A car body the game draws with its own model (no pack, or no Dreamcast body for the car) can be drawn as
curved PN triangles (`RHLEBodySmoothing.swift`). Each triangle the game drew becomes 16 sub-triangles on a cubic patch through its
corners. The s, t, colour and fog of every sub-triangle vertex are interpolated linearly from the triangle's own vertices, so
paint, decals and the SHEEN's environment-map coordinates stay where the N64 puts them. The SHEEN shares the body's positions and
is smoothed with the same data, so it stays on the body. The data comes from the whole body, since a frame lacks the culled back
faces: `tools/remaster/smooth_bodies.py` writes `Resources/models/body_smoothing.json`, which holds per-corner normals with a
40 degree crease angle and the edges allowed to curve (an edge curves only when both of its faces give its ends the same
normals; every other edge stays straight on both sides, so nothing cracks). The tessellation is CPU work each frame, with each
triangle's patch cached by its vertices.

Review of all 13 cars, N64 against smoothed, from the finish camera's orbit (`RUSH_DEV_CAMERA`) in the Mac app at high quality:
- On (the json's `allow`): EURO LX, PANTHER, 8-BALL, LOCUST LX and GX-2. They read as rounder cars (fenders, nose, roof and
  canopy lines) with the decals in place and no cracks. The pack replaces every car body, so smoothing shows only without a
  pack.
- Off: MAGNUM, VENOM, ROCKET ZX, SUPER GT and BRUISER barely change (mostly creases over 40 degrees). CRUSHER (the truck's flat cab
  roof, hood and bed lid), MINI XS (hood) and FORMULA 1 (the narrow nose) puff up.
`RUSH_SMOOTH_CARS=all|none|CAR<n>,...` overrides the list for review. Crease 30 and 60 degrees were also tried: 60 rounds a little
more and puffs flat panels sooner; 30 changes less.
