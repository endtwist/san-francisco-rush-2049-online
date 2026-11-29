#!/usr/bin/env python3
"""tools/refactor/gram.py — G-ram: identical RDRAM, every field.

Builds the headless runner (tools/playable/run) from a BASE and a HEAD tree, plays the same deterministic
sessions on both and compares a hash of the whole 8 MB RDRAM mirror and of the scratch region (the shadow
stacks) at every VI field (run.c --ram-hash). On the first mismatch it replays both sessions to that field,
dumps both images (run.c --ram-dump-at) and prints the differing address ranges with the names it can attach.

  tools/refactor/gram.py                          base = game/ at the merge base of HEAD and main, head = game/ (the working
                                                  tree), every session
  tools/refactor/gram.py --base-rev REV           base = game/ at that git revision
  tools/refactor/gram.py --determinism            the HEAD tree against itself (two runs of one runner)
  tools/refactor/gram.py --base X --head Y        trees: names under the repo root or paths (a scratch tree
                                                  must sit in a stand-in repo root: see --selftest)
  tools/refactor/gram.py --only race,ghost        only these sessions (names as in the table)
  tools/refactor/gram.py --sets modes,pak         only these session sets (modes, playthru, pak, features)
  -j N  sessions in parallel (default 5; each session runs its two runs one after the other)
  --selftest  identical trees pass; a copy with one behaviour byte changed is caught at the right field
  --native-head  the G-ram adapter of the native state (game/native/n64_ser.c): the HEAD runs hash the image that the native
                 serializer composes from the native state (run.c --native-image) instead of the direct image, so PASS says
                 serializer path == direct path on every field; the line of each session also reports the native counters
  --scan         with --native-head: every divergence of a session in one pass, not only the first: each page of the image both lists leave
                 out is compared at every field, the pages where a difference starts are written on both sides, and the report names the words

Sessions (the existing gate scripts, same arguments as their gates):
  modes     tools/playable/scripts/*.txt                 (`tools/playable/run --modes`; `# fields N`, else 1800)
  playthru  tools/playable/scripts/playthru/*.txt        (tools/playable/playthru_gate.sh; else 40000)
  pak       tools/playable/scripts/pak/*.txt, --pak-env  (tools/gate/pak.sh; its field counts)
  features  tools/playable/scripts/features/*.txt        (not in the default sets; `# fields N`, else 6000)
Session names: modes as the script, playthru pt_<script>, pak pak_<script>, features ft_<script> (modes and playthru both have a stunt).
Exit 0 iff every session has identical hashes on every field and both runs ended the same way.
Work dir: $TMPDIR/gram (or --work): runners in build-<tree>/, per-session hashes, logs and dumps in out/.
"""
import argparse, bisect, concurrent.futures as cf, os, re, shutil, subprocess, sys, tempfile, time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '../..'))
PLAY = os.path.join(ROOT, 'tools/playable')
PAK_FIELDS = {'boot2': 2500, 'rumble': 6000, 'hotplug': 8000, 'ghost': 60000, 'create': 4000, 'erase': 6000, 'pakerr': 5000}   # tools/gate/pak.sh
RDRAM, SCRATCH = 0x800000, 0x40000
EXCLUSIONS = os.path.join(HERE, 'gram_native_exclusions.tsv')   # --native-head: state the native build does not have (see the file)


def fields_of(path, default):
    m = re.search(r'^#\s*fields\s+(\d+)', open(path).read(), re.M)
    return int(m.group(1)) if m else default


