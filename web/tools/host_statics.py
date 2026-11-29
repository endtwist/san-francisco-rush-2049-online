#!/usr/bin/env python3
"""web/tools/host_statics.py -- the browser app's host statics, from its link map (web/build.sh app).

  host_statics.py rush2049.map rush2049.host_statics.json

An online match snapshot of the browser app holds the game's statics and leaves out the host's: SDL, the renderer
(Rush2049-Win/src/hle*.c, gl.c, overlay.c), the game session (game.c), the page glue (web/src), the C library, zlib and the
rest of Emscripten's system libraries. A rollback then writes back only the game's state, never a renderer's, SDL's or the
audio output's (web/README.md "Online match").

The game is the game library (libgamecore_app.a) and the bridge objects that hold machine state (GAME_OBJECTS below); every
other input of the data segments (.rodata, .data, .bss, .tdata) is the host's. Adjacent host chunks, and the alignment padding
between them, merge into one range. The read-only data (.rodata, the game's included) is left out too: nothing writes it, so a
snapshot need not copy it at every save. The output is {"ranges": [[start, end], ...], "bytes": N, "game_bytes": M}.
"""
import json
import os
import re
import sys

# the bridge's objects that are game state (the rest of the bridge's statics are its view regions, gcb_view_regions)
GAME_OBJECTS = {'gcb.o', 'gcb_match.o', 'gcb_online_match.o', 'program_heap.o', 'fiber_emscripten.o'}
GAME_LIBRARY = 'libgamecore_app.a('
DATA_SEGMENTS = ('.rodata', '.data', '.bss', '.tdata', '.init_array')

LINE = re.compile(r'^\s*([0-9a-f]+|-)\s+([0-9a-f]+)\s+([0-9a-f]+)\s(.*)$')


def is_game(input_name):
    path = input_name.rsplit(':(', 1)[0]
    if GAME_LIBRARY in path:
        return True
    return os.path.basename(path) in GAME_OBJECTS


def chunks(map_path):
    """(start, end, kept) for every input chunk of the data segments, in address order: kept = the game's writable statics."""
    out = []
    segment = None
    with open(map_path) as f:
        for raw in f:
            m = LINE.match(raw.rstrip('\n'))
            if not m or m.group(1) == '-':
                if m and m.group(1) == '-':
                    segment = None
                continue
            addr, size, rest = int(m.group(1), 16), int(m.group(3), 16), m.group(4)
            depth = len(rest) - len(rest.lstrip(' '))
            name = rest.strip()
            if depth <= 1:                                  # an output segment: ".data", ".bss", ...
                segment = name if name.startswith(DATA_SEGMENTS) else None
            elif segment and ':(' in name and size > 0:     # an input chunk of that segment (symbol lines carry no ':(')
                # the read-only data is left out with the host's: nothing writes it, so a snapshot need not copy it
                out.append((addr, addr + size, is_game(name) and not segment.startswith('.rodata')))
    out.sort()
    return out


def host_ranges(parts):
    """Merge the host chunks: consecutive host chunks (with only padding between them) become one range; a game chunk ends it."""
    ranges = []
    open_range = False
    for start, end, game in parts:
        if game:
            open_range = False
        elif open_range:
            ranges[-1][1] = max(ranges[-1][1], end)
        else:
            ranges.append([start, end])
            open_range = True
    return ranges


def main():
    if len(sys.argv) != 3:
        print(__doc__)
        return 2
    parts = chunks(sys.argv[1])
    if not parts:
        print('host_statics: no data segments in the map', file=sys.stderr)
        return 1
    if not any(g for _, _, g in parts):
        print('host_statics: no game chunks in the map (is the game library linked?)', file=sys.stderr)
        return 1
    ranges = host_ranges(parts)
    host = sum(e - s for s, e in ranges)
    game = sum(e - s for s, e, g in parts if g)
    with open(sys.argv[2], 'w') as f:
        json.dump({'ranges': ranges, 'bytes': host, 'game_bytes': game}, f)
    print(f'[web] app: host statics {len(ranges)} ranges, {host} bytes (game statics {game} bytes) -> {os.path.basename(sys.argv[2])}')
    return 0


if __name__ == '__main__':
    sys.exit(main())
