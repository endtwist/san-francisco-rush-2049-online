"""tools/rebuild/oneframe_specs.py -- phase 1b: every building in the stretch, each read off its own N64 texture
(rebuild-assets/oneframe/phase1b/specs/<key>_reading.png, tools/rebuild/phase1b_sheets.py: the texture as the game lays it, row 0 at
the foot, mirrored at W across the period 0..2W), for tools/rebuild/oneframe_facade2.py.

Coordinates: x in texels across the mirrored period (0..2W; an element within 0..W stands twice, at x and at its mirror 2W - x; one
across W, once), rows from the foot (0..H).

  strips (across the whole face)
    ('cornice', r0, r1, depth[, opts])   a moulded cornice: top slab, cove, frieze, dentils, tapered brackets
    ('band', r0, r1, depth)              a belt course, plinth, sill course
  openings (cut out of the wall, recessed, with their unit and the room behind)
    ('win'|'door'|'garage'|'shop'|'louvre', x0, x1, r0, r1[, opts])
    ('arch', x0, x1, r0, r1, spring_row[, opts])   a round-headed window: its arch springs at spring_row
    ('void', x0, x1, r0, r1)             open (no wall, nothing behind: a truss's open web)
    opts: surround (a raised architrave, m), hood (a moulded hood over it, m deep), depth (its recess), mull (False: no mullions),
          mullx (mullions at these texel x), transom (a transom bar at this row), lit (True/False: always/never lit), dots (an
          office's points of light), room (False: no room behind), glazed / louvred / panelled / metal (a door's leaf)
  a canted bay
    ('bay', x0, xf0, xf1, x1, r0, r1, depth, storeys, bands[, opts])
        its back on the wall at x0..x1, its front at xf0..xf1, `depth` m out; from row r0 (its foot) to r1 (its cap); a window per
        face in each storey (rows), a panelled spandrel and a sill course in each band (rows); opts: corbel (the row its corbelled
        foot meets the wall: a bulging corbel and two scroll brackets under it), cap (False: no cap)
  relief (standing out of the wall, nothing cut)
    ('box'|'pilaster'|'frame'|'column', x0, x1, r0, r1, depth)
    ('panels', x0, x1, r0, r1, cols, rows, depth)   raised panels between joints at these texel columns and rows
    ('rivets', x0, x1, r0, r1, depth)    a rail of round rivet heads along the rows' middle
    ('quoins', x0, x1, r0, r1, depth, n) n rusticated blocks up the strip, alternately long and short
    ('frieze', x0, x1, r0, r1, depth)    a carved frieze: a band with a run of relief blocks and a bead under it
    ('glowband', x0, x1, r0, r1, depth[, opts])   a band lit from within (its colour the texels' own); opts taper: its underside
                                         slopes back to that share of its depth (a flared collar)
    ('lamp', x0, x1, r0, r1[, opts])     a wall lamp: housing and lit lens, and its light (opts power W, down: a downlight)
    ('beacon', x0, x1, r0, r1)           a small lit marker light
    ('signbox', x0, x1, r0, r1, depth)   a box sign lit from within (our own sign on it, the original's colours)
    ('signband', x0, x1, r0, r1, depth)  a shop's fascia sign (likewise)
    ('canopy', x0, x1, r0, r1, depth)    a flat canopy on two consoles     ('awning', x0, x1, r0, r1, depth)  a sloped canvas awning
    ('balcony', x0, x1, r0, r1, depth)   a steel balcony (a fire escape's landing): its deck at r0, its railing up to r1
    ('planter', x0, x1, r0, r1, depth)   a planter box with its shrubs
    ('strut', x0, x1, r0, r1, depth[, opts])   a steel diagonal from (x0, r1) to (x1, r0) (opts rising: from (x0, r0) to (x1, r1);
                                         w: its width in texels)
  per building: wall_px / trim_px (x0, x1, r0, r1) the texels its wall's and its trim's colours are sampled from (trim_pct: the
  trim's colour the texels' that percentile of lightness, for trim that is the texture's highlights), wall_tex / trim_tex (a CC0
  set and its tile, m), floors (the least linear lightness of wall and trim, so the lamps' wash shows a night-black wall)
"""

S_ = {'surround': 0.1, 'hood': 0.16}
NM = {'mull': False}
OFFICE = {'depth': 0.12, 'mull': False, 'dots': 4}

# The San Francisco canted-bay house (four colourways of one house type in the original: 24bf olive, 68a1 teal, 6eec dark green,
# c360 green): a garage at the foot between its jambs, a header beam over it; a canted bay through three storeys on a bulging
# corbel (rows 29-46), a window in each face of each storey, panelled spandrels between; a deep bracketed cornice.
BAY_HOUSE = [('garage', 4.5, 27.5, 2, 23), ('pilaster', 2, 4.5, 0, 25, 0.12), ('band', 23, 28, 0.16),
             ('bay', 4, 9, 23, 28, 46, 115, 0.8, [(48, 64), (73, 89), (97, 113)], [(64, 73), (89, 97)], {'corbel': 29}),
             ('cornice', 115, 128, 0.55)]