def sessions(sets):
    out = []
    if 'modes' in sets:
        for f in sorted(os.listdir(os.path.join(PLAY, 'scripts'))):
            if f.endswith('.txt'):
                p = os.path.join(PLAY, 'scripts', f)
                out.append(('modes', f[:-4], ['--script', p, '--name', f[:-4], '--fields', str(fields_of(p, 1800))]))
    if 'playthru' in sets:
        for f in sorted(os.listdir(os.path.join(PLAY, 'scripts/playthru'))):
            if f.endswith('.txt'):
                p = os.path.join(PLAY, 'scripts/playthru', f)
                out.append(('playthru', 'pt_' + f[:-4], ['--script', p, '--name', f[:-4], '--fields', str(fields_of(p, 40000))]))
    if 'mem4' in sets:      # sessions on a console without the Expansion Pak ("# mem 4"): the base revision's runner has no 4 MB option, so no gate set holds them
        for f in sorted(os.listdir(os.path.join(PLAY, 'scripts/mem4'))):
            if f.endswith('.txt'):
                p = os.path.join(PLAY, 'scripts/mem4', f)
                out.append(('mem4', f[:-4], ['--script', p, '--name', f[:-4], '--fields', str(fields_of(p, 1800))]))
    if 'features' in sets:   # the feature sessions (tools/playable/gen_feature_scripts.py; per field: tools/playable/features_cmp.py)
        for f in sorted(os.listdir(os.path.join(PLAY, 'scripts/features'))):
            if f.endswith('.txt') and not f.startswith('_'):
                p = os.path.join(PLAY, 'scripts/features', f)
                out.append(('features', 'ft_' + f[:-4], ['--script', p, '--name', f[:-4], '--fields', str(fields_of(p, 6000))]))
    if 'coverage' in sets:   # the coverage sessions (tools/playable/scripts/coverage: the paths no gate session reaches). A session script with an "#env M64COV_PADS="
        # line runs with its paks (--pak-env); a pad script (FIELD BUTTONS lines: a power-on hold) names its accessories in "#pak P:KIND" lines (--pak)
        for f in sorted(os.listdir(os.path.join(PLAY, 'scripts/coverage'))):
            if f.endswith('.txt') and not f.startswith('_'):
                p = os.path.join(PLAY, 'scripts/coverage', f)
                text = open(p).read()
                pak = ['--pak-env'] if re.search(r'^#env M64COV_PADS=', text, re.M) else []
                for m in re.finditer(r'^#pak\s+(\S+)', text, re.M):
                    pak += ['--pak', m.group(1)]
                out.append(('coverage', 'cv_' + f[:-4], pak + ['--script', p, '--name', f[:-4], '--fields', str(fields_of(p, 6000))]))
    if 'pak' in sets:
        for n, fl in PAK_FIELDS.items():
            p = os.path.join(PLAY, 'scripts/pak', n + '.txt')
            if os.path.exists(p):
                out.append(('pak', 'pak_' + n, ['--pak-env', '--script', p, '--name', n, '--fields', str(fl)]))
    return out


def tree_path(t):
    return os.path.realpath(t if os.path.isabs(t) else os.path.join(ROOT, t))


def base_tools(rev, root):
    """the stand-in root of a BASE revision links the HEAD's tools/; the runner build is a script of tools/playable (`run`, run.c: the
    list of game files it links), so the base is built by the base revision's own copy of them (the head's `run` no longer links
    physics/helpers.c, which the base library needs: undefined gc_rom_sinf / gc_rom_cosf at the link)."""
    tl = os.path.join(root, 'tools')
    head_tools = os.path.realpath(tl)
    os.unlink(tl)
    os.makedirs(os.path.join(tl, 'playable'))
    for e in os.listdir(head_tools):
        if e != 'playable':
            os.symlink(os.path.join(head_tools, e), os.path.join(tl, e))
    for e in os.listdir(os.path.join(head_tools, 'playable')):
        os.symlink(os.path.join(head_tools, 'playable', e), os.path.join(tl, 'playable', e))
    for f in ('run', 'run.c'):
        dst = os.path.join(tl, 'playable', f)
        os.unlink(dst)
        r = subprocess.run(['git', '-C', ROOT, 'show', '%s:tools/playable/%s' % (rev, f)], capture_output=True)
        if r.returncode:
            sys.exit('gram: git show %s:tools/playable/%s: %s' % (rev, f, r.stderr.decode().strip()))
        open(dst, 'wb').write(base_runner_pak_blank(mask_base_runner(r.stdout)) if f == 'run.c' else r.stdout)
    os.chmod(os.path.join(tl, 'playable', 'run'), 0o755)
    # run.c includes ../sbs/sbs_runner.h and the app bridge header gcb_unlock_all.h, which name headers of their own tree (native/platform.h and
    # native/app.h exist at HEAD only): the base's copy of tools/sbs and of Rush2049-Mac/Sources/GameCoreBridge
    export_from_rev(rev, root, 'tools/sbs')
    export_from_rev(rev, root, 'Rush2049-Mac/Sources/GameCoreBridge')


