#!/usr/bin/env python3
"""The "screens" target set of the texture pack: the textures the menus, title and attract screens, the Controller Pak and
ONLINE screens and the race, battle, stunt and split-screen HUDs draw, which are in none of the venue texture tables.

  screens.py capture --build GC_BUILD_DIR --work DIR     -> tools/content/screens/screens_textures.json + textures/<KEY>.png

Each line of screens.txt names a screen, the runner script that reaches it and the field it is on screen. capture runs the
headless runner (tools/playable/run --frame-dump-at) once per script, at each screen's field and at two later ones
(STABILITY_OFFSETS), reads each frame's display list with rdl_dump and keeps per screen the texture keys that:
  - are in no venue table, mip list or flipbook group (tools/content/meshes: texpack's own targets),
  - are not a font page (tools/remaster/fonts.py redraws those),
  - are drawn in any of the frames. Keys that come and go are grouped into flipbooks (flipbooks()); texpack maps a
    flipbook only whole: every frame matched, none missing between the frames seen.
'@dense' screens (the effects) are dumped every other field for 1.5 s, to see more of each flipbook's frames.
The texels of each key (rdl_dump's decode, the same as the renderer's) go to tools/content/screens/textures. Those are
the N64's own textures, extracted like Rush2049-Mac/Resources: no disc data. The runner needs no ROM.
"""
import argparse, glob, json, os, re, shutil, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..', '..'))
MANIFEST = os.path.join(HERE, 'screens.txt')
SCREENS_DIR = os.path.join(ROOT, 'tools', 'content', 'screens')
TABLE = os.path.join(SCREENS_DIR, 'screens_textures.json')
TEXTURES = os.path.join(SCREENS_DIR, 'textures')
MESHES = os.path.join(ROOT, 'tools', 'content', 'meshes')
SCRIPTS = os.path.join(ROOT, 'tools', 'playable', 'scripts')
STABILITY_OFFSETS = (0, 6, 15)    # fields after a screen's own at which it is dumped again
DENSE_OFFSETS = tuple(range(0, 48, 2))   # '@dense' screens (effects): every other field for 1.5 s, to see flipbook frames
FLIPBOOK_WINDOW = 0x10000          # bytes: the frames of one flipbook lie this close together in memory


def manifest():
    """[(screen, script path relative to tools/playable/scripts, field, [runner flags])] in file order."""
    out = []
    for line in open(MANIFEST):
        line = line.split('#', 1)[0].split()
        if line:
            out.append((line[0], line[1], int(line[2]), line[3:]))
    return out


def venue_keys():
    """Every key texpack's venues cover: their texture tables, mip tiles, flipbook groups and aliases."""
    keys = set()
    for p in glob.glob(os.path.join(MESHES, '*_textures.json')):
        for k, row in json.load(open(p)).items():
            keys.add(k)
            keys.update(m for m in (row.get('mips') or []) if m)
    for p in glob.glob(os.path.join(MESHES, '*_aliases.json')):
        a = json.load(open(p))
        for g in a.get('groups', {}).values():
            keys.update(g.get('keys', []))
        for k, v in a.get('aliases', {}).items():
            keys.update((k, v))
    return keys


def font_page_keys():
    sys.path.insert(0, os.path.join(ROOT, 'tools', 'remaster'))
    import fonts
    return set(p.key for _, res, _ in fonts.SLOTS for p in fonts.n64_pages(res))


def frame_keys(frame_json, info=None):
    """{key: draw kinds} of one rdl_dump frame: 0 triangles, 1 texture rectangles, 2 fills. info, when given, collects
    {key: (w, h, fmt, siz, source address)} of the frame's textures."""
    d = json.load(open(frame_json))
    keys = [t['key'] for t in d['textures']]
    if info is not None:
        for t in d['textures']:
            info.setdefault(t['key'], (t['w'], t['h'], t['fmt'], t['siz'], int(t.get('src') or '0', 16)))
    out = {}
    for dr in d['draws']:
        for i in dr.get('tex', []):
            if 0 <= i < len(keys):
                out.setdefault(keys[i], set()).add(dr['kind'])
    return out


def flipbooks(transient, info):
    """The flipbooks among the keys that come and go: keys of one texture shape whose texels lie within FLIPBOOK_WINDOW
    of each other in memory (the frames of an animation are loaded together), in memory order. Each is
    {'keys': [...], 'stride': bytes between frames or 0, 'complete': whether the frames seen leave no gap}: frames
    the dumps did not catch between two they did show as a gap, and texpack then leaves the whole flipbook alone."""
    by_shape = {}
    for k in transient:
        if k in info:
            by_shape.setdefault(info[k][:4], []).append((info[k][4], k))
    out = []
    for shape, members in sorted(by_shape.items()):
        members.sort()
        group = [members[0]]
        for m in members[1:] + [None]:
            if m is not None and m[0] - group[-1][0] <= FLIPBOOK_WINDOW:
                group.append(m)
                continue
            addrs = [a for a, _ in group]
            steps = sorted(set(b - a for a, b in zip(addrs, addrs[1:])))
            stride = steps[0] if steps else 0
            complete = len(group) > 1 and stride > 0 and all(x % stride == 0 for x in steps) and \
                (addrs[-1] - addrs[0]) // stride + 1 == len(group)
            if len(group) > 1:   # one key alone that comes and goes (a blinking part) is no flipbook
                out.append({'keys': [k for _, k in group], 'stride': stride, 'complete': complete})
            group = [m] if m is not None else []
    return out


