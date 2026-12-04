# One frame, rebuilt on the original track: tags and re-slicing

`tools/rebuild/oneframe.py` rebuilds the corner at race time 4.41 s (field 1429). It works on top of the original track model and renders from the game's own camera (render2's capture of the field, 69.02° vertical). This note covers how each new object is tied to the original piece it replaces, and how an export would cut the new scene back into the game's per-segment pieces for render2. The exporter itself is not built.

## The base and its ids

`base` imports every original triangle within 900 ft of the eye and in front of it from the local dump (`extract.py`). The dump stays in the lane's work directory ($REBUILD_ROOT/work, default ~/Source/rush-2049-online-lanes/rebuild/work) and is never in git. Effects (tyre smoke, dust puffs, skid marks) and decals are left out. That gives 329 pieces in the collection `n64_base`.

A piece is the original's triangles that share one texture and are joined by shared corners. The dump records the draw stream, not the game's object ids, so a piece is identified by three properties:

| property | meaning |
|---|---|
| `n64_tex` | the original's texture key (a 64-bit hash of its texels) |
| `n64_piece` | the piece's index among that key's pieces, in dump order |
| `n64_seg` | the index of the nearest segment in the collision resource `142_road_TRACK4.bin` (the track's own segment numbering) |

The object name is `n64_<tex>_<piece>`.

## The tags on the new objects

`remaster` builds every new object from, or at, one base piece, and copies its tags:

- `n64_tex`, `n64_piece`, `n64_seg`: copied from the base piece.
- `replaces`: the base piece's object name.
- `replaces_all` (only where one new object stands in for several original pieces): a comma-separated list of those pieces. The lamp sprites are crossed pairs, so each lamp replaces one pair. The chevron board's four animation-frame textures cover the same faces, and the new board replaces all four.

| original | new object | geometry |
|---|---|---|
| road (3 keys) | `of_n64_<tex>_<i>` | the piece's own faces |
| pavement, plaza | `of_n64_<tex>_<i>` | the piece's own faces |
| grass bank | `of_n64_<tex>_<i>` | the piece's own faces |
| retaining wall | `of_n64_<tex>_<i>` | the piece's own faces |
| buildings | `of_n64_<tex>_<i>` | the piece's own faces |
| fence | `of_n64_88860846c4b67f2d_000` | the panel strip's own faces |
| fence posts | `of_fenceposts_…` | steel posts at the strip's vertical edges |
| chevron board | `of_n64_41711a7a961379d0_<i>` | the board's own faces |
| chevron light | `of_chevron_light` (area light) | in front of the board |
| tree sprites | `of_trees_n64_751e…_<i>` | a grown tree at each sprite's foot, at its height |
| forest walls | `of_trees_n64_18ba…_<i>` | two rows of conifers along each face's foot, as tall as the wall stands there |
| lamp sprites | `of_lamp_NN`, `of_lamp_lens_NN`, `of_lamp_sleeve_NN`, plus the lights `of_lamp_flood_NN` and `of_lamp_sleeve_NN` | one mast per crossed pair, at the pair's position and height |

`oneframe_tags.py` writes the full table (`tags.tsv`) and checks that every object of the `remaster` collection carries a tag naming a real base piece, and that every base piece is replaced. For this frame:

- 383 new objects; none untagged and none pointing at an unknown piece.
- All 329 base pieces are replaced.
- The objects span 9 collision segments.

## How an export would re-slice it for render2

render2 draws the track as per-segment pieces: for each segment, its draw list of meshes and the texture each one binds. Re-slicing the new scene back into those pieces works like this:

1. **Group by segment.** Collect the `remaster` objects by `n64_seg`, and within a segment by `replaces` / `replaces_all`. Each group is the new content of one original piece, so render2's per-segment visibility (which segments draw from where) carries over unchanged.
2. **Same-face objects export as they are.** Road, pavement, grass, walls, fence, chevron board and facades are the original piece's own faces with new UVs and materials. Each one exports as one mesh per material in that segment's slot. Vertex positions already match the game's to the dump's precision, so the collision and the keep-out are untouched.
3. **Objects grown at a piece get cut at the segment boundary.** These are the trees, the lamps and the fence posts. An object whose bounds cross a boundary between two segments' road stations is split there: a triangle goes to the segment whose station plane its centroid falls behind. Each half keeps its tags.
4. **Lights become per-segment light lists.** The lamp floods, the amber sleeves and the chevron area light export as KHR lights under their segment, so render2 can enable the lights of the segments it draws.
5. **Materials and textures.** The new PBR sets (all CC0 or self-made, listed below) replace the original's texture binding per piece. The original's textures are not exported or referenced.
6. **Check.** The parity judge (`tools/parity/run.sh --geom-only`) runs on the export as for the track build. Same-face objects must match the original's surfaces exactly. Grown objects must stay inside their original's footprint plus the existing exemptions (N64-matched trees and lamps), and out of the keep-out.

## What the new materials are made of

| material | source |
|---|---|
| asphalt | Poly Haven `asphalt_02` (CC0): albedo, normal and roughness in world space, wet (roughness 0.14–0.42 from a noise: puddles) |
| road paint | self-made, per road texture of the original. The lines are laid out where the original's white and yellow texels are (layout only: its texel grid read as a mask, mirrored at u 128 as the game draws it) and redrawn at 8× resolution in our colours, with rounded ends and wear. The rail heads, grooves and slots, and the gutter, are bands at the u the original's have them. |
| pavement, plaza | Poly Haven `concrete_pavement` (CC0) |
| grass bank | Poly Haven `leafy_grass` (CC0) |
| retaining wall | Poly Haven `concrete_wall_003` (CC0) |
| far ground | Poly Haven `brushed_concrete` (CC0) |
| chain link | self-made: diamond mesh with alpha, post, top and bottom rails, galvanised metal |
| chevron board | self-made: dark steel panels with seams, a bold LED "<" per panel (dot grid), emissive. One chevron per 40 of the original's 128 texels along the board, as the original's are spaced. |
| facades | self-made (`gen_art.py skyline_facades`): window walls at real scale with lit rooms |
| trees | Poly Haven `bark_platanus` (CC0); leaf cards from Poly Haven `jacaranda_tree` fronds (CC0); foliage tile made from those (`gen_art.py`) |
| lamps | self-made geometry: tapered mast, arm, floodlight head with an emissive lens, lit amber sleeve |

No texel of the game's textures is copied into a new material. They were used only as colour and layout reference: where the markings are, the chevron spacing, and the families of the facades.