def mask_base_runner(src):
    """the base revision's run.c with the exclusion list of --native-head (tools/refactor/gram_mask.h, $GRAM_MASK) in its hashes and dumps,
    as the head's run.c has it: the header after the runner's first include, the RDRAM and scratch images of ram_gate through it. A run.c
    that already includes the header is left as it is; one whose ram_gate does not read as expected stops the gate."""
    s = src.decode()
    if 'gram_mask.h' in s:
        return src
    i = s.find('static void ram_gate(')
    j = s.find('\n}\n', i)
    if i < 0 or j < 0 or s.count('#include "boot.h"\n') != 1:
        sys.exit('gram: the base run.c has no ram_gate (the exclusion list cannot be applied to its hashes)')
    head, gate_fn, tail = s[:i], s[i:j], s[j:]
    head = head.replace('#include "boot.h"\n', '#include "boot.h"\n#include "%s"\n' % os.path.join(HERE, 'gram_mask.h'))
    s = gate_fn
    edits = [('ram_hash(gc_rdram, GC_RDRAM_SIZE)', 'ram_hash(gram_mask_rdram(gc_rdram, GC_RDRAM_SIZE), GC_RDRAM_SIZE)'),
             ('ram_hash(pp_scratch, PP_SCRATCH_SIZE));', 'ram_hash(gram_mask_scratch(pp_scratch, PP_SCRATCH_SIZE), PP_SCRATCH_SIZE));\n'
              '    if (g_ramhash && gram_mask_has_known())\n'
              '        fprintf(g_ramhash, "K %u %016llx\\n", field, (unsigned long long)ram_hash(gram_mask_rdram_known(gc_rdram, GC_RDRAM_SIZE), GC_RDRAM_SIZE));\n'
              '    if (g_ramhash)\n'
              '        gram_scan_field(field, gram_mask_rdram_known(gc_rdram, GC_RDRAM_SIZE));'),
             ('fwrite(gc_rdram, 1, GC_RDRAM_SIZE, d)', 'fwrite(gram_mask_rdram(gc_rdram, GC_RDRAM_SIZE), 1, GC_RDRAM_SIZE, d)'),
             ('fwrite(pp_scratch, 1, PP_SCRATCH_SIZE, d)', 'fwrite(gram_mask_scratch(pp_scratch, PP_SCRATCH_SIZE), 1, PP_SCRATCH_SIZE, d)')]
    for old, new in edits:
        if s.count(old) != 1:
            sys.exit('gram: the base run.c\'s ram_gate has %d copies of %r (the exclusion list cannot be applied to its hashes)' % (s.count(old), old))
        s = s.replace(old, new)
    return (head + s + tail).encode()


BASE_PAK_CMD = '''            int port = atoi(a) & 3, k = pak_kind_of(b);
            boot_pak_insert(port, k, k == BOOT_PAK_MEM ? g_pak_file[port] : NULL);
            out("PAKSET field=%u port=%d kind=%s\\n", field, port + 1, pak_kind_name(k));
'''
BASE_PAK_BLANK = '''            int port = atoi(a) & 3, k = pak_kind_of(b);
            if (!strcmp(b, "blank")) {      /* gram.py: the head runner's `pak P blank` (an unformatted pak, every byte 0), which this revision lacks */
                static char path[4][512];
                static u8 zero[32768];
                const char *t = getenv("TMPDIR");
                FILE *z;
                snprintf(path[port], sizeof path[port], "%s/rush-blank-pak-%d-%d.mpk", t && *t ? t : "/tmp", (int)getpid(), port);
                if ((z = fopen(path[port], "wb")) != NULL) { fwrite(zero, 1, sizeof zero, z); fclose(z); }
                boot_pak_insert(port, BOOT_PAK_MEM, z ? path[port] : NULL);
                out("PAKSET field=%u port=%d kind=blank\\n", field, port + 1);
            } else {
                boot_pak_insert(port, k, k == BOOT_PAK_MEM ? g_pak_file[port] : NULL);
                out("PAKSET field=%u port=%d kind=%s\\n", field, port + 1, pak_kind_name(k));
            }
'''


def base_runner_pak_blank(src):
    """the base revision's run.c with the session command `pak P blank` the pak sessions use (pakerr): a revision without it reads "blank" as
    "none" (the pak pulled), so its session is another one than the head's. A run.c that has the command, or whose pak handler does not read
    as expected, is left as it is."""
    s = src.decode()
    if 'kind=blank' in s or s.count(BASE_PAK_CMD) != 1:
        return src
    return s.replace(BASE_PAK_CMD, BASE_PAK_BLANK).encode()


def export_from_rev(rev, root, rel):
    """replace `rel` of the stand-in root (reached through symlinks to the HEAD's tree) by its content at `rev`: every symlink on the path becomes a
    directory of links to its entries, the last component the files of `git archive rev rel`"""
    if subprocess.run(['git', '-C', ROOT, 'cat-file', '-e', '%s:%s' % (rev, rel)], capture_output=True).returncode:
        return                      # the revision has no such path: the stand-in root keeps the HEAD's
    parts = rel.split('/')
    cur = root
    for k, part in enumerate(parts):
        nxt = os.path.join(cur, part)
        if k == len(parts) - 1:
            if os.path.islink(nxt):
                os.unlink(nxt)
            elif os.path.isdir(nxt):
                shutil.rmtree(nxt)
            break
        if os.path.islink(nxt):
            target = os.path.realpath(nxt)
            os.unlink(nxt)
            os.makedirs(nxt)
            for e in os.listdir(target):
                os.symlink(os.path.join(target, e), os.path.join(nxt, e))
        cur = nxt
    a = subprocess.run(['git', '-C', ROOT, 'archive', rev, rel], capture_output=True)
    if a.returncode:
        sys.exit('gram: git archive %s %s: %s' % (rev, rel, a.stderr.decode().strip()))
    subprocess.run(['tar', '-x', '-C', root], input=a.stdout, check=True)