def split_stable(per_frame, skip):
    """(keys drawn in every frame of a screen, keys drawn in only some of them), both without `skip`."""
    seen = set().union(*per_frame) - skip
    stable = set.intersection(*(set(f) for f in per_frame)) - skip
    return stable, seen - stable


def cmd_capture(args):
    runner = os.path.join(ROOT, 'tools', 'playable', 'run')
    rdl_dump = os.path.join(args.build, 'render', 'rdl_dump')
    if not os.path.exists(rdl_dump):
        subprocess.run(['make', '-s', '-C', os.path.join(ROOT, 'game', 'render'), 'BUILD=' + os.path.join(args.build, 'render')],
                       check=True)
    resources = os.path.join(ROOT, 'Rush2049-Mac', 'Resources')
    env = dict(os.environ, GC_BUILD_DIR=args.build)
    os.makedirs(args.work, exist_ok=True)
    by_script = {}
    offsets = {}
    for screen, script, field, flags in manifest():
        offsets[screen] = DENSE_OFFSETS if '@dense' in flags else STABILITY_OFFSETS
        flags = [f for f in flags if f != '@dense']
        by_script.setdefault((script, tuple(flags)), []).append((screen, field))
    frames = {}   # screen -> [frame dir]
    for (script, flags), shots in sorted(by_script.items()):
        name = re.sub(r'[^A-Za-z0-9]+', '_', script[:-4])
        cmd = [runner, '--resources', resources, *flags, '--script', os.path.join(SCRIPTS, script), '--name', name,
               '--fields', str(max(f + max(offsets[s]) for s, f in shots) + 2)]
        for screen, field in shots:
            for k in offsets[screen]:
                cmd += ['--frame-dump-at', str(field + k), os.path.join(args.work, '%s_%d.bin' % (screen, k))]
        log = os.path.join(args.work, name + '.log')
        with open(log, 'w') as f:
            subprocess.run(cmd, env=env, stdout=f, stderr=subprocess.STDOUT, timeout=args.timeout, check=True)
        for screen, field in shots:
            for k in offsets[screen]:
                b = os.path.join(args.work, '%s_%d.bin' % (screen, k))
                if not os.path.exists(b):
                    sys.exit('screens: %s: no frame at field %d (%s)' % (screen, field + k, log))
                d = b[:-4] + '_dl'
                shutil.rmtree(d, ignore_errors=True)
                subprocess.run([rdl_dump, b, '--task', '0', '--out', d, '-q'], check=True, stdout=subprocess.DEVNULL,
                               timeout=args.timeout)
                os.remove(b)
                frames.setdefault(screen, []).append(d)
        print('[screens] %s: %s' % (script, ' '.join(s for s, _ in shots)), flush=True)
    skip = venue_keys() | font_page_keys()
    table, transient, info = {}, set(), {}
    for screen, _, _, _ in manifest():
        per_frame = [frame_keys(os.path.join(d, 'frame.json'), info) for d in frames[screen]]
        stable, coming_and_going = split_stable(per_frame, skip)
        transient |= coming_and_going
        for k in sorted(stable | coming_and_going):
            first = next(i for i, f in enumerate(per_frame) if k in f)
            src = os.path.join(frames[screen][first], 'tex', k + '.png')
            if not os.path.exists(src):
                continue
            row = table.setdefault(k, {'screens': [], 'kinds': []})
            row['screens'].append(screen)
            row['kinds'] = sorted(set(row['kinds']) | per_frame[first][k])
            row['_src'] = src
    books = flipbooks(transient & set(table), info)
    os.makedirs(TEXTURES, exist_ok=True)
    for f in glob.glob(os.path.join(TEXTURES, '*.png')):
        os.remove(f)
    from PIL import Image
    for k, row in table.items():
        shutil.copyfile(row.pop('_src'), os.path.join(TEXTURES, k + '.png'))
        with Image.open(os.path.join(TEXTURES, k + '.png')) as im:
            row['w'], row['h'] = im.size
    out = {'screens': [s for s, _, _, _ in manifest()], 'textures': dict(sorted(table.items())), 'flipbooks': books}
    with open(TABLE, 'w') as f:
        json.dump(out, f, indent=1, sort_keys=True)
    print('[screens] %d keys, %d flipbooks (%d complete, %d keys in them) -> %s' % (
        len(table), len(books), sum(b['complete'] for b in books), sum(len(b['keys']) for b in books), TABLE), flush=True)


def table():
    """The committed screens table (capture writes it): {'screens': [...], 'textures': {key: row}, 'flipbooks': [...]}."""
    return json.load(open(TABLE)) if os.path.exists(TABLE) else {'screens': [], 'textures': {}, 'flipbooks': []}


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    sub = ap.add_subparsers(dest='cmd', required=True)
    c = sub.add_parser('capture')
    c.add_argument('--build', required=True, help='GC_BUILD_DIR of the runner (tools/playable/run)')
    c.add_argument('--work', required=True, help='scratch folder for the frame dumps')
    c.add_argument('--timeout', type=int, default=900)
    args = ap.parse_args()
    {'capture': cmd_capture}[args.cmd](args)


if __name__ == '__main__':
    main()
