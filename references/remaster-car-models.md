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
- RHLEModels looks up `<OBJ>[_LOD<n>]@paint<k>-<s>-<t>.glb`, then `@paint<k>`, then the unpainted files, in `<pack>/models` and then
  `Resources/models`. The SHEEN shell takes the paint of the body call before it. With no file, the game's own geometry is
  drawn.
- The pack's `CAR<n>SHEEN@paint<k>.glb` is empty: the N64 environment-map shell has the N64 body's shape, so it is not drawn over
  the Dreamcast body. HOOD is written too, although the N64 draws no hood in a race view.

## Paint to livery

For each N64 paint colour k, `car_models.py` picks the livery whose paint texels have the nearest hue, within 30 degrees, subject
to these rules (`colour_distance`):

- a chromatic paint needs saturation >= 0.52 and value >= 0.5;
- a grey paint takes only a grey livery (saturation < 0.5) within 0.25 of its brightness;
- `REVIEWED_MISMATCH` lists the liveries that paint only trim;
- the second and third colours (stripes, trim, visible on every car) must be among the N64 paints that the livery's own texels read
  as (`livery_paint_set`: at least 8% of the painted texels). So a body is written only for the triples (k, s, t) where the whole
  car reads as the same paint job.

Every other paint keeps the N64 body. `<pack>/models/car_liveries.json` holds the chosen livery and hue distance per car and paint.

The thresholds come from a live review of every car and paint: `RUSH_DEV_PAINT_CYCLE=1100:20` repaints car 0 through the 32
colours (a dev run that changes game state), and two runs at the same fields, one N64 and one with the pack, give side-by-side
crops. Two limits of the review:

- A Dreamcast livery's stripes have fixed colours, so a paint job whose stripes are another colour (MAGNUM's green stripe against
  the livery's white) keeps the N64 body.
- Dark, dull and pastel N64 paints keep the N64 body.

## Not covered

- Web and Windows hosts: they have no GLB substitution, and the web pack picker copies only `textures/`.
- Wheels stay N64: the Dreamcast car files hold no wheel object.
- Wreck (HULK) and damage objects are not replaced.