def build_runner(tree, bdir, log):
    env = dict(os.environ, GC_TREE=tree, GC_BUILD_DIR=bdir)
    run = os.path.join(os.path.dirname(tree), 'tools/playable/run')   # the tree's own repo root (a stand-in root
    if not os.path.exists(run):                                        # for scratch trees)
        run = os.path.join(PLAY, 'run')
    r = subprocess.run([run, '--build-only'], capture_output=True, text=True, env=env)
    open(log, 'w').write(r.stdout + r.stderr)
    if r.returncode:
        sys.exit('gram: runner build failed for %s (see %s)' % (tree, log))
    return r.stdout.strip().splitlines()[-1]


def resources(work):
    res = os.environ.get('RUSH_RESOURCES') or os.path.join(ROOT, 'Rush2049-Mac/Resources')
    try:
        if any(l.rstrip().endswith('consumed') for l in open(os.path.join(res, 'data/MANIFEST.txt'))):
            return res
    except OSError:
        pass
    res = os.path.join(work, 'resources')
    if not os.path.exists(os.path.join(res, 'data/MANIFEST.txt')):
        subprocess.run([sys.executable, os.path.join(PLAY, 'make_resources.py'), res], check=True, stdout=subprocess.DEVNULL)
    return res


def run_session(binp, res, args, out, extra=(), timeout=1800, env_extra=None):
    env = dict(os.environ, PP_STUB_QUIET='1', **(env_extra or {}))
    for k in ('BOOT_PFS_TRACE', 'PLAYTHRU_TRACE'):
        env.pop(k, None)
    cmd = [binp, '--resources', res, '--other', os.path.join(PLAY, 'other_lanes.txt')] + list(args) + \
          ['--timeout', str(timeout)] + list(extra)
    with open(out + '.log', 'w') as lo, open(out + '.err', 'w') as le:
        r = subprocess.run(cmd, stdout=lo, stderr=le, env=env)
    end = ''
    for l in open(out + '.log'):
        if l.startswith(('SUMMARY', 'DIED', 'TIMEOUT')):
            end = l.split()[0]
    return r.returncode, end


def run_ending(rc, end):
    """how a runner ended: its exit status (a negative status is the signal that killed it) and the end line it printed"""
    how = 'exited with status %d' % rc if rc >= 0 else 'was killed by signal %d' % -rc
    return '%s (%s)' % (how, end or 'no SUMMARY / DIED / TIMEOUT line')


def read_hashes(p, known=False):
    """the per-field lines of a hash file: "field rdram scratch", or with known the "K field rdram" lines (the RDRAM hash with the --known
    divergences left out as well) as [field, rdram]"""
    try:
        if known:
            return [l.split()[1:] for l in open(p) if l.startswith('K ')]
        return [l.split() for l in open(p) if l.strip() and not l.startswith('K ')]
    except OSError:
        return []


def first_mismatch(ha, hb):
    for i in range(min(len(ha), len(hb))):
        if ha[i] != hb[i]:
            return i, ha[i], hb[i]
    if len(ha) != len(hb):
        i = min(len(ha), len(hb))
        return i, ha[i] if i < len(ha) else None, hb[i] if i < len(hb) else None
    return None


# ---------------------------------------------------------------- names for addresses -----------------------
class Names:
    """address -> name: the state map (tools/refactor/state_map.tsv, when present), the function table
    (tools/port/data/fninfo.tsv) and the decomp's symbol list (SFRush2049-decomp/symbol_addrs.us.txt, when
    present). Names only; nearest symbol at or below the address, with its size when known."""

    def __init__(self):
        rows = {}

        def put(a, size, name, src):
            if a not in rows or rows[a][0] is None:
                rows[a] = (size, name, src)
        sm = os.path.join(ROOT, 'tools/refactor/state_map.tsv')
        if os.path.exists(sm):
            hdr = None
            for l in open(sm):
                if l.startswith('#') or not l.strip():
                    continue
                t = l.rstrip('\n').split('\t')
                if hdr is None and not re.match(r'(0x)?[0-9A-Fa-f]{8}$', t[0]):
                    hdr = [x.lower() for x in t]
                    continue
                try:
                    d = dict(zip(hdr or ['address', 'size', 'type', 'path', 'name'], t))
                    a = int(d.get('address') or d.get('addr'), 16)
                    sz = int(d.get('size') or '0', 0) or None
                    put(a, sz, d.get('name') or d.get('path') or '?', 'state_map')
                except (ValueError, TypeError):
                    pass
        fi = os.path.join(ROOT, 'tools/port/data/fninfo.tsv')
        if os.path.exists(fi):
            for l in open(fi):
                t = l.split('\t')
                if len(t) >= 3 and not l.startswith('#'):
                    try:
                        put(int(t[0], 16), int(t[1]), t[2] + '()', 'fninfo')
                    except ValueError:
                        pass
        sy = os.path.join(ROOT, 'SFRush2049-decomp/symbol_addrs.us.txt')
        if os.path.exists(sy):
            for l in open(sy):
                m = re.match(r'\s*(\w+)\s*=\s*0x([0-9A-Fa-f]{8});(?:.*size:\s*(0x[0-9A-Fa-f]+|\d+))?', l)
                if m and m.group(2).upper().startswith('80'):
                    put(int(m.group(2), 16), int(m.group(3), 0) if m.group(3) else None,
                        m.group(1) + ('()' if 'type:func' in l else ''), 'decomp')
        self.addrs = sorted(rows)
        self.rows = rows

    def name(self, a):
        i = bisect.bisect_right(self.addrs, a) - 1
        if i < 0:
            return '?'
        b = self.addrs[i]
        size, n, src = self.rows[b]
        if size is not None and a >= b + size:
            return '(after %s+0x%X)' % (n, a - b)
        return '%s+0x%X' % (n, a - b) if a != b else n


