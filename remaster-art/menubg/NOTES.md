# The menus' glowing blue background: what it is

Measured on frame dumps of the main menu (headless runner `tools/playable/run --frame-dump-at`, fields 450 / 470 / 500 of
`tools/playable/scripts/title_menu.txt`, read with `tools/render/rdl_dump`) and the decomp source. The same background is on
every front-end screen except track select (which has BACKGROUND2, a different picture): main menu, players, mode, car select,
options, audio, video, records, cheats, circuit, the Controller Pak screens and the ONLINE screens
(`tools/content/screens/screens_textures.json`, "screens").

The frame buffer is 320 x 220. The background covers it exactly and the hosts show it as the 4:3 picture (220 rows on the
target's height, 320 columns on 4/3 of it: a texel is 0.917 as wide as it is high on screen).

## Layer 1, drawn first: the moving glow (BACKGROUND_SFX)

- Texture: BACKGROUND_SFX of resource 54, key CD7A821D1B4104BD: 64 x 64 CI4 (13 colours), soft blue clouds, wrapped in s and t
  (tile masks 6 / 6, clamp off).
- Geometry: four quads (`view_frame_quads_create`, game/objects/view_frame_quads_create.c), one per quadrant, 160 x 160 px each,
  meeting at the screen centre (160, 110) and running past the frame top and bottom (y -50 .. 270, clipped). Each maps one
  texture repeat (64 texels: s, t 17.78 .. 81.78 at field 450) with its corner at the centre on the same texel, so the four are
  mirror images of each other: the clouds are symmetric left / right and top / bottom about the centre.
- Motion: `screen_point_lists_scroll` (game/frontend/screen_point_lists_scroll.c), every frame from `fe_screen_dispatch`, adds
  each quad's velocity (scroll_points, per player count) times the frame time to its texture coordinates and wraps them. Measured:
  s and t both +4.06 texels in 20 fields (12.2 texels a second, all four quads alike), so the clouds drift diagonally, mirrored
  in each quadrant.
- Colour: combiner c = T0 * SHADE, a = T0 * PRIM; shade (0, 0, 192), prim alpha 255: the clouds are the texture's blue times
  0.753, red and green 0; opaque. Blender IN*A + MEM*(1-A), z compare on, no z update (the 3D pills and balls drawn before them
  stay in front).

## Layer 2, over it: the picture (BACKGROUND_A + BACKGROUND_B)

- Textures: BACKGROUND_A (256 wide, at x 0) and BACKGROUND_B (64 wide, at x 256) of resource 54, together 320 x 220, stored
  bottom row first, loaded in 35 strips (28 of A, 7 of B: keys in screens_textures.json) sharing one 256-entry RGBA5551 palette
  (44 colours used). Drawn as texture rectangles, combiner T0 (colour and alpha), blender IN*A + MEM*(1-A), z compare on.
- Alpha: 1 bit. 5.3 % of the texels are transparent: exactly the circuit traces. The traces are holes: what shows in them is the
  moving glow of layer 1, so the traces shimmer as the clouds drift behind them. (The texels under the holes are light grey,
  189 189 189: never seen. That is why a picture of the decoded texels shows light traces where the game shows blue ones.)
- What is drawn, opaque:
  - a flat navy ground, 0 0 49;
  - a frame one texel wide around the whole picture, 0 0 74 (the corners 0 0 66 / 0 0 49);
  - the emblem in the middle: an embossed disc (the rim, the Rush logo engraved in it) shaded in blues from near black to
    16 24 148, light from the upper left; one-texel black grooves outline its parts, a few light blue bevel highlights, the
    shading quantised to the palette with some dithering;
  - small three-bar marks left and right of the disc and the stubs of the traces where they enter the disc.
- The traces: lines one texel wide (a few two), horizontal, vertical and at 45 degrees, ending in square pads of 2 or 3 texels;
  two of them end in rings (upper left and lower right, about 12 texels across).

## Nothing else moves

No palette animation, no colour cycling, no pulsing: the prim colour, the shade colour and the palette are the same in the three
frames. The only motion is layer 1's scroll. The pills, balls, title box, cursor and text are drawn by the menus over it.

## Widescreen before this work

High quality on a target wider than 4:3: `hle_backdrop.c` / `RHLEBackdrop.swift` found the background's draws (the strips that
tile the frame and the cloud quads under them), drew them alone into a 4:3 picture and stretched its edge band across each side,
blurred and darkened (to 0.50 .. 0.28): the sides were a blur.

## The redraw (tools/remaster/menubg.py)

- The picture is rebuilt as vector shapes (the traces as strokes and pads of constant width from their centre lines, the emblem's
  outline, grooves and highlights as curves traced from the texels) filled from smooth colour fields fitted to the texels, and
  rendered at 8x (2560 x 1760) with 16-bit float intermediates and dithered to 8 bits. Its alpha is the traces' coverage, so the
  glow still shows through them, antialiased.
- The glow texture is redrawn at 8x (512 x 512) as the band-limited periodic interpolation of the 64 x 64 original: it still
  tiles, the game still scrolls and mirrors it.
- Wider than 4:3, a wide picture (the same vector source drawn on a wider canvas, its traces continued sideways) covers the
  target at the target's height with the glow behind its holes: inside the 4:3 frame the game's own glow layer, outside it that
  layer mirrored about the frame's edges (which is how the four quads already mirror it), moving with it.