# (phase 1d: each face built as the whole house, oneframe_facade2.bay_house_face: its wall the face's full height behind the bays,
# its cornice along its top, one bay to each 4.6 m. Phase 1e: the trim in the texture's own trim tone (trim_from_tex: its lighter
# teal or green, at the value cream read at; it was cream, as b171), and the wall's own
# colour lifted to a value that reads under the street's light: the texture's walls are near-black, its trim highlights grey)
BAY_COLOURS = {'house': 'bay', 'wall_px': (0, 3, 44, 110), 'trim_px': (0, 32, 115, 128), 'trim_pct': 85,
               'wall_tex': ('distressed_painted_planks', 1.6), 'trim_tex': ('painted_plaster_wall', 2.0), 'floors': (0.035, 0.03),
               'trim_paint': (0.2, 0.185, 0.14), 'trim_from_tex': 0.07, 'garage_lift': 2.2}   # (lane 8: 0.19 -> 0.07, GL's dark trim)

# the Italianate fronts (50c6 teal, 7e86 maroon: one house type, each with its own openings), as phase 1 read them
ITAL = {'wall_px': (3, 5, 36, 94), 'trim_px': (0, 16, 116, 126), 'wall_tex': ('painted_plaster_wall', 2.5), 'trim_tex': ('concrete_wall_003', 2.0)}


def _tower(rows, shop_lit, glazed=True):
    """the glass towers with lit collars (8966 blue-violet, b380 violet): a lit entrance at the foot, lit collars (one flared) between
    bands of office glass, a cap. glazed False (b380, phase 1e: its texture is black between its violet bands -- no glazing, no
    entrance, no lit offices): the dark metal body between the bands"""
    (c1, g1, f1, g2, c3, g3, c4) = rows
    els = [('shop', 11, 21, 0, c1[0], {'lit': shop_lit, 'mull': False}), ('glowband', 9, 23, c1[0], c1[1], 0.22),
           ('win', 9, 23, g1[0], g1[1], OFFICE), ('glowband', f1[2], f1[3], f1[0], f1[1], 0.4, {'taper': 0.45}),
           ('win', 5, 27, g2[0], g2[1], OFFICE), ('glowband', 4, 28, c3[0], c3[1], 0.3),
           ('win', 4, 28, g3[0], g3[1], OFFICE), ('glowband', 4, 28, c4[0], c4[1], 0.3), ('band', c4[1], 128, 0.1)]
    return els if glazed else [e for e in els if e[0] not in ('shop', 'win')]


LIT_ROWS, DARK_ROWS = (97, 113), (48, 64)   # (the bay house texture's lit top-storey lights and its dark lowest-storey lights)


def flat_bays(els, lit_sides=True, lit_storeys=None):
    """(phase 1h lane 7) a bay house's bays as the game draws them: flat painted fronts, one row of windows per storey across the
    bay's front and its two side lights, a sill band between storeys -- no projecting box, corbel or roof slab, no room behind the
    pane (at field 1387 the projecting bays read as stepped blocks with black slabs, and the rooms' blue interiors as windows within
    windows; GL shows one flat brown front with a lit middle row). lit_storeys (lane 8): per storey from the foot, 'all' (front and
    side lights lit), 'front' (the front light lit, the side lights dark) or None (dark): the texture's lit or dark rows read for
    each, as GL lights B133 (one continuous lit row across the middle, the row above it partly lit)"""
    out = []
    for e in els:
        if e[0] != 'bay':
            out.append(e)
            continue
        xl0, xl1, xr0, xr1, r0, r1, depth, rows, spand = e[1:10]
        for k, row in enumerate(rows):
            a, b = row[:2]
            # (a storey refitted to the face (bay_house_face: (rows, the texture's own rows)) is lit from the texture's own rows)
            lr = {'lit_rows': tuple(row[2:4])} if len(row) >= 4 else {}
            ls = lr
            if lit_storeys is not None:
                p_ = lit_storeys[k] if k < len(lit_storeys) else None
                lr = {'lit_rows': LIT_ROWS if p_ in ('all', 'front') else DARK_ROWS}
                ls = {'lit_rows': LIT_ROWS if p_ == 'all' else DARK_ROWS}
            out.append(('win', xl1 + 0.6, xr0 - 0.6, a, b, dict({'surround': 0.06, 'room': False}, **lr)))
            if lit_sides:
                out.append(('win', xl0 + 0.5, xl1 - 0.4, a, b, dict({'surround': 0.04, 'room': False}, **ls)))
                out.append(('win', xr0 + 0.4, xr1 - 0.5, a, b, dict({'surround': 0.04, 'room': False}, **ls)))
        for a, b in spand:
            out.append(('band', a, b, 0.08))
    return out