def diff_ranges(a, b, base_addr, gap=16):
    out, i, n = [], 0, min(len(a), len(b))
    while i < n:
        if a[i] != b[i]:
            j, last = i, i
            while j < n and j - last <= gap:
                if a[j] != b[j]:
                    last = j
                j += 1
            out.append((base_addr + i, base_addr + last + 1, sum(1 for k in range(i, last + 1) if a[k] != b[k])))
            i = last + 1
        else:
            i += 1
    return out


def explain(names, kind, field, pa, pb, limit=40):
    lines = []
    for reg, ext, base_addr in (('rdram', '.rdram', 0x80000000), ('scratch', '.scratch', 0x80800000)):
        try:
            a, b = open(pa + ext, 'rb').read(), open(pb + ext, 'rb').read()
        except OSError as e:
            lines.append('  %s: no dump (%s)' % (reg, e))
            continue
        rg = diff_ranges(a, b, base_addr)
        nbytes = sum(r[2] for r in rg)
        lines.append('  %s: %d differing bytes in %d range(s)%s' % (reg, nbytes, len(rg), '' if rg else ' (identical)'))
        for lo, hi, nb in rg[:limit]:
            lines.append('    0x%08X..0x%08X (%d bytes, %d differ)  %s   base %s / head %s' % (
                lo, hi - 1, hi - lo, nb, names.name(lo) if reg == 'rdram' else 'shadow stack',
                a[lo - base_addr:min(hi, lo + 8) - base_addr].hex(), b[lo - base_addr:min(hi, lo + 8) - base_addr].hex()))
        if len(rg) > limit:
            lines.append('    ... %d more ranges' % (len(rg) - limit))
    return lines


# ---------------------------------------------------------------- main --------------------------------------
def main():
    ap = argparse.ArgumentParser(description='G-ram: identical RDRAM every field between two trees')
    ap.add_argument('--base', default=None, help='base tree (a directory) instead of a revision')
    ap.add_argument('--base-rev', help='base = game/ at this git revision (default: the merge base of HEAD and main)')
    ap.add_argument('--head', default='game')
    ap.add_argument('--determinism', action='store_true', help='HEAD against itself (two runs)')
    ap.add_argument('--sets', default='modes,playthru,pak')
    ap.add_argument('--only', help='comma-separated session names')
    ap.add_argument('-j', type=int, default=5)
    ap.add_argument('--work', default=os.path.join(os.environ.get('TMPDIR', '/tmp'), 'gram'))
    ap.add_argument('--timeout', type=int, default=int(os.environ.get('PLAYTHRU_TIMEOUT', '1800')))
    ap.add_argument('--selftest', action='store_true')
    ap.add_argument('--native-head', action='store_true', help='head runs take their image from the native serializer')
    ap.add_argument('--mask', default=EXCLUSIONS, help='--native-head: the exclusion list (zeroed on both sides before hashing; "" for none)')
    ap.add_argument('--scan', action='store_true', help='--native-head: every divergence of a session, not only the first: the head run compares '
                    'its pages with the base run\'s page hashes at every field (gram_mask.h $GRAM_SCAN, the image both lists leave out) and writes each '
                    'page where a difference starts; a replay of the base writes the same pages; the report names the words that differ there')
    ap.add_argument('--known', help='--native-head: a list of reported divergences (same format, e.g. tools/refactor/gram_native_known.tsv) '
                    'also left out, to find the divergences after them; not a verdict of equality')
    a = ap.parse_args()
    if a.selftest:
        sys.exit(selftest(a))
    sys.exit(gate(a))


def gate(a):
    work = os.path.abspath(a.work)
    os.makedirs(work, exist_ok=True)
    t0 = time.time()
    head = tree_path(a.head)
    scratch = None
    if a.determinism:
        base = head
    elif a.base:
        base = tree_path(a.base)
    else:
        sys.path.insert(0, HERE)
        import gobj
        rev = a.base_rev or gobj.merge_base()
        scratch = tempfile.mkdtemp(prefix='gram-base.', dir=os.environ.get('TMPDIR'))
        print('G-ram: base = %s at %s' % (os.path.relpath(head, ROOT), rev), flush=True)
        base = gobj.export_rev(rev, os.path.relpath(head, ROOT), scratch)
        base_tools(rev, os.path.dirname(base))
    try:
        return gate2(a, work, t0, base, head)
    finally:
        if scratch:
            shutil.rmtree(scratch, ignore_errors=True)


def gate2(a, work, t0, base, head):
    for t in (base, head):
        if not os.path.isdir(os.path.join(t, 'ported')) and not os.path.isfile(os.path.join(t, 'runtime', 'pp_rt.h')):
            sys.exit('gram: no game tree at %s' % t)
    res = resources(work)
    if a.native_head and a.mask:
        rows = lambda f: [l for l in open(f) if l.strip() and not l.startswith('#')]
        mask = os.path.abspath(a.mask)
        os.environ['GRAM_MASK'] = mask      # both runners read it (gram_mask.h): the listed ranges are equal by construction
        print('G-ram: exclusion list %s (%d ranges)' % (a.mask, len(rows(a.mask))))
        if a.known:
            # the reported divergences: a second hash per field leaves them out as well, to find the first divergence after them
            os.environ['GRAM_MASK_KNOWN'] = os.path.abspath(a.known)
            print('G-ram: --known %s: %d reported divergences; the "after them" verdicts leave them out (no verdict of equality)' % (
                a.known, len(rows(a.known))))
        else:
            os.environ.pop('GRAM_MASK_KNOWN', None)
    else:
        os.environ.pop('GRAM_MASK', None)
        os.environ.pop('GRAM_MASK_KNOWN', None)
    nm = lambda t: os.path.basename(t) if os.path.dirname(t) == os.path.realpath(ROOT) else 'scratch-%s-%s' % (os.path.basename(os.path.dirname(t)), os.path.basename(t))   # two scratch trees named `game` (base and head roots) get their own build dirs
    with cf.ThreadPoolExecutor(2) as ex:   # the two runners build side by side (separate build dirs)
        fut = {t: ex.submit(build_runner, t, os.path.join(work, 'build-' + nm(t)), os.path.join(work, 'build-%s.log' % nm(t)))
               for t in {base, head}}
        bins = {t: f.result() for t, f in fut.items()}
    sess = sessions(a.sets.split(','))
    if a.only:
        want = set(a.only.split(','))
        sess = [s for s in sess if s[1] in want]
    out = os.path.join(work, 'out')
    shutil.rmtree(out, ignore_errors=True)
    os.makedirs(out)
    print('G-ram: base %s, head %s%s: %d sessions, %d at once, resources %s (build %.0fs)' % (
        nm(base), nm(head), ' (determinism: one runner, two runs)' if a.determinism else '', len(sess), a.j, res, time.time() - t0))

    def one(s):
        kind, name, args = s
        ts = time.time()
        pa, pb = os.path.join(out, name + '.base'), os.path.join(out, name + '.head')
        scan = os.path.join(out, name + '.scan') if a.scan else None
        if scan:
            shutil.rmtree(scan, ignore_errors=True)
            os.makedirs(os.path.join(scan, 'base')); os.makedirs(os.path.join(scan, 'head'))
        se = lambda side: {'GRAM_SCAN': scan, 'GRAM_SCAN_SIDE': side} if scan else None
        head_image = ['--native-image'] if a.native_head else []
        # --determinism: base and head are the same runner, and both runs must hash the same image. The base run used to get no
        # --native-image: a native runner without it runs unattached and hashes nothing, so the gate compared 0 fields.
        base_image = head_image if a.determinism else []
        ra, ea = run_session(bins[base], res, args, pa, ['--ram-hash', pa + '.h'] + base_image, a.timeout, se('base'))
        rb, eb = run_session(bins[head], res, args, pb, ['--ram-hash', pb + '.h'] + head_image, a.timeout, se('head'))
        scanrep = scan_report(kind, name, args, scan, pa) if scan else []
        ha, hb = read_hashes(pa + '.h'), read_hashes(pb + '.h')
        nat = ''
        if a.native_head:
            lines = open(pb + '.log').readlines()
            m = [l for l in lines if l.startswith('NATIVE-IMAGE')]
            if not m:
                # the head runner wrote no hash line of the serializer image: report how it ended (exit status, the end line, the last STATE line)
                last = [l.strip() for l in lines if l.startswith('STATE')]
                return (name, 'FAIL', len(ha), 'no NATIVE-IMAGE line: the head runner %s; last STATE line: %s; the hash file holds %d fields' % (
                    run_ending(rb, eb), last[-1] if last else 'none', len(hb)), [], time.time() - ts)
            nat = ' [%s]' % m[-1].strip().split(' ', 2)[2]
            if ' mismatches=0 ' not in m[-1]:
                return (name, 'FAIL', len(ha), 'the serializer image differs from the direct image: %s' % m[-1].strip(), [], time.time() - ts)
        mm = first_mismatch(ha, hb)
        rep = list(scanrep)
        if a.native_head and a.known:
            rep = after_known(kind, name, args, pa, pb) + rep
        if mm is None and ea == eb and ra == rb:
            return (name, 'PASS', len(ha), '%s, %d fields identical%s' % (ea or 'end?', len(ha), nat), rep, time.time() - ts)
        if mm is None:
            return (name, 'FAIL', len(ha), 'hashes identical but runs ended differently: base %s rc %d / head %s rc %d'
                    % (ea, ra, eb, rb), rep, time.time() - ts)
        i, la, lb = mm
        if la is None or lb is None:
            return (name, 'FAIL', i, 'the %s run stopped at field %s (%s), the other went on' % (
                'base' if la is None else 'head', (ha or hb)[i - 1][0] if i else '?', ea if la is None else eb), rep, time.time() - ts)
        field = int(la[0])
        what = [r for r, x, y in (('rdram', la[1], lb[1]), ('scratch', la[2], lb[2])) if x != y]
        # replay both to that field and dump the two images
        da, db = os.path.join(out, name + '.base.f%d' % field), os.path.join(out, name + '.head.f%d' % field)
        fa = list(args)
        k = fa.index('--fields')
        fa[k + 1] = str(field + 1)
        run_session(bins[base], res, fa, da, ['--ram-dump-at', str(field), da], a.timeout)
        run_session(bins[head], res, fa, db, ['--ram-dump-at', str(field), db] + (['--native-image'] if a.native_head else []), a.timeout)
        rep = explain(names_cache(), kind, field, da, db) + rep
        return (name, 'FAIL', i, 'first mismatch at field %d (%s) of %d, %d fields identical before it; dumps %s.{rdram,scratch}, %s.*' % (
            field, '+'.join(what), len(ha), i, da, os.path.basename(db)), rep, time.time() - ts)

    def scan_report(kind, name, args, scan, pa):
        """--scan: the base replay writes the pages the head run listed; the words that differ there, grouped by name (first field, onsets)"""
        onsets = os.path.join(scan, 'onsets.txt')
        rows = [tuple(map(int, l.split())) for l in open(onsets)] if os.path.exists(onsets) else []
        if not rows:
            return ['  scan: no page differs at any field (the image both lists leave out)']
        run_session(bins[base], res, args, pa + '.replay', ['--ram-hash', pa + '.replay.h'], a.timeout, {'GRAM_SCAN': scan, 'GRAM_SCAN_SIDE': 'base'})
        nm = names_cache()
        groups = {}
        for field, page in rows:
            try:
                x = open(os.path.join(scan, 'base', '%d_%d.bin' % (field, page)), 'rb').read()
                y = open(os.path.join(scan, 'head', '%d_%d.bin' % (field, page)), 'rb').read()
            except OSError:
                continue
            for o in range(0, min(len(x), len(y)), 4):
                if x[o:o + 4] != y[o:o + 4]:
                    ad = 0x80000000 + page * 4096 + o
                    key = nm.name(ad).split('+')[0]
                    g = groups.setdefault(key, [field, ad, x[o:o + 4].hex(), y[o:o + 4].hex(), 0, set()])
                    g[4] += 1; g[5].add(field)
        out_l = ['  scan: %d page onsets, %d names (first field, first word base / head, words, fields with an onset):' % (len(rows), len(groups))]
        for key, g in sorted(groups.items(), key=lambda kv: (kv[1][0], kv[1][1])):
            out_l.append('    field %-6d 0x%08X %-44s base %s / head %s  %d words, %d onset fields' % (g[0], g[1], key[:44], g[2], g[3], g[4], len(g[5])))
        return out_l

    def after_known(kind, name, args, pa, pb):
        """the first mismatch of the K lines (the reported divergences left out as well) and its dumps, with those ranges masked too"""
        ka, kb = read_hashes(pa + '.h', True), read_hashes(pb + '.h', True)
        mm = first_mismatch(ka, kb)
        if mm is None:
            return ['  after the --known divergences: %d fields identical' % len(ka)]
        i, la, lb = mm
        if la is None or lb is None:
            return ['  after the --known divergences: the %s run stopped at field %s' % ('base' if la is None else 'head', i)]
        field = int(la[0])
        da, db = os.path.join(out, name + '.base.k%d' % field), os.path.join(out, name + '.head.k%d' % field)
        fa = list(args)
        k = fa.index('--fields')
        fa[k + 1] = str(field + 1)
        both = os.path.join(out, name + '.mask_with_known.tsv')
        open(both, 'w').write(open(os.environ['GRAM_MASK']).read() + open(os.environ['GRAM_MASK_KNOWN']).read())
        dump_env = {'GRAM_MASK': both}          # the dumps of this field with the reported divergences zeroed as well
        run_session(bins[base], res, fa, da, ['--ram-dump-at', str(field), da], a.timeout, dump_env)
        run_session(bins[head], res, fa, db, ['--ram-dump-at', str(field), db, '--native-image'], a.timeout, dump_env)
        return ['  after the --known divergences: first mismatch at field %d, %d fields identical before it; dumps %s.*, %s.*' % (
            field, i, da, os.path.basename(db))] + ['  ' + l for l in explain(names_cache(), kind, field, da, db)]

    rows = []
    order = sorted(sess, key=lambda s: -int(s[2][s[2].index('--fields') + 1]))   # longest first
    with cf.ThreadPoolExecutor(max(1, a.j)) as ex:
        for r in ex.map(one, order):
            rows.append(r)
            print('%-10s %-4s %6.0fs  %s' % (r[0], r[1], r[5], r[3]), flush=True)
            for l in r[4]:
                print(l)
    nf = sum(1 for r in rows if r[1] != 'PASS')
    print('%s G-ram%s%s: %d of %d sessions identical every field (%d fields compared) in %.0fs wall' % (
        'PASS' if nf == 0 else 'FAIL', ' determinism' if a.determinism else '',
        ' (the --known divergences left out: not a verdict of equality)' if a.native_head and a.known else '', len(rows) - nf, len(rows),
        sum(r[2] for r in rows if r[1] == 'PASS'), time.time() - t0))
    return 0 if nf == 0 else 1