STRUCT = {
    0x24bf94243e9083f5: dict(BAY_COLOURS, elements=BAY_HOUSE),
    0x68a115d02371b4ec: dict(BAY_COLOURS, elements=BAY_HOUSE),
    0x6eec96ecd6d79fea: dict(BAY_COLOURS, elements=BAY_HOUSE),
    # (phase 1h lane 7: B133 flat, as GL draws it at fields 1381-1387 -- one brown front, its windows in rows, no bay boxes)
    # (phase 1h lane 8: back on the bay-house path with its bays flat -- off it, only the foot tile (7.6 m, behind the chevron wall
    # at 1387) carried features and the 15 m above was a plain dark sheet; GL draws storeys of windows and cornices to the top)
    0xc360b1a8164d6808: dict(BAY_COLOURS, skip_prisms=True, flat_bays=True, elements=flat_bays(BAY_HOUSE),
                               lit_storeys=[None, None, None, 'all', 'front', None]),
    # blue house: a double entry door in a raised surround at the foot, a shallow canted bay through two storeys on a corbel, a tall
    # top-storey light in an architrave, a cornice
    0x8b8345bfae5d6daa: {
        'skip_prisms': True,
        'wall_mode': True,   # (phase 1h: its wall the texels' commonest navy (16,24,41), not the channel median's grey-blue (24,33,41))   # (phase 1d: its own narrow bay prisms in front of the front that carries the bay: built once)
        # (phase 1h: its trim read from the cornice and sill courses, rows 113-128 -- their greys (41-66) -- not x 8-10 / rows 36-62,
        # the bay's canted side in shadow, which painted every frame, sill and cap black: the "black-framed glass stack")
        'keep_contrast': True,   # (phase 1h lane 4: its trim kept 3x its wall's luminance, as the texels have it -- B107's black bays)
        'wall_px': (0, 6, 40, 90), 'trim_px': (0, 16, 113, 128), 'trim_pct': 70, 'wall_tex': ('painted_plaster_wall', 2.5), 'trim_tex': ('concrete_wall_003', 2.0),
        # (read again for phase 1b: the black columns at x 6-10 and 22-26 are the bay's canted sides in shadow, the black rows
        # 32-40 its corbel's underside; the bay rises through all three storeys to the cornice; its front lights at 11-21, its
        # side lights at 8-10 / 22-24 (lit in the middle storey); the entry below it between grey jambs at 10-12 / 21-23)
        # (phase 1h lane 6: the narrow lights between the bays, x 0-2 of each half period (the period's edge, 30-32 mirrored), in
        # each of the bay's three storeys -- the pack texture (64x128) draws them, lit in the middle storey's band with the bay: the
        # face read as two bays and a blank panel between where GL shows rows of windows right across B100)
        'elements': [('band', 0, 2, 0.12), ('pilaster', 9.5, 11.5, 0, 31, 0.1), ('door', 11.5, 21, 1, 30, {'entry': True, 'square': True}),
                     # (phase 1h lane 7: the bay flat -- flat_bays: B100 at field 1387 is one front with its windows in rows)
                     *flat_bays([('bay', 7, 10, 22, 25, 40, 121, 0.75, [(42, 62), (70, 90), (96, 118)], [(62, 70), (90, 96)], {'corbel': 32, 'lights': 2})]),
                     ('win', 0.3, 2.4, 42, 62, {'surround': 0.05, 'room': False}), ('win', 0.3, 2.4, 70, 90, {'surround': 0.05, 'room': False}),
                     ('win', 0.3, 2.4, 96, 118, {'surround': 0.05, 'room': False}),
                     ('cornice', 121, 128, 0.55)]},
    0x50c6bc2ae14c4b7e: dict(ITAL, elements=[
        ('garage', 3, 13, 2, 20), ('door', 15, 17, 2, 26, {'panelled': True}), ('band', 21, 29, 0.14),
        ('win', 6, 10, 40, 58, S_), ('win', 15, 17, 42, 56, {'surround': 0.06}), ('band', 62, 65, 0.1),
        ('win', 6, 10, 68, 88, S_), ('win', 15, 17, 72, 84, {'surround': 0.06}), ('band', 91, 94, 0.1),
        ('win', 6, 10, 98, 114, S_), ('win', 2, 3.5, 98, 114, {'surround': 0.05}), ('win', 12, 13.5, 98, 114, {'surround': 0.05}),
        ('cornice', 117, 128, 0.5)]),
    # (phase 1d: the maroon is its texels' commonest wall colour, not the painted black between; its blue held down so it reads the
    # texture's maroon under the night's blue sky light rather than magenta)
    # (phase 1h: GL draws it in 50c6's teal (oneframe_facade2.DRAWN_AS), so its colours are 50c6's: phase 1d's maroon wall_mode,
    # blue bias, floors and trim paint dropped)
    0x7e8693591d8c0e69: dict(ITAL, elements=[
        ('garage', 3, 12.5, 2, 20), ('door', 14.5, 17.5, 2, 28, {'panelled': True}), ('band', 21, 30, 0.14),
        ('win', 6, 10, 40, 60, S_), ('win', 1, 2, 46, 58), ('win', 15, 17, 44, 58, {'surround': 0.06}), ('band', 63, 66, 0.1),
        ('win', 6, 10, 70, 90, S_), ('win', 1, 2, 72, 86), ('win', 15, 17, 72, 84, {'surround': 0.06}), ('band', 93, 96, 0.1),
        ('win', 6, 10, 100, 114, S_), ('win', 11.5, 13, 100, 112, {'surround': 0.05}), ('win', 1, 2.5, 98, 114),
        ('cornice', 117, 128, 0.5)]),
    # navy modern block: a door at each end and a garage in the middle, a belt, two storeys of three-light groups each in a raised
    # frame, a narrow top-storey light at each end, a cornice
    0xb171acf1d4ecd7ed: {
        'wall_px': (0, 16, 32, 44), 'trim_px': (11, 16, 4, 20), 'wall_tex': ('painted_plaster_wall', 2.5), 'trim_tex': ('concrete_wall_003', 2.0),
        # (phase 1b: the doors at the ends are arched entries set back in the wall; the three-light groups each sit in a shallow
        # projecting box bay with its own sill, corbels under it and a small cornice on it)
        'elements': [('door', 2.5, 6.5, 2, 26, {'entry': True}), ('garage', 11, 21, 2, 24), ('band', 27, 32, 0.15),
                     ('bay', 7, 7.01, 24.99, 25, 44, 62, 0.35, [(46, 60)], [], {'corbel': 40, 'lights': 3}),
                     ('bay', 7, 7.01, 24.99, 25, 72, 92, 0.35, [(74, 90)], [], {'corbel': 68, 'lights': 3}),
                     ('win', 3, 6, 100, 116, {'surround': 0.08, 'hood': 0.12}), ('cornice', 118, 128, 0.55)]},
    # brown narrow row house: a garage at the foot, a deep brown surround through the two storeys over it (lit by its own sill
    # lights so it reads at night), a window in each storey with a hood, narrow lights beside, a cornice
    0x616cae9c6cfa6c27: {
        'wall_px': (0, 3, 40, 90), 'trim_px': (8, 10, 40, 90), 'wall_tex': ('painted_plaster_wall', 2.5), 'trim_tex': ('distressed_painted_planks', 1.2),
        'floors': (0.008, 0.06), 'wall_black': True,   # (its texture paints the wall black: kept so, phase 1f's night floor not applied)
        'elements': [('garage', 4, 28, 2, 24), ('pilaster', 2, 4, 0, 26, 0.12), ('band', 24, 28, 0.14), ('frame', 8, 24, 46, 118, 0.2),
                     ('win', 13, 19, 62, 80, {'hood': 0.14, 'surround': 0.08}), ('win', 2.5, 5.5, 52, 68, {'surround': 0.06}), ('band', 80, 84, 0.12),
                     ('win', 12.5, 19.5, 94, 112, {'hood': 0.14, 'surround': 0.08}), ('win', 2.5, 5.5, 94, 112, {'surround': 0.06}),
                     ('cornice', 118, 128, 0.5)]},
    # steel and glass bay (W 32): two round silver columns, between them a curtain wall of 2 x 4 dark panes in a metal grid,
    # metal bands at its head and foot
    0xcaff2b85daa39150: {
        # (phase 1d: the columns as wide as the texture paints them, half-round out of the wall, brushed aluminium; the pane
        # column at 17-31 only -- its mirror is the second column of panes; listing 33-47 as well built it twice)
        'wall_px': (16, 48, 10, 54), 'trim_px': (4, 12, 10, 54), 'wall_tex': ('metal_plate', 2.0), 'trim_tex': (None, 1.0), 'trim_metal': 0.7,
        'floors': (0.006, 0.25),
        'elements': [('column', 2, 14, 0, 64, 0.28), ('box', 15, 49, 59, 63, 0.12), ('box', 15, 49, 1, 5, 0.12)]
        + [('win', 17, 31, r0, r1, {'depth': 0.12, 'mull': False, 'lit': False, 'dots': 5}) for (r0, r1) in ((48, 58), (34, 46), (20, 32), (6, 18))]},
    0x1699839b604819b7: {'tower2049': True, 'ribbons': True, 'wall_tex': ('metal_plate', 2.0), 'trim_tex': ('concrete_wall_003', 2.0)},
    0xc8a00e26dcd6c4ae: {'tower2049': True, 'ribbons': True, 'wall_tex': ('metal_plate', 2.0), 'trim_tex': ('concrete_wall_003', 2.0)},
    0xb1989bd7fa0a3478: {'tower2049': True, 'ribbons': True, 'wall_tex': ('metal_plate', 2.0), 'trim_tex': ('concrete_wall_003', 2.0)},
    # a riveted steel hangar door (W 32, 15 m across, 14 m high): its rounded frame's piers and header standing out, the leaf between
    # them in riveted rails and raised panels, a lamp over it whose light pools on the leaf (the bright patch the original paints there)
    0xca5a7d5f82036f7f: {
        'wall_px': (8, 24, 14, 50), 'trim_px': (3, 8, 20, 50), 'wall_tex': ('metal_plate', 1.2), 'trim_tex': ('metal_plate', 0.8),
        'wall_metal': 0.0, 'trim_metal': 0.15, 'floors': (0.1, 0.1), 'wall_rough': 0.6,   # (lane 8: was 0.35 / 0.6 / 0.35 -- it mirrored the chevrons' yellow)
        'elements': [('pilaster', 3, 8, 2, 62, 0.24), ('box', 3, 61, 55, 62, 0.24), ('box', 3, 61, 2, 8, 0.16),
                     ('box', 8, 56, 11, 15, 0.07), ('box', 8, 56, 30, 34, 0.07), ('box', 8, 56, 50, 54, 0.09),
                     ('rivets', 8, 56, 12.5, 13.5, 0.03), ('rivets', 8, 56, 31.5, 32.5, 0.03), ('rivets', 8, 56, 51.5, 52.5, 0.03),
                     ('rivets', 3, 61, 58, 59, 0.03), ('rivets', 4, 7, 10, 60, 0.03),
                     ('panels', 9, 55, 15, 30, [9, 32, 55], [15, 30], 0.035), ('panels', 9, 55, 34, 50, [9, 32, 55], [34, 50], 0.035),
                     ('lamp', 28, 36, 51, 54, {'power': 4000, 'down': True})]},
    # grey ashlar wall: every course and joint as the texture lays them
    0xef430f485292ece9: {'ashlar': True, 'wall_px': (0, 32, 0, 32), 'trim_px': (0, 32, 0, 32), 'wall_tex': ('concrete_wall_003', 1.5), 'trim_tex': ('concrete_wall_003', 1.5)},

    # ---- new in phase 1b
    # brick tenement (W 16, 14.5 m high): a stone-framed pair of lights in each of two storeys, a steel fire-escape landing with its
    # railing at the upper pair, a brick belt, the top storey's low dark lights under a brick parapet with a centre pier
    0x34e389b39cea1786: {
        'wall_px': (0, 2, 50, 56), 'trim_px': (6, 8, 16, 40), 'wall_tex': ('brick_wall_10', 1.8), 'trim_tex': ('concrete_wall_003', 2.0),
        'elements': [('band', 0, 3, 0.1), ('win', 8, 15, 12, 44, {'surround': 0.12, 'hood': 0.12}), ('band', 46, 52, 0.08),
                     ('win', 8, 15, 56, 86, {'surround': 0.12}), ('balcony', 5, 27, 56, 72, 0.75), ('band', 86, 90, 0.1),
                     ('band', 94, 99, 0.12), ('win', 4, 15, 100, 111, {'mull': False}), ('band', 112, 114, 0.12),
                     ('pilaster', 15, 17, 114, 126, 0.12), ('band', 125, 128, 0.18)]},
    # orange-brick Italianate (W 16): a glazed double door under a canopy on consoles, a shallow box bay through two storeys over it,
    # white-framed side windows with hoods in each storey, white belts, a cornice and a parapet of piers with a raised centre panel
    0x475b8e987a092946: {
        'wall_px': (0, 2, 44, 60), 'trim_px': (2, 3, 44, 100), 'wall_tex': ('brick_wall_10', 1.6), 'trim_tex': ('painted_plaster_wall', 2.0),
        'elements': [('band', 6, 8, 0.12), ('win', 3, 8, 10, 30, {'surround': 0.1}), ('door', 12, 20, 8, 28, {'surround': 0.1, 'glazed': True}),
                     ('canopy', 10, 22, 28, 32, 0.6), ('band', 32, 36, 0.14),
                     ('bay', 10, 11, 21, 22, 36, 104, 0.5, [(42, 66), (76, 102)], [(66, 74)], {}),
                     ('win', 3, 8, 42, 66, S_), ('band', 66, 70, 0.1), ('win', 3, 8, 80, 102, S_),
                     ('cornice', 104, 114, 0.5), ('pilaster', 2, 3, 114, 126, 0.08), ('pilaster', 7, 8, 114, 126, 0.08),
                     ('box', 12, 20, 114, 127, 0.06), ('band', 126, 128, 0.12)]},
    # brick warehouse front (W 16, 4.3 m high, 1.1 m across a tile): a wide four-light window with a transom, a soldier-course lintel
    # and a recessed brick panel over it, a round-headed window above with its arch springing at row 98
    0x156624eac4ff1eed: {
        'wall_px': (0, 4, 60, 90), 'trim_px': (10, 11, 20, 46), 'wall_tex': ('brick_wall_10', 1.4), 'trim_tex': ('concrete_wall_003', 2.0),
        'elements': [('band', 3, 5, 0.06), ('win', 6, 26, 16, 48, {'mullx': [10.5, 21.5], 'transom': 37, 'surround': 0.05}),
                     ('band', 52, 56, 0.06), ('box', 8, 24, 58, 70, 0.03),
                     ('arch', 7, 25, 72, 118, 98, {'mullx': [10.5, 21.5], 'transom': 98})]},
    # the 2049 panel tower (W 16, 24 m high): metal panels between joints, a fin on the centre line, amber marker lights, a lit cap
    0x1c99297868e1bfb0: {'tower2049': True, 
        'wall_px': (2, 12, 10, 60), 'trim_px': (0, 32, 123, 128), 'wall_tex': ('metal_plate', 1.6), 'trim_tex': ('metal_plate', 1.0),
        'wall_metal': 0.5, 'trim_metal': 0.7,
        'elements': [('panels', 0, 32, 0, 122, [0, 8, 15, 17, 24, 32], [0, 24, 40, 66, 88, 104, 122], 0.04), ('pilaster', 15, 17, 0, 122, 0.1),
                     ('beacon', 0, 1.5, 65, 69), ('beacon', 15, 17, 65, 69), ('beacon', 0, 1.5, 103, 107), ('beacon', 15, 17, 103, 107),
                     ('beacon', 0, 1.5, 108, 112), ('beacon', 15, 17, 108, 112), ('glowband', 0, 32, 122, 128, 0.2)]},
    # the collared glass towers (W 16, 24 m high): lit entrance, lit collars (the third flared) between bands of office glass
    0x8966676b4b2d5701: {'tower2049': True, 'wall_px': (0, 3, 0, 120), 'trim_px': (0, 4, 40, 80), 'wall_tex': ('metal_plate', 1.6), 'trim_tex': ('metal_plate', 1.0),
                         'wall_metal': 0.5, 'trim_metal': 0.6, 'collar_hue_shift': 0.061, 'collar_sat': 0.36, 'collar_glass_sat': 0.2, 'office_dim': 0.25, 'collar_glow': 1.8,
                         # (phase 1f: the collars' emission set so the square-on crop's lit band measures the texture's own band:
                         # hue 240, saturation 0.21 -> ours 239.7 / 0.20; AgX and the glass turn the emission's hue back ~22 degrees)
                         # (lane 7: its entrance unlit -- the pack's art draws it a dark room with green lights (rows 0-24), GL dark
                         # with green at fields 1150-1162; lit, it read a white-hot door, 228 against GL's 104)
                         'elements': _tower(((24, 38), (38, 56), (56, 70, 5, 27), (70, 86), (86, 98), (98, 112), (112, 124)), False)},
    0xb38008d1b5954549: {'tower2049': True, 'wall_px': (0, 3, 0, 120), 'trim_px': (0, 4, 40, 80), 'wall_tex': ('metal_plate', 1.6), 'trim_tex': ('metal_plate', 1.0),
                         'wall_metal': 0.5, 'trim_metal': 0.6, 'floors': (0.01, 0.01), 'metal_floor': 0.012,
                         'collar_hue_shift': 0.072, 'collar_sat': 0.8, 'collar_glow': 0.8,
                         # (phase 1f: measured, the texture's lit band hue 237.6, saturation 0.57 -> ours 236.9 / 0.53)
                         'elements': _tower(((28, 40), (40, 56), (56, 72, 6, 26), (72, 86), (86, 98), (98, 114), (114, 124)), False, glazed=False)},
    # white modern block (W 16): a shop window at the street, two storeys of frosted lit glazing in a grey frame, a cornice
    0xde80b2529910de6e: {
        'wall_px': (0, 2, 20, 60), 'trim_px': (3, 4, 20, 56), 'wall_tex': ('painted_plaster_wall', 2.5), 'trim_tex': ('concrete_wall_003', 2.0),
        'elements': [('shop', 4, 28, 3, 17, {'mullx': [16]}), ('frame', 3, 29, 19, 58, 0.1),
                     ('win', 4.5, 27.5, 21, 38, {'mullx': [10, 16, 22], 'lit': True}), ('band', 38, 40, 0.08),
                     ('win', 4.5, 27.5, 40, 56, {'mullx': [10, 16, 22], 'lit': True}), ('cornice', 58, 64, 0.25)]},
    # grey stone wall (W 32, 18.5 m high): large flat stones between joints, two string courses, a cornice
    0x33e8f37f8cd3c0bd: {
        'wall_px': (10, 28, 10, 40), 'trim_px': (0, 64, 50, 53), 'wall_tex': ('concrete_wall_003', 2.0), 'trim_tex': ('concrete_wall_003', 1.5), 'streaks': 0.4,
        'elements': [('panels', 0, 64, 0, 50, [0, 8, 30, 34, 56, 64], [0, 25, 50], 0.03), ('band', 50, 53, 0.08), ('band', 56, 58, 0.06),
                     ('cornice', 59, 64, 0.25)]},
    # a row of shops (W 32, 21 m a tile): a stall riser, one long lit display window in eight lights, a red fascia, a cornice
    0x558c7b82e4ff1c39: {
        'wall_px': (0, 64, 57, 63), 'trim_px': (0, 64, 49, 55), 'wall_tex': ('metal_plate', 1.5), 'trim_tex': ('painted_plaster_wall', 2.0),
        'wall_metal': 0.4,
        'elements': [('box', 0, 64, 1, 15, 0.05), ('shop', 1, 63, 17, 48, {'mullx': [8, 16, 24, 32, 40, 48, 56], 'lit': True}),
                     ('box', 0, 64, 48, 56, 0.25), ('cornice', 56, 64, 0.3)]},
    # a stone doorway (W 32): rusticated quoins and plain pilasters each side, a louvred double door, a carved frieze over it
    0x7b174686383bb3c1: {
        'wall_px': (0, 8, 0, 48), 'trim_px': (8, 15, 0, 48), 'wall_tex': ('concrete_wall_003', 1.5), 'trim_tex': ('painted_plaster_wall', 2.0),
        'elements': [('quoins', 0, 8, 0, 50, 0.08, 8), ('pilaster', 8, 15, 0, 50, 0.12), ('door', 16, 48, 0, 48, {'louvred': True, 'surround': 0.06}),
                     ('frieze', 0, 64, 50, 62, 0.12), ('cornice', 62, 64, 0.18)]},
    # timber front (W 32): a big lit centre window over a panelled double door between heavy posts, two-light side windows in two
    # storeys, vents, a cornice and the deep eaves
    0xbc6855d03364f3f7: {
        'wall_px': (0, 6, 30, 50), 'trim_px': (0, 64, 56, 64), 'wall_tex': ('distressed_painted_planks', 1.4), 'trim_tex': ('distressed_painted_planks', 1.0),
        'elements': [('pilaster', 15, 18, 0, 52, 0.2), ('win', 19, 45, 26, 50, {'mullx': [32], 'surround': 0.08}),
                     ('door', 21, 43, 1, 23, {'panelled': True}), ('win', 6, 15, 30, 46, {'mullx': [10.5], 'surround': 0.06}),
                     ('win', 6, 15, 3, 20, {'mullx': [10.5], 'transom': 17, 'surround': 0.06}), ('box', 0, 5, 22, 28, 0.08),
                     ('cornice', 50, 56, 0.3), ('cornice', 56, 64, 0.45)]},
    # a stained concrete wall (W 32): board-formed panels, a coping
    # (phase 1b, the owner's note: plain cast concrete in the texture's cool grey, pour lines every 1.2 m, long runoff streaks from
    # under its cornice; the cornice band near-black brown as the texture has it, its dentils reading the band's repeated motif)
    0xd086f93477b1c34c: {
        'wall_px': (0, 64, 10, 45), 'trim_px': (0, 64, 54, 62), 'wall_tex': ('concrete_wall_003', 2.0), 'trim_tex': ('concrete_wall_003', 1.5),
        # (phase 1d: the band near-black as the texture shows it, matte so the sky does not grey it; the runoff dark and long from
        # under the band, each streak fading down at its own length)
        'streaks': 1.0, 'pour': 1.2, 'streak_fade': True, 'trim_paint': (0.014, 0.012, 0.011), 'trim_rough': 0.85,
        # (phase 1d, the owner: the original's band is a flat dark band, not a moulded cornice: a flush band, 3 cm proud)
        'elements': [('box', 0, 64, 50, 64, 0.03)]},
    # sandstone block (W 32, 10 m high): a door, hooded windows in two storeys, pilasters, a parapet cornice
    0x108981149ead6a27: {
        'wall_px': (0, 4, 0, 10), 'trim_px': (20, 22, 0, 28), 'wall_tex': ('beige_wall_001', 2.0), 'trim_tex': ('beige_wall_001', 1.5),
        'elements': [('door', 24, 41, 0, 16, {'entry': True}), ('win', 4, 18, 11, 16, {'hood': 0.1}), ('win', 4, 18, 22, 27, {'hood': 0.1}),
                     ('win', 25, 39, 22, 27, {'hood': 0.1}), ('pilaster', 20, 22, 0, 28, 0.1), ('cornice', 28, 32, 0.25)]},
    # a shop (W 32): piers each side, lit display windows over stall risers, glazed doors, a striped awning, a lit fascia sign, lamps
    0x1051d2cd5726850a: {
        'wall_px': (0, 6, 10, 50), 'trim_px': (0, 6, 52, 60), 'wall_tex': ('painted_plaster_wall', 2.0), 'trim_tex': ('metal_plate', 1.0),
        'elements': [('pilaster', 0, 6, 0, 58, 0.12), ('box', 6, 25, 1, 12, 0.05), ('shop', 6, 25, 12, 32, {'lit': True}),
                     ('door', 26, 38, 0, 32, {'glazed': True, 'lit': True}), ('awning', 5, 59, 34, 50, 0.9), ('signband', 6, 58, 50, 58, 0.15),
                     ('lamp', 24, 28, 59, 62, {'power': 25}), ('cornice', 58, 64, 0.2)]},
    # a corner shop (W 32): a steel double door, a lit box sign over it, lit upper lights at the ends, a cornice
    0x2c834e2e79643014: {
        'wall_px': (16, 22, 20, 36), 'trim_px': (20, 44, 40, 50), 'wall_tex': ('painted_plaster_wall', 2.0), 'trim_tex': ('metal_plate', 1.0),
        'floors': (0.01, 0.02),
        # (phase 1d: the graffiti each side of the door, the original's own mural art -- its texels, upscaled cleanly -- painted on the
        # wall, x 0-16 rows 0-40 and its mirror)
        'elements': [('door', 22, 42, 0, 20, {'metal': True}), ('signbox', 20, 44, 37, 52, 0.35), ('win', 0, 10, 42, 54, {'lit': True}),
                     ('mural', 0, 16, 0, 40, 0.012),
                     ('cornice', 56, 64, 0.2)]},
    # a 2049 shopfront (W 32): lit glazed doors with a lamp over them, lit windows over vent grilles, pilasters, a canopy edge,
    # panels above
    0xea1640eaf3aaad87: {
        'wall_px': (0, 64, 48, 60), 'trim_px': (21, 23, 0, 44), 'wall_tex': ('metal_plate', 1.4), 'trim_tex': ('metal_plate', 1.0), 'wall_metal': 0.4,
        'elements': [('door', 24, 40, 0, 36, {'glazed': True, 'lit': True}), ('lamp', 28, 36, 37, 42, {'power': 30}),
                     ('win', 5, 17, 11, 33, {'surround': 0.06, 'lit': True}), ('louvre', 5, 17, 1, 10), ('pilaster', 21, 23, 0, 44, 0.08),
                     ('pilaster', 2, 4, 0, 44, 0.08), ('band', 44, 47, 0.3), ('panels', 0, 64, 47, 62, [0, 16, 32, 48, 64], [47, 62], 0.03),
                     ('cornice', 62, 64, 0.15)]},
    # a timber door (W 16, its two halves on two pieces): a brass-framed lit glazed panel, brass pull bars, a threshold
    0x1dc520157b154ac9: {
        'wall_px': (6, 26, 10, 34), 'trim_px': (6, 26, 36, 38), 'wall_tex': ('black_painted_planks', 0.8), 'trim_tex': ('metal_plate', 0.6), 'trim_metal': 0.9,
        'elements': [('frame', 2, 30, 6, 63, 0.06), ('win', 6, 26, 36, 60, {'surround': 0.05, 'mull': False, 'lit': True}),
                     ('box', 2, 4, 14, 48, 0.07), ('box', 0, 32, 0, 6, 0.04)]},
    # the door's brass jamb strips (W 8): two pull bars on their brackets
    0xe68f54a0b9b36b64: {
        'wall_px': (0, 16, 52, 64), 'trim_px': (3, 5, 14, 48), 'wall_tex': ('metal_plate', 0.5), 'trim_tex': ('metal_plate', 0.5), 'wall_metal': 0.8, 'trim_metal': 0.9,
        'elements': [('box', 3, 5, 12, 50, 0.05), ('box', 2, 6, 10, 12, 0.06), ('box', 2, 6, 50, 52, 0.06)]},
    # a glass pavilion (W 32): lit blue glazing in a green frame, a centre mullion pier, a planter of shrubs at its foot, a yellow
    # fascia, a coping
    0x97bdff802d14fbb9: {
        'wall_px': (0, 2, 6, 26), 'trim_px': (0, 64, 27, 29), 'wall_tex': ('metal_plate', 1.0), 'trim_tex': ('painted_plaster_wall', 2.0), 'wall_metal': 0.3,
        # (phase 1d: the pieces are the original's own pleated wall -- leaning glazed panels folded in a zig-zag, between them 5fd4's
        # green panels, along two long rows (phase1d/origviews/pavilion_*): each face its glazing in the texture's blue, in a green
        # frame, no room behind it (the glass reads as the texture paints it, lit blue), its planter at the foot, its fascia)
        'glass_px': (4, 28, 8, 24),
        'elements': [('win', 2, 30, 6, 26, {'mull': False, 'lit': False, 'room': False}), ('pilaster', 30, 34, 6, 26, 0.05), ('planter', 0, 64, 0, 6, 0.5),
                     ('band', 26, 29, 0.12), ('cornice', 29, 32, 0.15)]},
    # a kiosk's frieze strip (W 16, 0.5 m high): a gold-rimmed red panel, a run of small blind arches over it
    0xbf48d77a5c9392c4: {
        'wall_px': (0, 32, 60, 64), 'trim_px': (2, 30, 14, 28), 'wall_tex': ('painted_plaster_wall', 1.0), 'trim_tex': ('painted_plaster_wall', 1.0),
        'elements': [('box', 0, 32, 0, 8, 0.02), ('box', 2, 30, 10, 30, 0.03), ('box', 3, 29, 12, 28, 0.05),
                     ('win', 3, 7, 36, 60, {'mull': False, 'room': False}), ('win', 11, 15, 36, 60, {'mull': False, 'room': False})]},
    # a steel truss (W 32): a riveted plate at the foot, chords, the V of its diagonals, its open web, a lamp cluster at the centre
    # (phase 1d: eb43 is the start banner's floating rockets, a game object (identify/eb43...md, common.is_game_object): its pod pieces
    # are not rebuilt. Its four flat venue pieces lie flat and are not built either (KEEP_ORIGINAL). truss_face stays unused)
    0xeb435b555fabb81c: {
        'truss': True, 'floors': (0.02, 0.18),
        'wall_px': (0, 64, 2, 14), 'trim_px': (8, 20, 30, 50), 'wall_tex': ('metal_plate', 1.0), 'trim_tex': ('metal_plate', 0.8), 'wall_metal': 0.6, 'trim_metal': 0.5,
        'elements': [('void', 0, 64, 22, 56), ('box', 0, 64, 17, 22, 0.12), ('box', 0, 64, 56, 61, 0.12), ('strut', 6, 22, 22, 58, 0.14, {'w': 4}),
                     ('box', 24, 40, 26, 38, 0.1), ('beacon', 26, 30, 28, 32), ('beacon', 34, 38, 28, 32), ('rivets', 0, 64, 15, 16, 0.02)]},
}