_names = []


def names_cache():
    if not _names:
        _names.append(Names())
    return _names[0]


def selftest(a):
    """(1) the head tree against an identical scratch copy: PASS; (2) a scratch copy with one behaviour change
    (MUTATION below) must FAIL at the field where it first shows, naming the address. Runs the `race` session."""
    sys.path.insert(0, HERE)
    import gobj
    head = tree_path(a.head)
    work = os.path.abspath(a.work)
    ok = True
    for label, mutate, want in (('identical copy', None, 0), ('one byte changed', MUTATION, 1)):
        tmp = tempfile.mkdtemp(prefix='gram-selftest.', dir=os.environ.get('TMPDIR'))
        try:
            copy = os.path.join(tmp, 'tree')
            shutil.copytree(head, copy, symlinks=True)
            if mutate:
                f, old, new = mutate
                p = os.path.join(copy, f)
                s = open(p).read()
                if s.count(old) != 1:
                    print('selftest: mutation site not unique in %s' % f)
                    return 2
                open(p, 'w').write(s.replace(old, new))
            troot = gobj.shadow_root(os.path.join(tmp, 'root'), os.path.basename(head), copy)
            cmd = [sys.executable, os.path.abspath(__file__), '--base', a.head, '--head', troot,
                   '--only', 'race', '--work', os.path.join(work, 'selftest-' + str(want)), '-j', '1']
            r = subprocess.run(cmd, capture_output=True, text=True)
            print('selftest %-17s expect rc %d, got %d' % (label, want, r.returncode))
            for l in (r.stdout + r.stderr).splitlines():
                print('    ' + l)
            good = r.returncode == want and (want == 0 or bool(MUTATION_EXPECT.search(r.stdout)))
            ok = ok and good
        finally:
            shutil.rmtree(tmp, ignore_errors=True)
    print('%s G-ram selftest' % ('PASS' if ok else 'FAIL'))
    return 0 if ok else 1


# the deliberate behaviour change of the selftest: the game-loop frame counter 0x80142AFC (boot/boot_spine.c)
# skips one value when it reaches 500, so one RDRAM byte differs from the first field after game frame 500 on;
# the report must name that field and that address
MUTATION = ('boot/boot_spine.c', 'unk_80142AFC = unk_80142AFC + 1;',
            'unk_80142AFC = unk_80142AFC + 1 + (unk_80142AFC == 500u);')
MUTATION_EXPECT = re.compile(r'(?s)first mismatch at field \d+ \(rdram\).*rdram: 1 differing bytes in 1 range.*0x80142AF[C-F]\b')


if __name__ == '__main__':
    main()
