#!/usr/bin/env python3
"""tools/native/gen_native.py -- the native state model: C structs for every global state block and record type, and
the layout table that ties each native field to its N64 offset, width, endianness and kind.

Inputs (all in the repository, nothing ROM-derived):
  tools/refactor/state_map.tsv            every RDRAM field the code touches: absolute address, size, type, path, name
  tools/refactor/data/address_inventory.tsv   region (scalar | array), base, stride, offset, inner stride of those fields
  tools/refactor/data/arrays.tsv, array_real_counts.tsv   curated array bases, strides, element types, real counts
  tools/refactor/names/rec_fields.tsv     the record field names (names of the naming lane, rushtherock names included)
  tools/refactor/data/record_struct_map.tsv   record type -> state-map root, base offset
  tools/refactor/data/record_layouts.tsv   which record fields hold pointers and what they point to
  tools/refactor/data/pointer_fields.tsv   which global words hold pointers
  tools/native/heap_types.spec            the game heap's own structures (hand-written: no table has them), and the hand decisions of the lanes on the
                                          final model and its presentation (its header lists the directives; gen-reconcile made every hand edit of the
                                          generated files one of its lines, so that the outputs are only ever written by this script)
  tools/native/names/lane*.tsv, extra.tsv, decisions.tsv -> names/rename.tsv (names_merge.py)   the names

Outputs (generated, committed):
  game/native/types.h          native structs + extern declarations of every global state block, _Static_assert on layout
  game/native/native_layout.c  the definitions and the layout tables the serializer (n64_ser.c) reads
  tools/native/native_layout.tsv   the layout table in text form: native field <-> N64 offset / width / endianness / kind
  tools/native/native_model.md     counts and the list of what is not representable (generated)

  python3 tools/native/gen_native.py [--check]

Model.  A *root* is one global state block: a scalar (`u32 unk_8010FDA0;`), an array of scalars, a struct, or an array of
structs (`Car cars[6];`).  A *struct* has *members*; a member is a scalar or an array of `count` elements of one type, element k
at N64 offset `off + k * es` (es = N64 element stride, defaults to the width).  Native structs hold the members packed in
N64 offset order with natural alignment, no padding members: bytes that no code reads or writes are not state. Prune pass (last step,
prune_placeholders): a placeholder member (unk_*, arr_*, heap_*, raw_*, address-named, offset-suffixed: placeholder_names.py) that no code uses by
name (tools/native/prune_used.tsv, made by placeholder_refs.py + naming_worklist.py from the AST of every source file; prune_keep.tsv by hand) is
collapsed, with the placeholders next to it, into one `u8 _pad_0x<offset>[n]` bytes member per gap between the members that stay: the N64 layout, the
serializer's byte coverage and one home per byte are unchanged. A placeholder global no code names (and whose struct type nobody uses) becomes a raw run
of bytes_store, and placeholder struct types nothing needs are dropped (collapse_roots). Real names stay even when unused.  Every member
has one of the kinds s8 u8 s16 u16 s32 u32 s64 u64 f32 f64 ptr bytes fn; the N64 side is always big-endian.
Overlapping fields (the same bytes seen as different types) are resolved by the number of access sites: the best-used field
is the member, a field of the same offset, width and shape becomes an alternative of a union with it (same-width views are
value-exact), anything else is a view that stays out of the struct and is listed in native_model.md; bytes of a view that no
member covers are kept as a `bytes` member so that no accessed byte is lost.
"""
import argparse, collections, csv, gzip, os, re, subprocess, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from placeholder_names import placeholder_class

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..'))
REF = os.path.join(ROOT, 'tools', 'refactor')
DATA = os.path.join(REF, 'data')
OUT_H = os.path.join(ROOT, 'game', 'native', 'types.h')
OUT_C = os.path.join(ROOT, 'game', 'native', 'native_layout.c')
OUT_T = os.path.join(HERE, 'native_layout.tsv')
OUT_M = os.path.join(HERE, 'native_model.md')
OUT_R = os.path.join(HERE, 'native_raw.tsv')
OUT_CB = os.path.join(ROOT, 'game', 'native', 'layout_callbacks.c')
OUT_CBH = os.path.join(ROOT, 'game', 'native', 'layout_callbacks.h')
PRUNE_USED = os.path.join(HERE, 'prune_used.tsv')      # names of types.h that code uses (naming_worklist.py from placeholder_refs.py)
PRUNE_KEEP = os.path.join(HERE, 'prune_keep.tsv')      # the same format, by hand: members to keep although the table above lacks them

SIZE = {'u8': 1, 's8': 1, 'u16': 2, 's16': 2, 'u32': 4, 's32': 4, 'u64': 8, 's64': 8, 'f32': 4, 'f64': 8}
BYSIZE = {1: 'u8', 2: 'u16', 4: 'u32', 8: 'u64'}
KINDS = ['s8', 'u8', 's16', 'u16', 's32', 'u32', 's64', 'u64', 'f32', 'f64', 'ptr', 'bytes', 'fn']
KIND_ID = {k: i for i, k in enumerate(KINDS)}
KEYWORDS = set('auto break case char const continue default do double else enum extern float for goto if inline int long '
               'register restrict return short signed sizeof static struct switch typedef union unsigned void volatile while '
               'bool true false NULL _Bool _Complex _Imaginary'.split())
MAX_ARRAY_GAP = 0x10000


def hx(s):
    return int(s, 16) if s else 0


def tsv(path, skip='#'):
    out = []
    for l in open(path):
        if l.startswith(skip) or not l.strip():
            continue
        out.append(l.rstrip('\n').split('\t'))
    return out


# ---------------------------------------------------------------------------------------------------- identifiers
def system_idents():
    """macros and global symbols a native name must not collide with: everything pp_rt.h pulls in, the C library
    and the global functions of the game's own objects (a link of the harness has both)"""
    inc = ['-I' + os.path.join(ROOT, 'game', 'runtime'), '-I' + os.path.join(ROOT, 'game', 'core'), '-I' + os.path.join(ROOT, 'game')]
    src = '#include "pp_rt.h"\n#include <stddef.h>\n#include <stdint.h>\n#include <math.h>\n#include <string.h>\n#include <stdio.h>\n#include <stdlib.h>\n'
    p = subprocess.run(['cc', '-E', '-dM', '-x', 'c', '-'] + inc, input=src, capture_output=True, text=True)
    macros = set(re.findall(r'#define\s+([A-Za-z_]\w*)', p.stdout))
    p = subprocess.run(['cc', '-E', '-P', '-x', 'c', '-'] + inc, input=src, capture_output=True, text=True)
    txt = p.stdout
    ids = set(re.findall(r'([A-Za-z_]\w*)\s*\(', txt))                       # functions
    ids |= set(re.findall(r'typedef[^;{}]*?([A-Za-z_]\w*)\s*;', txt))        # typedef names
    ids |= set(re.findall(r'\}\s*([A-Za-z_]\w*)\s*;', txt))
    ids |= set(re.findall(r'\b(?:struct|union|enum)\s+([A-Za-z_]\w*)', txt))
    ids |= set(re.findall(r'extern\s+[^;()]*?([A-Za-z_]\w*)\s*(?:\[[^\]]*\])?\s*;', txt))   # variables
    # every #define of game/ (the state.h macros included: a converted file never includes state.h, but a name that is
    # also a macro there is renamed so the two headers can sit in one test file)
    gm = set()
    rx = re.compile(r'^\s*#\s*define\s+([A-Za-z_]\w*)')
    for d, _, fs in os.walk(os.path.join(ROOT, 'game')):
        if '/native' in d:
            continue
        for f in fs:
            if f.endswith(('.h', '.c')):
                try:
                    for l in open(os.path.join(d, f), errors='replace'):
                        m = rx.match(l)
                        if m:
                            gm.add(m.group(1))
                except OSError:
                    pass
    # global symbols the game's own objects define (functions and variables with external linkage; an `extern` declaration defines nothing): a native global of the same
    # name would be merged with them by the linker
    gsyms = set()
    fn_rx = re.compile(r'^(?!static\b|typedef\b|#|//|/\*|\*|\s)[A-Za-z_][\w \t\*]*?\b([A-Za-z_]\w*)\s*\(')
    var_rx = re.compile(r'^(?!static\b|extern\b|typedef\b|#|//|/\*|\*|return\b|\s|(?:struct|union|enum)\s+\w+\s*;)[A-Za-z_][\w \t\*]*?\b([A-Za-z_]\w*)\s*(?:\[[^\]]*\])*\s*(?:=|;)')
    for d, _, fs in os.walk(os.path.join(ROOT, 'game')):
        if '/native' in d:
            continue
        for f in fs:
            if f.endswith(('.h', '.c', '.inc')):
                try:
                    for l in open(os.path.join(d, f), errors='replace'):
                        m = fn_rx.match(l) or var_rx.match(l)
                        if m:
                            gsyms.add(m.group(1))
                except OSError:
                    pass
    return macros | ids | gsyms | KEYWORDS, gm, macros | gm


class Names:
    def __init__(self):
        self.sys, self.game, self.macros = system_idents()
        self.used = set()
        self.renamed = []

    def ident(self, want, kind='var', tag=''):
        n = re.sub(r'[^A-Za-z0-9_]', '_', want)
        if not n or n[0].isdigit():
            n = '_' + n
        base = n
        if n in self.sys:
            n += '_n'
        i = 0
        while n in self.used and kind != 'field':
            i += 1
            n = '%s_%s' % (base, tag or i) if i == 1 and tag else '%s_%d' % (base, i)
        if kind != 'field':
            self.used.add(n)
        if n != want and kind != 'field':
            self.renamed.append((want, n))
        return n


# ---------------------------------------------------------------------------------------------------- data classes
class Member:
    __slots__ = ('name', 'ctype', 'off', 'w', 'count', 'es', 'weight', 'named', 'alts', 'target', 'src', 'native_off', 'lit', 'altst', 'ptype', 'inner', 'innerst', 'fnty', 'fnalt',
                 'flag', 'cc', 'at', 'cconst', 'calts', 'cdt', 'padn')

    def __init__(self, name, ctype, off, w, count=1, es=None, weight=1, named=False, src='', target=None):
        self.name, self.ctype, self.off, self.w, self.count = name, ctype, off, w, count
        self.es = es or w
        self.weight, self.named, self.src, self.target = weight, named, src, target
        self.alts = []          # [(name, ctype)] same offset/width/shape views
        self.altst = []         # layers of narrower members inside the storage of this member (union views): [[(name, ctype, native offset, width, n64 offset, alts)]]
        self.native_off = None
        self.lit = None
        self.ptype = None       # a pointer to a scalar (`ptrfield TYPE OFF u16`): the C type pointed to; no object is made for it
        self.inner = None       # ctype 'nested': the name of the spec struct each element is (spec_member), innerst: the Struct once resolved
        self.innerst = None
        self.fnty = None        # ctype 'fn': the name of the function-pointer type (a `fntype` line of the spec); a ptr member with a fnalt: the type its alternative has
        self.fnalt = None       # a ptr member that holds a function of type fnty in some states (`fnalt` line): the name of the alternative member of the union
        self.flag = None        # spec `| flag=MEMBER_...`: the flags column of its layout_members row (0 otherwise; 1 for a function pointer)
        self.cc = None          # spec `;;TEXT`: a C comment written after the declaration (TEXT verbatim, its leading blanks included)
        self.at = None          # spec `| at=N`: the native offset (a struct whose C body is written by hand, `@c` lines)
        self.cconst = False     # spec target `const:X`: the pointer is declared `const X *` (the serializer target is X's when X is a struct)
        self.padn = None        # spec `| padname=NAME`: the name the padding of its union views is called after (default: the member's)
        self.cdt = None         # spec `| ctype=TYPE`: the declared C type of the member (IndexUnion: an index or a record pointer); the rows keep the kind
        self.calts = []         # spec `| alt=TYPE NAME`: C-only alternatives of the member (a union with it; no row: the serializer fills the member)

    def ranges(self):
        return [(self.off + k * self.es, self.off + k * self.es + self.w) for k in range(self.count)]

    def lo(self):
        return self.off

    def hi(self):
        return self.off + (self.count - 1) * self.es + self.w

    @property
    def kind(self):
        return self.ctype

    def nbytes(self):
        return self.w * self.count

    def align(self):
        if self.ctype == 'nested':
            return self.innerst.align
        return 8 if self.ctype in ('ptr', 'fn') else (1 if self.ctype == 'bytes' else self.w)

    def csize(self):
        if self.ctype == 'nested':
            return self.innerst.native_size * self.count
        return 8 * self.count if self.ctype in ('ptr', 'fn') else self.w * self.count


def overlaps(a, b):
    if a.hi() <= b.lo() or b.hi() <= a.lo():
        return False
    if a.count == 1 and b.count == 1:
        return True
    ra, rb = a.ranges(), b.ranges()
    i = j = 0
    while i < len(ra) and j < len(rb):
        if ra[i][1] <= rb[j][0]:
            i += 1
        elif rb[j][1] <= ra[i][0]:
            j += 1
        else:
            return True
    return False


class Struct:
    def __init__(self, name):
        self.name = name
        self.members = []
        self.n64_size = 0
        self.native_size = 0
        self.align = 1
        self.sid = None
        self.views = []         # members dropped as views: (name, ctype, off, w, count, es, why)
        self.heap_size = None   # heap record types: the allocation size
        self.root_names = []
        self.native_extra = []  # spec `native:` members: native-only (no N64 bytes, no rows), laid out after the members below their OFF
        self.cbody = []         # spec `@c` lines: the C body written by hand
        self.casserts = []      # spec `@assert` lines: the layout asserts written by hand (replace the generated ones)
        self.casserts_more = [] # spec `@assert+` lines: asserts after the generated ones
        self.native_fixed = None
        self.late = False
        self.ext = False
        self.alias = None
        self.alias_cc = None


class Root:
    def __init__(self, name):
        self.name = name
        self.cname = name
        self.base = 0
        self.count = 1
        self.stride = 0
        self.struct = None      # Struct or None (array / scalar of one type)
        self.ctype = None       # scalar kind when no struct
        self.target = None
        self.ptype = None       # a root pointer word to a scalar (`ptrglobal NAME u16`)
        self.cconst = False
        self.array = False
        self.src = ''
        self.size = 0           # n64 bytes of one element (stride, or the extent of a single instance)
        self.weight = 0


# ---------------------------------------------------------------------------------------------------- state map
COMP = re.compile(r'^([A-Za-z_]\w*)((?:\[\w+\])*)$')


def parse_path(p):
    out = []
    for t in p.split('.'):
        m = COMP.match(t)
        if not m:
            return None
        out.append((m.group(1), re.findall(r'\[(\w+)\]', m.group(2))))
    return out


def weight_of(types):
    return sum(int(x.split(':')[1]) for x in types.split('/') if ':' in x) if types else 0


def pick_ctype(ctype, size, types):
    if ctype in SIZE and SIZE[ctype] == size:
        return ctype
    best = None
    for x in (types or '').split('/'):
        if ':' in x:
            t, n = x.split(':')
            if t in SIZE and SIZE[t] == size and (best is None or int(n) > best[1]):
                best = (t, int(n))
    return best[0] if best else BYSIZE.get(size)


class Leaf:
    __slots__ = ('addr', 'base', 'stride', 'off', 'inner', 'w', 'ctype', 'comps', 'weight', 'src', 'named', 'count_hint',
                 'array', 'flags', 'ptr_target', 'row')


def load_leaves(report):
    inv = collections.defaultdict(list)
    for r in tsv(os.path.join(DATA, 'address_inventory.tsv')):
        if r[0] == 'addr':
            continue
        inv[r[0]].append(r)
    seen = collections.Counter()
    leaves = []
    skipped = collections.Counter()
    skipped_bytes = collections.Counter()
    heap_blocks = []
    addr_passed = []
    leaf_atoms = []         # (address, width, ctype) of every state-map leaf the model places
    static_rows = []        # (address, size, reason) of every state-map row the model does not place as a leaf
    def keyaddr(key):
        if '+' in key:
            b, o = key.split('+')
            return hx(b) + hx(o)
        return hx(key)
    for r in tsv(os.path.join(REF, 'state_map.tsv')):
        if r[0] == 'addr':
            continue
        key = r[0]
        n = seen[key]
        seen[key] += 1
        iv = inv[key][n] if key in inv and n < len(inv[key]) else None
        ctype, size = r[2], int(r[1] or 0)
        if ctype == '(heap block)':
            heap_blocks.append((hx(key), size, r[5]))
            static_rows.append((hx(key), size, 'heap block'))
            skipped['heap block (no layout)'] += 1
            skipped_bytes['heap block (no layout)'] += size
            continue
        if ctype == '(address passed)':
            addr_passed.append((hx(key.split('+')[0]), r[5]))
            skipped['address passed (no size)'] += 1
            continue
        if ctype == 'struct':
            skipped['struct marker'] += 1
            continue
        if size not in (1, 2, 4, 8):
            skipped['odd size'] += 1
            static_rows.append((keyaddr(key), size, 'odd size'))
            continue
        ct = pick_ctype(ctype, size, r[3])
        if ct is None:
            skipped['no type'] += 1
            static_rows.append((keyaddr(key), size, 'no type'))
            continue
        comps = parse_path(r[5])
        if comps is None:
            skipped['path'] += 1
            static_rows.append((keyaddr(key), size, 'path'))
            continue
        name = r[6]
        if comps[-1][0] + ''.join('[%s]' % s for s in comps[-1][1]) != name:
            nc = parse_path(name)
            if nc is None or len(nc) != 1:
                skipped['name'] += 1
                static_rows.append((keyaddr(key), size, 'name'))
                continue
            comps = comps + nc
        lf = Leaf()
        lf.row = r
        lf.w = size
        lf.ctype = ct
        lf.comps = comps
        lf.weight = max(1, weight_of(r[3]))
        lf.src = r[7]
        lf.named = bool(r[6]) and not r[6].startswith('unk_') and not re.search(r'(^|\.)unk_', r[5])
        lf.flags = r[10]
        lf.ptr_target = None
        lf.count_hint = None
        lf.inner = 0
        if '+' in key:
            b, o = key.split('+')
            lf.base, lf.off = hx(b), hx(o)
            lf.addr = lf.base + lf.off
            lf.array = True
            lf.stride = 0
            if iv:
                lf.stride = hx(iv[3])
                lf.inner = 0 if ',' in iv[5] else (int(iv[5]) if iv[5] else 0)
            ev = r[9] + ' ' + r[10]
            m = re.search(r'(?:array|record) stride (0x[0-9A-Fa-f]+)(?: x(\d+))?', ev) or re.search(r'stride (0x[0-9A-Fa-f]+)(?: x(\d+))?', ev)
            if not lf.stride and m:
                lf.stride = hx(m.group(1))
                lf.count_hint = int(m.group(2)) if m.group(2) else None
            elif m and m.group(2):
                lf.count_hint = int(m.group(2))
            if not lf.stride:
                skipped['array without stride'] += 1
                static_rows.append((keyaddr(key), size, 'array without stride'))
                continue
        else:
            lf.base = lf.addr = hx(key)
            lf.off = 0
            lf.array = False
            lf.stride = 0
        leaves.append(lf)
        leaf_atoms.append((lf.addr, lf.w, lf.ctype))
    report['leaf_atoms'] = leaf_atoms
    report['skipped'] = skipped
    report['skipped_bytes'] = skipped_bytes
    report['heap_blocks'] = heap_blocks
    report['addr_passed'] = addr_passed
    report['static_rows'] = static_rows
    return leaves


def curated_arrays():
    out = {}
    for r in tsv(os.path.join(DATA, 'arrays.tsv')):
        if r[0] == 'base':
            continue
        out[hx(r[0])] = dict(stride=hx(r[1]), count=int(r[2]) if r[2] else None, path=r[3], struct=r[4])
    for r in tsv(os.path.join(DATA, 'array_real_counts.tsv')):
        if r[0] == 'base':
            continue
        b, s, c = hx(r[0]), hx(r[1]), int(r[2])
        out.setdefault(b, dict(stride=s, count=None, path=None, struct=None))
        if out[b]['stride'] == s:
            out[b]['count'] = c
    # the audit's rule R6: six cars (the eight of arrays.tsv run into the level-object pool at 0x8014D280)
    if 0x8014A250 in out:
        out[0x8014A250]['count'] = 6
    return out


# ---------------------------------------------------------------------------------------------------- roots
def build_roots(leaves, cur, names, report):
    # group by (root key): first path component up to and including the first variable subscript
    groups = collections.OrderedDict()
    for lf in leaves:
        cs = lf.comps
        vpos = None
        for i, (_, subs) in enumerate(cs):
            if any(not s.isdigit() for s in subs):
                vpos = i
                break
        if lf.array and vpos is None:
            # an array region with no variable subscript in the path (literal indices only): keep it a single instance
            lf.array = False
            lf.addr = lf.base + lf.off
            lf.base = lf.addr
            lf.off = 0
        if vpos is None:
            rootname = cs[0][0]
            rest = cs[1:]
            lf.array = False
        else:
            rootname = '_'.join([c[0] for c in cs[:vpos + 1]])
            rest = cs[vpos + 1:]
            if vpos == len(cs) - 1:
                rest = []          # the variable subscript is on the leaf itself: array of scalars
            if not lf.array:
                continue
        key = (rootname, (lf.base, lf.stride) if lf.array else None)
        groups.setdefault(key, []).append((lf, vpos, rest))
    roots = []
    # single-instance groups of one name at far-apart addresses: split
    split = []
    for (rn, base), lst in groups.items():
        if base is not None:
            split.append((rn, base, lst))
            continue
        lst.sort(key=lambda x: x[0].addr)
        cur_g = [lst[0]]
        for it in lst[1:]:
            if it[0].addr - (cur_g[-1][0].addr + cur_g[-1][0].w) > 0x1000:
                split.append((rn, None, cur_g))
                cur_g = [it]
            else:
                cur_g.append(it)
        split.append((rn, None, cur_g))
    byname = collections.Counter(s[0] for s in split)
    wanted = set()
    # of several blocks of one name the curated array / the best-used one keeps the plain name
    best = {}
    for rn, base, lst in split:
        cs = cur.get(base[0]) if base is not None else None
        score = (1 if (cs and cs.get('path') == rn and cs['stride'] == base[1]) else 0, sum(l[0].weight for l in lst))
        if rn not in best or score > best[rn][0]:
            best[rn] = (score, base, lst[0][0].addr)
    for rn, base, lst in split:
        r = Root(rn)
        r.array = base is not None
        first = lst[0][0]
        if r.array:
            r.base, r.stride = base
        else:
            r.base = min(l[0].addr for l in lst)
        want = rn
        if byname[rn] > 1 and not (best[rn][1] == base and best[rn][2] == lst[0][0].addr):
            if ('%08X' % r.base) not in rn.upper():
                want = '%s_%08X' % (rn, r.base)
            if want in wanted:
                want = '%s_s%X' % (want, r.stride)
        wanted.add(want)
        r.cname_want = want
        r.items = lst
        roots.append(r)
    return roots


def finish_root_members(r, cur, names, report, rec_extra):
    """turn the leaves of a root into a Struct (or a scalar / scalar array)"""
    items = r.items
    cs = cur.get(r.base)
    ctype_name = None
    if r.array and cs and cs['stride'] == r.stride:
        ctype_name = cs['struct']
    members = []
    for lf, vpos, rest in items:
        off = lf.off if r.array else lf.addr - r.base
        # member name and shape from the remaining path components
        if not rest:
            # the leaf is the root itself: scalar, or element of an array of scalars
            members.append(Member('', lf.ctype, off, lf.w, 1, None, lf.weight, lf.named, lf.src))
            members[-1].lit = None
            continue
        idents = []
        shape_lit = None
        shape_var = False
        for i, (nm, subs) in enumerate(rest):
            idents.append(nm)
            last = i == len(rest) - 1
            for s in subs:
                if last:
                    if s.isdigit():
                        shape_lit = int(s)
                    else:
                        shape_var = True
                else:
                    idents.append(s if s.isdigit() else 'v' + s)
        nm = '_'.join(idents)
        m = Member(nm, lf.ctype, off, lf.w, 1, None, lf.weight, lf.named, lf.src)
        if shape_var:
            m.count = -1
            m.es = lf.inner if lf.inner and lf.inner >= lf.w else lf.w
        elif shape_lit is not None:
            m.lit = shape_lit
            m.off = off - shape_lit * lf.w
            m.count = shape_lit + 1
        members.append(m)
    return members, ctype_name


def merge_members(members):
    """one member per name+shape: literal-index rows of one array merge, duplicates of one name keep the best-used"""
    byname = collections.OrderedDict()
    for m in members:
        byname.setdefault(m.name, []).append(m)
    out = []
    for nm, lst in byname.items():
        if len(lst) == 1:
            out.append(lst[0])
            continue
        # literal-index rows of one array: same base offset and width
        lits = [m for m in lst if m.lit is not None]
        rest = [m for m in lst if m.lit is None]
        if lits:
            groups = collections.defaultdict(list)
            for m in lits:
                groups[(m.off, m.w, m.ctype)].append(m)
            for (o, w, ct), g in groups.items():
                mm = Member(nm, ct, o, w, max(x.count for x in g), None, sum(x.weight for x in g), any(x.named for x in g), g[0].src)
                out.append(mm)
        out.extend(rest)
    return out


def uniquify(members, names):
    used = collections.Counter()
    for m in members:
        used[m.name] += 1
    seen = collections.Counter()
    for m in members:
        if not m.name:
            continue
        if used[m.name] > 1:
            seen[m.name] += 1
            m.name = '%s_%X' % (m.name, m.off)
        if m.name in KEYWORDS:
            m.name += '_'
    # still duplicate after the offset suffix (same name, same offset, different width)
    seen2 = set()
    for m in members:
        n = m.name
        while n in seen2:
            n += '_'
        m.name = n
        seen2.add(n)


def resolve_array_counts(members, extent):
    """variable-index array members: the number of elements that fit before the next member / the end of the element"""
    others = sorted(members, key=lambda m: m.off)
    for m in members:
        if m.count != -1:
            continue
        k = 1
        limit = extent if extent else m.off + MAX_ARRAY_GAP
        while True:
            lo = m.off + k * m.es
            hi = lo + m.w
            if hi > limit or k >= 4096:
                break
            clash = False
            for o in others:
                if o is m or o.lo() >= hi:
                    continue
                if o.count == -1:
                    continue
                if any(a < hi and lo < b for a, b in (o.ranges() if o.count < 64 else [(o.off, o.hi())])):
                    clash = True
                    break
            if clash:
                break
            k += 1
        m.count = k


def uint_of(w):
    return {1: 'u8', 2: 'u16', 4: 'u32', 8: 'u64'}[w]


def cluster_unions(kept, views):
    """Differently sized overlapping accesses of scalars become union views that the serializer writes back correctly.
    A cluster is a set of scalar members that overlap each other (transitively). Its storage is one scalar of the width
    L = 1, 2, 4 or 8 that covers it (the widest member when one has that width, else a new unsigned member); the serializer
    fills and writes back that member only. The narrower members are laid out inside it in anonymous structs, in reversed byte
    order (a member of width w at N64 offset o inside the window [lo, lo + L) is at native offset L - (o - lo) - w: the N64
    side is big-endian, the host little-endian, so reversing the window makes every nested access value-exact).
    Clusters wider than 8 bytes, or with a pointer, an array or a `bytes` member in them, stay views."""
    sc = [m for m in kept if m.count == 1 and m.ctype not in ('bytes', 'ptr', 'fn')]
    sv = [v for v in views if v.count == 1 and v.ctype not in ('bytes', 'ptr', 'fn')]
    if not sv:
        return kept, views
    items = sorted(sc + sv, key=lambda m: (m.off, -m.w))
    clusters = []
    for m in items:
        if clusters and m.off < clusters[-1][1]:
            clusters[-1][0].append(m)
            clusters[-1][1] = max(clusters[-1][1], m.off + m.w)
        else:
            clusters.append([[m], m.off + m.w])
    names = set(m.name for m in kept) | set(v.name for v in views)
    ext = max([m.hi() if m.ctype != 'bytes' else m.off + m.count for m in kept + views] + [0])
    occ = [None] * (ext + 8)            # byte -> the kept member that covers it
    for m in kept:
        if m.ctype == 'bytes':
            for x in range(m.off, m.off + m.count):
                occ[x] = m
        else:
            for a_, b_ in m.ranges():
                for x in range(a_, b_):
                    occ[x] = m
    kept_ids = {id(m): m for m in kept}
    view_ids = {id(v): v for v in views}
    for mems, hi in clusters:
        if not any(id(m) in view_ids for m in mems):
            continue
        lo = min(m.off for m in mems)
        span = hi - lo
        if span > 8:
            continue
        L = 1 if span == 1 else 2 if span <= 2 else 4 if span <= 4 else 8
        mem_ids = set(id(m) for m in mems)
        ok = False
        for wlo in ((lo & ~(L - 1)), lo):
            if wlo <= lo and wlo + L >= hi:
                if all(occ[x] is None or id(occ[x]) in mem_ids for x in range(wlo, wlo + L)):
                    ok = True
                    break
        if not ok:
            continue
        whole = None
        for m in sorted(mems, key=lambda m: (-m.weight, -int(m.named))):
            if m.off == wlo and m.w == L and id(m) in kept_ids:
                whole = m
                break
        if whole is None:
            cand = [m for m in mems if m.off == wlo and m.w == L]
            if cand:
                whole = max(cand, key=lambda m: (m.weight, int(m.named)))
                view_ids.pop(id(whole), None)
                kept_ids[id(whole)] = whole
            else:
                nm = 'unk_%X' % wlo
                while nm in names:
                    nm += '_'
                names.add(nm)
                whole = Member(nm, uint_of(L), wlo, L, 1, None, 0, False, 'union storage')
                kept_ids[id(whole)] = whole
        rest = [m for m in mems if m is not whole and not (m.off == wlo and m.w == L)]
        same = [m for m in mems if m is not whole and m.off == wlo and m.w == L]
        for m in same:
            view_ids.pop(id(m), None)
            kept_ids.pop(id(m), None)
            if (m.name, m.ctype) not in whole.alts and m.ctype != whole.ctype:
                whole.alts.append((m.name, m.ctype))
            whole.alts.extend(m.alts)
        layers = []
        for m in sorted(rest, key=lambda m: (-m.weight, -int(m.named), m.off)):
            view_ids.pop(id(m), None)
            kept_ids.pop(id(m), None)
            noff = L - (m.off - wlo) - m.w
            ent = (m.name, m.ctype, noff, m.w, m.off, list(m.alts))
            for ly in layers:
                if all(e[2] + e[3] <= noff or noff + m.w <= e[2] for e in ly):
                    ly.append(ent)
                    break
            else:
                layers.append([ent])
        # accessed bytes of the cluster that no narrower member names (a wide view over bytes nothing else touches): u8 members
        cov = set()
        for m in rest:
            cov.update(range(m.off, m.off + m.w))
        for o in range(lo, hi):
            if o not in cov and not any(m.off == o and m.w == 1 for m in same):
                noff = L - (o - wlo) - 1
                ent = ('raw_%X' % o, 'u8', noff, 1, o, [])
                for ly in layers:
                    if all(e[2] + e[3] <= noff or noff + 1 <= e[2] for e in ly):
                        ly.append(ent)
                        break
                else:
                    layers.append([ent])
        whole.altst = [sorted(ly, key=lambda e: e[2]) for ly in layers]
        for x in range(wlo, wlo + L):
            occ[x] = whole
    new_kept = [m for m in kept_ids.values()]
    new_views = [v for v in view_ids.values()]
    return new_kept, new_views


def settle_struct(members, report_views):
    """overlap resolution. Returns (kept members, views)"""
    order = sorted(members, key=lambda m: (-m.weight, -int(m.named), m.off, m.w))
    kept = []
    views = []
    ext = max((m.hi() if m.ctype != 'bytes' else m.off + m.count for m in members), default=0)
    occ = [0] * (ext + 1)       # byte -> index + 1 of the kept member that covers it

    def spans(m):
        return [(m.off, m.off + m.count)] if m.ctype == 'bytes' else m.ranges()
    for m in order:
        hit = set()
        for a, b in spans(m):
            for x in range(a, b):
                if occ[x]:
                    hit.add(occ[x])
        clash = [kept[i - 1] for i in sorted(hit)]
        if not clash:
            kept.append(m)
            for a, b in spans(m):
                for x in range(a, b):
                    occ[x] = len(kept)
            continue
        # a same-shape view of one kept member becomes an alternative of its union
        for k in clash:
            if len(clash) == 1 and k.off == m.off and k.w == m.w and k.count == m.count and k.es == m.es and k.ctype != 'bytes' \
               and m.ctype != 'bytes' and 'ptr' not in (k.ctype, m.ctype) and 'fn' not in (k.ctype, m.ctype):
                if (m.name, m.ctype) not in k.alts and m.ctype != k.ctype:
                    k.alts.append((m.name, m.ctype))
                if not k.named and m.named:
                    k.name = m.name if False else k.name
                break
        else:
            views.append(m)
            continue
        if not any(k.off == m.off and k.w == m.w and k.count == m.count for k in clash):
            views.append(m)
    kept, views = cluster_unions(kept, views)
    # bytes of views no kept member covers
    cover = []
    for k in kept:
        cover.extend(k.ranges())
    cover.sort()
    merged = []
    for a, b in cover:
        if merged and a <= merged[-1][1]:
            merged[-1][1] = max(merged[-1][1], b)
        else:
            merged.append([a, b])

    def covered(a, b):
        # uncovered pieces of [a, b)
        out = []
        pos = a
        for x, y in merged:
            if y <= pos:
                continue
            if x >= b:
                break
            if x > pos:
                out.append((pos, x))
            pos = max(pos, y)
            if pos >= b:
                break
        if pos < b:
            out.append((pos, b))
        return out
    extra = []
    for v in views:
        for a, b in v.ranges():
            for x, y in covered(a, b):
                extra.append((x, y))
    extra.sort()
    pieces = []
    for a, b in extra:
        if pieces and a <= pieces[-1][1]:
            pieces[-1][1] = max(pieces[-1][1], b)
        else:
            pieces.append([a, b])
    # the pieces must not overlap kept members (they were computed against the cover, so they do not)
    for a, b in pieces:
        # a piece that is a whole number of elements of one view (a scalar or an array) keeps that view's scalar type
        done = False
        for v in views:
            if v.ctype in ('bytes', 'ptr', 'fn') or v.w < 1:
                continue
            for k in range(v.count):
                lo_ = v.off + k * v.es
                if lo_ <= a < lo_ + v.w and (a - lo_) % v.w == 0 and v.es == v.w and (b - a) % v.w == 0 and a >= v.off and b <= v.off + v.count * v.es:
                    kept.append(Member('raw_%X' % a, v.ctype, a, v.w, (b - a) // v.w, v.w, 0, False, 'view bytes'))
                    done = True
                    break
            if done:
                break
        if not done:
            kept.append(Member('raw_%X' % a, 'u8', a, 1, b - a, 1, 0, False, 'view bytes'))
    return kept, views


SPEC_STRUCTS = {}   # spec struct name -> Struct (nested members resolve their element struct here)


def layout_struct(st, names):
    for m in st.members:
        if m.ctype == 'nested' and m.innerst is None:
            m.innerst = SPEC_STRUCTS[m.inner]
            if not m.innerst.native_size:
                layout_struct(m.innerst, names)
            if m.es is None or m.es == 0:
                m.es = m.innerst.n64_size
    ms = sorted(st.members, key=lambda m: (m.off, m.w))
    allm = sorted(ms + st.native_extra, key=lambda m: (m.off, m.w, m.ctype == 'native'))
    off = 0
    end = 0
    al = 1
    for m in allm:
        if m.ctype == 'native' and m.src[1] == 'line':
            a, sz = 1, 0
        elif m.ctype == 'native':
            m.ctype = m.src[1]
            a, sz = m.align(), m.csize()
            m.ctype = 'native'
        else:
            a, sz = m.align(), m.csize()
        if m.ctype != 'native' and m.calts and any(t.endswith('*') for t, n in m.calts):
            a, sz = max(a, 8), max(sz, 8)       # a C-only pointer alternative widens the union
        off = (off + a - 1) // a * a
        if m.at is not None:
            off = m.at
        m.native_off = off
        off += sz
        end = max(end, off)
        al = max(al, a)
    st.native_size = (end + al - 1) // al * al
    if st.native_fixed is not None:
        st.native_size = st.native_fixed
    st.align = al
    st.members = ms


# ---------------------------------------------------------------------------------------------------- the spec
_SPEC_LINES = []


def spec_lines():
    """every line of tools/native/heap_types.spec as (code, attrs, cc): code is the line without its `#` comment (indentation kept);
    attrs {key: value} are the ` | key=value` parts of the line (presentation and table details of a member, a root or a struct: see the
    spec's header); cc is the text after `;;`, a C comment written verbatim (leading blanks included) after the declaration the line makes"""
    if not _SPEC_LINES:
        for raw in open(SPEC):
            raw = raw.rstrip('\n')
            cc = None
            if ';;' in raw:
                raw, cc = raw.split(';;', 1)
            code = raw.split('#')[0]
            attrs = {}
            if ' | ' in code:
                parts = code.split(' | ')
                code = parts[0]
                for a in parts[1:]:
                    k, _, v = a.strip().partition('=')
                    attrs[k] = v
            _SPEC_LINES.append((code.rstrip(), attrs, cc, raw))
    return [(c, a, cc) for (c, a, cc, raw) in _SPEC_LINES]


def spec_raw_lines():
    """the spec's lines with their `#` comments (text directives that may hold a `#`: cdoc, @c, @assert, text)"""
    spec_lines()
    return [raw for (c, a, cc, raw) in _SPEC_LINES]


# ---------------------------------------------------------------------------------------------------- records
def load_record_fields():
    rows = [r for r in csv.reader((l for l in open(os.path.join(REF, 'names', 'rec_fields.tsv')) if not l.startswith('#')), delimiter='\t')]
    h = rows[0]
    return [dict(zip(h, r)) for r in rows[1:]]


SPEC_KIND = {'s8': '1:s', 'u8': '1:u', 's16': '2:s', 'u16': '2:u', 's32': '4:s', 'u32': '4:u', 'f32': '4:f'}


def load_spec_fields():
    """`field TYPE OFFSET KIND NAME` lines of the spec: one more member of a record type of rec_fields.tsv (offset = N64 offset in the
    record), for an offset the access tables left to a placeholder block of the same bytes. Rows in the shape of rec_fields.tsv."""
    rows = []
    for l, at, cc in spec_lines():
        f = l.split()
        if len(f) >= 5 and f[0] == 'field' and not l[0].isspace():
            rows.append(dict(type=f[1], offset=str(int(f[2], 0)), width_kind=SPEC_KIND[f[3]], struct_name='', field_name=f[4],
                             c_type=f[3], confidence='spec', source='heap_types.spec', guess=''))
    return rows


def load_record_maps():
    out = {}
    for r in tsv(os.path.join(DATA, 'record_struct_map.tsv')):
        if r[0] == 'record_type':
            continue
        out[r[0]] = dict(struct=r[1], root=r[2], base_offset=r[3], conf=r[4], evidence=r[8] if len(r) > 8 else '')
    return out


def load_ptr_targets():
    """(record type, offset) -> target record type from record_layouts.tsv (4:ptr rows)"""
    out = {}
    for r in tsv(os.path.join(DATA, 'record_layouts.tsv')):
        if r[0] == 'record_type' or r[2] != '4:ptr' or not r[5]:
            continue
        best = None
        for c in r[5].split(';'):
            if ':' not in c:
                continue
            t, n = c.rsplit(':', 1)
            t = t.lstrip('?')
            try:
                n = int(n)
            except ValueError:
                continue
            if best is None or n > best[1]:
                best = (t, n)
        if best:
            out[(r[0], int(r[1]))] = best[0]
    return out


def load_global_ptrs():
    out = set()
    for r in tsv(os.path.join(DATA, 'pointer_fields.tsv')):
        m = re.match(r'\*\[(0x[0-9A-Fa-f]+)\]$', r[0])
        if m:
            out.add(hx(m.group(1)))
    return out


# ---------------------------------------------------------------------------------------------------- assembly
class Model:
    pass


SPEC = os.path.join(HERE, 'heap_types.spec')
FIXED_ROOTS = set()   # spec roots with a declared count
PTR_ROOT_T = {}     # `ptrglobal NAME TARGET` lines of the spec: the pointee of a global pointer word (a root of kind ptr), by root name
EXT_TYPES = set()   # `ext:NAME` pointer targets of the spec: C types of the loaders (NlFontMetrics, ...) the model only points at; types.h forward-declares them


def resolve_ptr(o, t, typed):
    """the pointee of a pointer member or root from its spec target: a struct or record type (the serializer target), a scalar (`u16`), a loader type
    (`ext:NAME`), `const:X` (X declared const), `c:TYPE` (the C pointee only: no serializer target, the word is imported as a plain pointer)"""
    o.cconst = t.startswith('const:')
    if o.cconst:
        t = t[6:]
    if t.startswith('c:'):
        o.ptype, o.target = t[2:], None
        return
    tgt = typed.get(t)
    o.ptype = ptype_of(t, tgt)
    o.target = tgt if (tgt is not None and '+' not in t) else None


def ptype_of(target, tgt):
    """the C type of a pointer to something that is no struct of the model: a scalar (`u16`) or a loader type (`ext:NlProfile`)"""
    if tgt is not None:
        return None
    if target in SIZE:
        return target
    if target.startswith('ext:'):
        EXT_TYPES.add(target[4:])
        return target[4:]
    return None


ROOT_ATTRS = {}      # root name (the state-map name or the final C name) -> (attrs, C comment): `rootattr NAME | key=value ;;TEXT` lines and the
                    # attributes of global / root / array lines. src= w= (the source and weight columns of its native_layout.tsv row), kind=K (the
                    # kind of a scalar root: ptr for an address word), ctype=TYPE (the C pointee of a ptr root), fn=FNTYPE (a function-pointer
                    # root), late (declared and defined after the others), macro=PTR_ROOT|TEXT_ROOT (its layout_roots row as that macro)
ROOT_ADDS = []       # `addroot` lines: (name, address, kind or struct, count, stride)
RAW_GAP = {}         # `rawgap ADDR N`: N store bytes left unused before the run at ADDR
RAW_ADD = []         # `rawadd LO HI`: N64 bytes [LO, HI) that are untyped runs (bytes a lane gave back to the runs)
RAW_DROP = []        # `rawdrop LO HI`: N64 bytes [LO, HI) that leave the untyped runs (a lane removed them: no native code reads them)
KEEP_STRUCT = {}     # `keepstruct BLOCK [SIZE]`: a placeholder block of one member stays a struct (of N64 size SIZE) instead of a plain root
STRUCT_ATTRS = []    # `structattr` lines: a Struct holding the attributes and the @c / @assert / native lines for the struct of that final name
MEMBER_EDITS = []    # `addmember STRUCT NAME OFF KIND [TARGET] | ... ;;TEXT` / `delmember STRUCT NAME`: members added to / removed from a final struct
MEMBER_ATTRS = []    # `memberattr STRUCT MEMBER | key=value ;;TEXT`: the attributes of a member the spec does not make (applied to the final names)
SPEC_TEXT_DIRECTIVES = ('mdtext', 'addmember', 'delmember', 'cbgroup', 'cbtext', 'cbhtext', 'memberattr', 'rootattr', 'hinclude', 'cinclude', 'htypedef', 'cdoc', 'cdoc+', 'cdoc=', 'place', 'text', 'rgroup', 'bssclear', 'ctail')
FN_CC = {}          # the ;;comment of a fntype line
FN_TYPES = {}       # `fntype` lines of the spec: name -> (return type, parameter list in parentheses)
CALLBACKS = []      # `callback` lines of the spec: (fn type, ROM address, C name)
CB_GROUPS = []      # [heading comment, layout_callbacks.c lines, layout_callbacks.h lines] per `cbgroup` (the first: the lines before any cbgroup)
CB_GROUP = {}       # callback address -> its group
CB_ADAPTER = {}     # callback address -> 'hand' (adapter written by a cbtext) or None
FNALTS = []         # `fnalt` lines of the spec: (record, N64 offset, alternative name, fn type)
LATE_PTRF = []      # `ptrfield` lines whose record type is made by the placeholder pass (a struct of access-trace members): applied there
ARRAY_COUNTS = []   # `arraycount TYPE BASE COUNT` lines of the spec: the extent of a record array the game allocates (emit_layout_c: layout_array_counts)
CNT_OVERRIDE = {}   # `count BLOCK N` lines of the spec: the real element count of an array block whose trace-based count is too small


PRES = {'mdtext': [], 'hinclude': [], 'cinclude': [], 'htypedef': [], 'cdoc': {}, 'place': {}, 'text': [], 'rgroup': [], 'bssclear': [], 'ctail': []}


def load_presentation():
    """the presentation lines of the spec (what types.h and native_layout.c say beyond the tables):
      hinclude TEXT            `#include TEXT` in types.h after <stddef.h> (;;comment after it)
      cinclude TEXT            `#include TEXT` at the top of native_layout.c
      htypedef TEXT            `typedef TEXT` in types.h after the function-pointer types (;;comment)
      cdoc / cdoc+ / cdoc= NAME TEXT   the comment over struct NAME: cdoc TEXT follows the generated `N bytes native, M bytes N64` (TEXT starts with
                               its separator, `. ` or `; `), cdoc+ adds a line ` * TEXT`, cdoc= replaces what follows `NAME: `
      place NAME after OTHER   types.h defines struct NAME right after struct OTHER
      rootattr NAME | k=v ...  attributes of a root (ROOT_ATTRS); ;;comment after its extern declaration
      rgroup NAME after ROOT | roots=A,B,...   the roots A, B.. are declared together after ROOT in types.h (and at the end of the definitions
                               of native_layout.c) under the heading comment ;;TEXT
      bssclear FUNC LO HI ;;TEXT   native_layout.c: FUNC() zeroes every root and untyped run in [LO, HI) (the overlay loader's bss clear), TEXT its comment
      ctail TEXT               a line at the end of native_layout.c
      text FILE after|before ANCHOR ;;LINE   a line of FILE (h: types.h, c: native_layout.c) put after / before the line ANCHOR (moved when the
                               generated text has LINE already)"""
    for l, at, cc, raw in _SPEC_LINES:
        f = l.split()
        if not f or l[0] in ' \t':
            continue
        k = f[0]
        rest = raw.split(None, 1)[1] if len(raw.split(None, 1)) > 1 else ''
        if k == 'memberattr':
            MEMBER_ATTRS.append((f[1], f[2], at, cc))
        elif k == 'addmember':
            MEMBER_EDITS.append(('add', f[1], (f[2], int(f[3], 0), f[4], f[5] if len(f) > 5 else '', at, cc)))
        elif k == 'delmember':
            MEMBER_EDITS.append(('del', f[1], f[2]))
        elif k == 'rootattr':
            old = ROOT_ATTRS.get(f[1], ({}, None))
            ROOT_ATTRS[f[1]] = (dict(old[0], **at), cc if cc is not None else old[1])
        elif k in ('hinclude', 'cinclude', 'htypedef', 'ctail', 'mdtext'):
            PRES[k].append((l.split(None, 1)[1] if k not in ('ctail', 'mdtext') else (cc or ''), cc))
        elif k in ('cdoc', 'cdoc+', 'cdoc='):
            name, text = rest.split(' ', 1) if ' ' in rest else (rest, '')
            PRES['cdoc'].setdefault(name, []).append((k, text))
        elif k == 'place':
            PRES['place'][f[1]] = f[3]
        elif k == 'rgroup':
            PRES['rgroup'].append((f[1], f[3], at.get('roots', '').split(','), cc))
        elif k == 'bssclear':
            PRES['bssclear'].append((f[1], int(f[2], 0), int(f[3], 0), cc))
        elif k == 'text':
            g = raw.split()          # the anchor may hold a `#` (an #include line): read without the comment strip
            PRES['text'].append((g[1], g[2], ' '.join(g[3:]) if len(g) > 3 else '', cc))


def load_spec(names):
    """structs, global scalars and pointer fields of tools/native/heap_types.spec (what no access table has).
    Returns (structs, globals [(name, addr, kind, count)], ptrfields [(record type, offset, target type)],
    spec roots [(form, name, addr, struct or kind, count, stride)])"""
    out = []
    glob = []
    ptrf = []
    sroots = []
    st = None
    spec_lines()
    for l, at, cc, raw in _SPEC_LINES:
        if not l.strip():
            continue
        f = l.split()
        if f[0] == 'extend':             # `extend BLOCK`: members added to a generated block or record type (parse_extends)
            st = None
            continue
        if l[0] in ' \t':               # an indented line is a member of the current struct (its name may be `count`, `root`, ...)
            if st is None:
                continue
            if f[0] in ('@c', '@assert', '@assert+'):
                # the C body of a struct written by hand (`@c`: one line, after four blanks) and its layout asserts (`@assert`: all of them,
                # `@assert+`: after the generated ones); the members still give the table rows, `| at=N` their native offsets
                t = raw.split(f[0], 1)[1]
                t = t[1:] if t.startswith(' ') else t
                (st.cbody if f[0] == '@c' else st.casserts if f[0] == '@assert' else st.casserts_more).append(t)
                continue
            f = ['\x00member'] + f
        if f[0] in SPEC_TEXT_DIRECTIVES:     # presentation lines (read by load_presentation)
            st = None
            continue
        if f[0] == 'global':
            glob.append((f[1], int(f[2], 0), f[3], int(f[4], 0) if len(f) > 4 else 1, at, cc))
            continue
        if f[0] == 'ptrfield':
            ptrf.append((f[1], int(f[2], 0), f[3]))
            continue
        if f[0] in ('fntype', 'callback', 'fnalt'):     # read by parse_fn_decls
            st = None
            continue
        if f[0] == 'field':             # read by load_spec_fields: a member of an existing record type
            continue
        if f[0] in ('root', 'array'):
            # root NAME ADDR STRUCT COUNT [STRIDE]: a global array of a spec struct (stride defaults to the struct's N64 size)
            # array NAME ADDR KIND COUNT [STRIDE]: a global array of scalars (stride defaults to the width)
            # a trailing `fixed` keeps the declared count (extend_arrays does not grow the array over bytes the sessions touched)
            if f[-1] == 'fixed':
                FIXED_ROOTS.add(f[1])
                f = f[:-1]
            sroots.append((f[0], f[1], int(f[2], 0), f[3], int(f[4], 0), int(f[5], 0) if len(f) > 5 else 0, at, cc))
            continue
        if f[0] == 'arraycount':
            # arraycount TYPE BASE COUNT[*MUL][+ADD] | block: the records of TYPE start at the pointer BASE and number COUNT (a member the game keeps, or a
            # number) times MUL plus ADD; `block`: as many as fill the heap block at BASE (its header's size)
            ARRAY_COUNTS.append((f[1], f[2], f[3], cc))
            continue
        if f[0] == 'count':
            CNT_OVERRIDE[f[1]] = int(f[2], 0)
            continue
        if f[0] == 'ptrglobal':
            PTR_ROOT_T[f[1]] = f[2]
            continue
        if f[0] == 'addroot':
            ROOT_ADDS.append((f[1], int(f[2], 0), f[3], int(f[4], 0), int(f[5], 0) if len(f) > 5 else 0))
            ROOT_ATTRS[f[1]] = (dict(ROOT_ATTRS.get(f[1], ({}, None))[0], **at), cc)
            continue
        if f[0] == 'rawgap':
            RAW_GAP[int(f[1], 0)] = int(f[2], 0)
            continue
        if f[0] in ('rawdrop', 'rawadd'):
            (RAW_DROP if f[0] == 'rawdrop' else RAW_ADD).append((int(f[1], 0), int(f[2], 0)))
            continue
        if f[0] == 'keepstruct':
            KEEP_STRUCT[f[1]] = int(f[2], 0) if len(f) > 2 else 0
            continue
        if f[0] == 'structattr':
            # `structattr NAME | ...` + indented @c / @assert / native: lines: attributes of a struct the spec does not make (applied to the final name)
            st = Struct(f[1])
            struct_attrs(st, at, cc)
            STRUCT_ATTRS.append(st)
            continue
        if f[0] == 'struct':
            st = Struct(names.ident(f[1], 'type'))
            st.n64_size = int(f[2], 0)
            if len(f) > 3 and f[3] == 'heap':       # `struct NAME SIZE heap`: a heap block of SIZE bytes (n64_obj_at makes objects of it)
                st.heap_size = st.n64_size
                st.rec_type = f[1]
            st.spec = True
            struct_attrs(st, at, cc)
            out.append(st)
            SPEC_STRUCTS[f[1]] = st
            SPEC_STRUCTS[st.name] = st
            continue
        f = f[1:] if f[0] == '\x00member' else f
        nm, off, kind = f[0], int(f[1], 0), f[2]
        m = spec_member(nm, off, kind, f[3] if len(f) > 3 else '', at, cc)
        if m.ctype == 'native':
            st.native_extra.append(m)
        else:
            st.members.append(m)
    # a spec struct whose members share bytes (the same word read as two kinds by two users of the record, e.g. CarSlot +12 as s32 / f32) is
    # settled like a generated one: the best member is kept and a same-shape view becomes an alternative of its union
    for st in out:
        spans = sorted((m.off, m.off + (m.count if m.ctype == 'bytes' else (m.count - 1) * (m.es or m.w) + m.w)) for m in st.members)
        if any(spans[i][1] > spans[i + 1][0] for i in range(len(spans) - 1)):
            st.members, views = settle_struct(st.members, [])
            st.views = [(v.name, v.ctype, v.off, v.w, v.count, v.es) for v in views]
    return out, glob, ptrf, sroots


_SPEC_SIZES = {}


def spec_sizes():
    """`struct NAME SIZE` lines of the spec: the N64 size of every spec struct (a nested member needs it before the structs are made)"""
    if not _SPEC_SIZES:
        for l, at, cc in spec_lines():
            f = l.split()
            if len(f) >= 3 and f[0] == 'struct' and l[0] == 's':
                _SPEC_SIZES[f[1]] = int(f[2], 0)
    return _SPEC_SIZES


def struct_attrs(st, at, cc):
    """the ` | key=value` attributes of a `struct` line: native=N (the native size of a struct whose C body is written by hand), late (the struct
    comes after every generated one: its struct id and its place in the tables), alias=TYPE (types.h makes the name a typedef of TYPE, a struct
    the C code shares: the rows are this struct's, the native layout TYPE's)"""
    st.native_fixed = int(at['native'], 0) if 'native' in at else None
    st.late = 'late' in at
    st.ext = 'extern' in at      # extern: a record type whose C struct another header defines (a loader's): types.h declares and defines nothing for it
    st.alias = at.get('alias')
    st.span = int(at['span'], 0) if 'span' in at else None      # span=N: the N64 bytes its layout_structs row claims (a lane's value)
    st.alias_cc = cc


def spec_member(nm, off, kind, target='', at=None, cc=None):
    """one spec member: `KIND`, `KIND[N]` (elements one width apart) or `KIND[N:ES]` (N elements ES bytes apart), or `ptr TARGET`.
    `native:KIND [TARGET]` is a member only the native struct has (no N64 bytes, no table row: the heap arena of heap.h); OFF places it
    among the members (after the members below OFF). Attributes (` | key=value`): src= and w= (the source and weight columns of its rows),
    at=N (native offset), flag=NAME (the flags of its layout_members row), alt=TYPE NAME (a C-only union alternative, `;`-separated for more);
    `;;TEXT` a C comment after its declaration"""
    at = at or {}
    if kind == 'native:line':
        # a line of the C body only (its ;;TEXT, a comment over the native-only members)
        m = Member(nm, 'u8', off, 0, 1, None, 0, True, ('native', 'line'))
        m.ctype, m.cc = 'native', cc
        return m
    if kind.startswith('native:'):
        m = spec_member(nm, off, kind[7:], target, at, cc)
        m.src = ('native', m.ctype)
        m.ctype = 'native'
        return m
    cnt, es = 1, None
    if kind.endswith(']'):
        kind, cnt = kind[:-1].split('[')
        if ':' in cnt:
            cnt, es = cnt.split(':')
            es = int(es, 0)
        cnt = int(cnt)
    if kind == 'bytes':
        m = Member(nm, 'bytes', off, 1, cnt, 1, 20, True, 'heap_types.spec')      # `bytes[N]`: N bytes of no layout (a u8[N] member of kind bytes)
    elif kind == 'ptr':
        m = Member(nm, 'ptr', off, 4, cnt, es, 20, True, 'heap_types.spec')
        m.target = target
    elif kind == 'fn':
        # a function pointer: `NAME OFF fn FNTYPE`; the N64 word is the ROM address of the function (layout_callbacks.c maps it)
        if target not in FN_TYPES:
            raise SystemExit('heap_types.spec: member %s: fn type %s is not declared by a fntype line' % (nm, target))
        m = Member(nm, 'fn', off, 4, cnt, es, 20, True, 'heap_types.spec')
        m.fnty = target
    elif kind not in SIZE:
        # a nested struct array: `STRUCT[N:ES]` (N elements of the spec struct STRUCT, ES bytes apart; ES defaults to the struct's N64 size).
        # The width is the struct's N64 size, resolved in finalize (resolve_nested); the serializer tables list the leaf members of every element.
        if kind not in spec_sizes():
            raise SystemExit('heap_types.spec: member %s: unknown type %s' % (nm, kind))
        m = Member(nm, 'nested', off, spec_sizes()[kind], cnt, es, 20, True, 'heap_types.spec')
        m.inner = kind
    else:
        m = Member(nm, kind, off, SIZE[kind], cnt, es, 20, True, 'heap_types.spec')
    member_attrs(m, at, cc)
    return m


def member_attrs(m, at, cc):
    if 'src' in at:
        m.src = at['src']
    if 'w' in at:
        m.weight = int(at['w']) if at['w'] else ''
    if 'at' in at:
        m.at = int(at['at'], 0)
    if 'flag' in at:
        m.flag = at['flag']
    if 'ctype' in at:
        m.cdt = at['ctype']
    if 'padname' in at:
        m.padn = at['padname']
    if 'alt' in at:
        m.calts = [tuple(x.strip().rsplit(' ', 1)) for x in at['alt'].split(';')]
    if cc is not None:
        m.cc = cc


def parse_fn_decls():
    """the function-pointer lines of the spec, read before any member is made: `fntype NAME RETURN (PARAMETERS)` (a function-pointer type:
    the typedef NAME is `RETURN (*)(PARAMETERS)`), `callback FNTYPE ROM_ADDRESS C_NAME` (the native function a ROM code address stands for: the table
    of game/native/layout_callbacks.c, read only by the serializer and the harness to compose the N64 word of a function pointer) and
    `fnalt RECORD OFFSET NAME FNTYPE` (the pointer member of RECORD at OFFSET holds a function of FNTYPE in some states: a union member NAME)"""
    FN_TYPES.clear()
    del CALLBACKS[:]
    del FNALTS[:]
    del CB_GROUPS[:]
    CB_GROUPS.append([None, [], []])
    for l, at, cc in spec_lines():
        if not l.strip() or l[0] in ' \t':
            continue
        f = l.split()
        if f[0] == 'cbgroup':
            # `cbgroup ;;HEADING`: the callbacks after it are declared in a group of their own in layout_callbacks.c (after a blank line and the heading)
            CB_GROUPS.append([cc, [], []])
            continue
        if f[0] in ('cbtext', 'cbhtext'):
            # a line of layout_callbacks.c (after the group's declarations and adapters) / layout_callbacks.h (after the adapters): ;;TEXT verbatim
            CB_GROUPS[-1][1 if f[0] == 'cbtext' else 2].append(cc if cc is not None else '')
            continue
        if f[0] == 'fntype':
            m_ = re.match(r'fntype\s+(\w+)\s+(.+?)\s*(\(.*\))\s*$', l.strip())
            if not m_:
                raise SystemExit('heap_types.spec: bad fntype line: %s' % l.strip())
            FN_TYPES[m_.group(1)] = (m_.group(2), m_.group(3))
            FN_CC[m_.group(1)] = cc
        elif f[0] == 'callback':
            # `callback FNTYPE ROM_ADDRESS NAME [RETURN (PARAMETERS)]`: with the trailing prototype NAME has that signature, not the one of FNTYPE
            # (a function of a file whose conversion is another lane's: layout_callbacks.c makes the adapter, which passes the N64 address of a pointer
            # the function still takes as an integer)
            m_ = re.match(r'callback\s+(\w+)\s+(\w+)\s+(\w+)\s*(?:(.+?)\s*(\(.*\)))?\s*$', l.strip())
            if not m_:
                raise SystemExit('heap_types.spec: bad callback line: %s' % l.strip())
            CALLBACKS.append((m_.group(1), int(m_.group(2), 0), m_.group(3), (m_.group(4), m_.group(5)) if m_.group(4) else None))
            CB_GROUP[int(m_.group(2), 0)] = len(CB_GROUPS) - 1
            CB_ADAPTER[int(m_.group(2), 0)] = at.get('adapter')      # `| adapter=hand`: the NAME_cb adapter is a cbtext of the group
        elif f[0] == 'fnalt':
            FNALTS.append((f[1], int(f[2], 0), f[3], f[4]))
    for (ty, addr, cn, proto) in CALLBACKS:
        if ty not in FN_TYPES:
            raise SystemExit('heap_types.spec: callback %s: no fntype %s' % (cn, ty))
    seen = {}
    for (ty, addr, cn, proto) in CALLBACKS:
        if addr in seen:
            raise SystemExit('heap_types.spec: callback address 0x%08X is listed twice (%s, %s)' % (addr, seen[addr], cn))
        seen[addr] = cn


def parse_extends():
    """`extend BLOCK` sections of the spec: {block or record type name: [Member]}. The members are added to the generated block (a root of
    the state map, or a record or heap type) before the overlaps are settled, with the weight of a named member; offsets are the N64
    offsets in the record (in the element for an array block)."""
    ext = {}
    cur = None
    for l, at, cc in spec_lines():
        if not l.strip():
            continue
        f = l.split()
        if f[0] == 'extend' and l[0] not in ' \t':
            cur = ext.setdefault(f[1], [])
            continue
        if l[0] not in ' \t':
            cur = None
            continue
        if cur is not None:
            cur.append(spec_member(f[0], int(f[1], 0), f[2], f[3] if len(f) > 3 else '', at, cc))
    return ext


def build_model():
    import bisect
    global extends, extends_used
    spec_lines()
    load_presentation()
    parse_fn_decls()
    extends, extends_used = parse_extends(), set()
    names = Names()
    report = {}
    leaves = load_leaves(report)
    cur = curated_arrays()
    gptrs = load_global_ptrs()
    roots = build_roots(leaves, cur, names, report)
    recs = load_record_fields() + load_spec_fields()
    rmap = load_record_maps()
    ptr_t = load_ptr_targets()
    by_root = {}
    for r in roots:
        by_root.setdefault(r.name, []).append(r)

    # --- members of every root (state map)
    for r in roots:
        r.members, r.ctype_name = finish_root_members(r, cur, names, report, None)
        r.pending = []

    # --- records: fields of record types that sit in a state-map root
    rec_skipped = collections.Counter()
    rec_unplaced = collections.OrderedDict()
    heap_types = collections.OrderedDict()
    rec_rows_by_type = collections.defaultdict(list)
    for row in recs:
        rec_rows_by_type[row['type']].append(row)
    for t, rows in rec_rows_by_type.items():
        if t.startswith('heap_'):
            heap_types[t] = rows
            continue
        if t.endswith('+*'):
            rec_skipped['T+* (interior base varies)'] += len(rows)
            rec_unplaced[t] = 'interior base varies (pointer walks sub-records)'
            continue
        info = rmap.get(t)
        mt = re.match(r'^(.+)\+(\d+)$', t)
        if not info and mt and mt.group(1) in rmap and rmap[mt.group(1)]['base_offset'] not in ('*',):
            # an interior piece of a record the map knows: Type+N is Type's bytes from N on
            base = rmap[mt.group(1)]
            info = dict(base)
            info['base_offset'] = str(int(base['base_offset']) + int(mt.group(2)))
        if not info:
            rec_skipped['no record_struct_map row'] += len(rows)
            rec_unplaced[t] = 'no record_struct_map row'
            continue
        rn = info['root']
        cand = by_root.get(rn, [])
        bo = info['base_offset']
        if bo == '*':
            rec_skipped['T+* (interior base varies)'] += len(rows)
            continue
        bo = int(bo)
        m = re.search(r'array (0x[0-9A-Fa-f]+) stride (0x[0-9A-Fa-f]+)', info['evidence'])
        m2 = re.search(r'base (0x[0-9A-Fa-f]+)', info['evidence'])
        if m:
            abase, astride = hx(m.group(1)), hx(m.group(2))
            r = next((x for x in cand if x.array and x.base == abase and x.stride == astride), None)
            if r is None:
                r = Root(rn)
                r.array = True
                r.base, r.stride = abase, astride
                r.items = []
                r.members, r.ctype_name = [], None
                r.pending = []
                r.cname_want = rn
                roots.append(r)
                by_root.setdefault(rn, []).append(r)
            for row in rows:
                r.pending.append((bo + int(row['offset']), row, t))
        elif m2:
            abase = hx(m2.group(1))
            r = next((x for x in cand if x.array and x.base == abase), None) or \
                next((x for x in cand if not x.array and x.base <= abase < x.base + 0x10000), None)
            if r is None:
                r = Root(rn)
                r.array = False
                r.base = abase
                r.items = []
                r.members, r.ctype_name = [], None
                r.pending = []
                r.cname_want = rn
                roots.append(r)
                by_root.setdefault(rn, []).append(r)
            for row in rows:
                if r.array:
                    r.pending.append((bo + int(row['offset']), row, t))
                else:
                    r.pending.append((abase + bo + int(row['offset']) - r.base, row, t))
        else:
            rec_skipped['no base'] += len(rows)
            rec_unplaced[t] = 'no base address'

    # fold pending record rows into the members of their roots
    rec_dropped = collections.Counter()
    for r in roots:
        for off, row, t in r.pending:
            w = int(row['width_kind'].split(':')[0])
            ct = row['c_type']
            if ct not in SIZE or SIZE[ct] != w:
                rec_dropped['bad c_type'] += 1
                continue
            if off < 0 and r.array:
                rec_dropped['negative offset in array element'] += 1
                continue
            if r.array and r.stride and off + w > r.stride:
                rec_dropped['beyond the element'] += 1
                continue
            nm = row['field_name']
            named = not nm.startswith('unk_')
            m = Member(nm, ct, off, w, 1, None, 3 + (10 if named else 0), named, 'rec ' + row['source'])
            m.target = ptr_t.get((t, int(row['offset'])))
            r.members.append(m)
    for r in roots:
        for m in extends.get(getattr(r, 'cname_want', None), ()):
            if r.members is not None and (not r.array or not r.stride or m.hi() <= r.stride):
                # an extension member replaces the generated members of its bytes (the same name, or any byte in common)
                mine = set(b for lo, hi in m.ranges() for b in range(lo, hi))
                r.members = [x for x in r.members if x.name != m.name and not mine.intersection(b for lo, hi in x.ranges() for b in range(lo, hi))]
                nm_ = Member(m.name, m.ctype, m.off, m.w, m.count, m.es, m.weight, True, m.src, m.target)
                nm_.inner = m.inner
                nm_.fnty, nm_.flag, nm_.cc, nm_.at, nm_.cdt, nm_.calts = m.fnty, m.flag, m.cc, m.at, m.cdt, m.calts
                r.members.append(nm_)
                extends_used.add(r.cname_want)

    # --- name the members, count arrays, settle overlaps
    structs = []
    allviews = []
    for r in roots:
        if not r.members:
            continue
        if not r.array:
            lo = min(m.off for m in r.members)
            if lo != 0:
                r.base += lo
                for m in r.members:
                    m.off -= lo
        r.members = merge_members(r.members)
    next_base = sorted(set(r.base for r in roots))
    for r in roots:
        if not r.members:
            continue
        members = r.members
        nameless = [m for m in members if m.name == '']
        plain = False
        if nameless and len(nameless) == len(members):
            offs = sorted(set(m.off for m in nameless))
            if len(offs) == 1 and len(set(m.w for m in nameless)) == 1:
                plain = True
        if not plain:
            for m in nameless:
                m.name = 'unk_%X' % m.off
            if len(members) == 1 and members[0].name.startswith('unk_') and members[0].count in (1, -1) and members[0].ctype != 'bytes':
                plain = True
        if r.array:
            hint = max([lf.count_hint or 0 for lf, _, _ in r.items] + [0])
            c = cur.get(r.base)
            count = None
            if c and c['stride'] == r.stride and c['count']:
                count = c['count']
            elif hint:
                count = hint
            if count is None:
                i = bisect.bisect_right(next_base, r.base)
                room = (next_base[i] - r.base) if i < len(next_base) else MAX_ARRAY_GAP
                room = min(room, MAX_ARRAY_GAP)
                count = max(1, room // r.stride)
            r.count = count
            r.size = r.stride
        else:
            r.count = 1
        resolve_array_counts(members, r.stride if r.array else None)
        for m in members:
            if m.count == -1:
                m.count = 1
        if plain:
            m0 = members[0]
            m0.count = 1
            r.ctype = m0.ctype
            r.members = None
            r.weight = m0.weight
            r.named = m0.named
            r.size = m0.w
            r.off0 = m0.off
            continue
        uniquify(members, names)
        kept, views = settle_struct(members, allviews)
        r.members = kept
        r.views = views
        if r.array and cur.get(r.base) and cur[r.base]['struct'] and cur[r.base]['stride'] == r.stride:
            sname = cur[r.base]['struct']
        else:
            sname = r.cname_want + '_t'
        st = Struct(names.ident(sname, 'type'))
        st.members = kept
        st.views = [(v.name, v.ctype, v.off, v.w, v.count, v.es) for v in views]
        if r.array:
            st.n64_size = r.stride
        else:
            st.n64_size = max(m.hi() for m in kept)
            r.size = st.n64_size
        r.struct = st
        structs.append(st)

    # global words that hold pointers
    for r in roots:
        if r.struct is None and r.ctype == 'u32' and not r.array:
            if r.base + getattr(r, 'off0', 0) in gptrs:
                r.ctype = 'ptr'
    report['rec_skipped'] = rec_skipped
    report['rec_dropped'] = rec_dropped
    report['rec_unplaced'] = rec_unplaced
    report['rec_types'] = len(rec_rows_by_type)

    # heap record types: one struct per allocation-site type
    for t, rows in heap_types.items():
        mt = re.match(r'heap_([0-9A-Fa-f]+)_(\d+)$', t)
        size = int(mt.group(2)) if mt else 0
        ms = []
        for row in rows:
            w = int(row['width_kind'].split(':')[0])
            ct = row['c_type']
            off = int(row['offset'])
            if ct not in SIZE or SIZE[ct] != w or off < 0 or (size and off + w > size):
                rec_dropped['heap: negative / beyond block / bad type'] += 1
                continue
            nm = row['field_name']
            named = not nm.startswith('unk_')
            m = Member(nm, ct, off, w, 1, None, 3 + (10 if named else 0), named, 'rec ' + row['source'])
            m.target = ptr_t.get((t, off))
            ms.append(m)
        if not ms:
            continue
        ms = merge_members(ms)
        uniquify(ms, names)
        kept, views = settle_struct(ms, allviews)
        st = Struct(names.ident(t, 'type'))
        st.members = kept
        st.views = [(v.name, v.ctype, v.off, v.w, v.count, v.es) for v in views]
        st.heap_size = size
        st.n64_size = size
        st.rec_type = t
        structs.append(st)

    sst, sglob, sptr, sroots = load_spec(names)
    structs.extend(sst)
    by_type = {getattr(st, 'rec_type', None) or st.name: st for st in structs}
    for tname, off, target in sptr:
        if tname not in by_type:
            LATE_PTRF.append([tname, off, target, False])
            continue
        st = by_type[tname]
        for m in st.members:
            if m.off == off and m.w == 4:
                m.target = target
                break
        else:
            raise SystemExit('heap_types.spec: ptrfield %s +%d: no 4-byte member there' % (tname, off))
    spec_by_name = {st.name: st for st in sst}
    for gname, addr, kind, gcount, gat, gcc in sglob:
        r = Root(gname)
        ROOT_ATTRS.setdefault(gname, ({}, None))
        ROOT_ATTRS[gname] = (dict(ROOT_ATTRS[gname][0], **gat), gcc if gcc is not None else ROOT_ATTRS[gname][1])
        if kind in spec_by_name or kind + '_t' in spec_by_name:
            # an array (or single instance) of a record type of the spec: `global NAME ADDR RECORD [COUNT]`
            st = spec_by_name.get(kind) or spec_by_name[kind + '_t']
            r.base, r.array, r.count, r.stride = addr, gcount > 1, gcount, st.n64_size
            r.struct, r.ctype, r.members, r.off0 = st, None, list(st.members), 0
            r.views = []
            r.weight, r.named, r.cname_want, r.size = 10 ** 6, True, gname, st.n64_size
            r.spec_root, r.src = True, 'heap_types.spec'
            roots.append(r)
            continue
        r.base, r.array, r.count, r.stride = addr, gcount > 1, gcount, (SIZE.get(kind, 4) if gcount > 1 else 0)
        r.struct, r.ctype, r.members, r.off0 = None, kind, None, 0
        r.weight, r.named, r.cname_want, r.size = 10 ** 6, True, gname, SIZE.get(kind, 4)
        roots.append(r)
    for form, rname, addr, what, count, stride, gat, gcc in sroots:
        r = Root(rname)
        ROOT_ATTRS.setdefault(rname, ({}, None))
        ROOT_ATTRS[rname] = (dict(ROOT_ATTRS[rname][0], **gat), gcc if gcc is not None else ROOT_ATTRS[rname][1])
        r.base, r.count, r.array = addr, count, count > 1
        r.weight, r.named, r.cname_want, r.spec_root, r.src = 10 ** 6, True, rname, True, 'heap_types.spec'
        if form == 'root':
            st = by_type[what]
            r.struct, r.ctype, r.members, r.off0 = st, None, None, 0
            r.stride = stride or st.n64_size
            r.size = r.stride
        else:
            r.struct, r.ctype, r.members, r.off0 = None, what, None, 0
            r.stride = stride or SIZE[what]
            r.size = SIZE[what]
        roots.append(r)

    for r in roots:
        if r.name in CNT_OVERRIDE and CNT_OVERRIDE[r.name] > r.count:
            r.count = CNT_OVERRIDE[r.name]
            r.array = r.count > 1 or r.array
    M = Model()
    M.names, M.roots, M.structs, M.report, M.cur = names, roots, structs, report, cur
    M.ptr_t = ptr_t
    M.recs = recs
    return M


TRACE_FILE = os.path.join(DATA, 'access_trace.tsv.gz')


def root_elems(r):
    """(byte offset from 0, width) pairs of every element of a plain root"""
    w = SIZE.get(r.ctype, 4)
    base = r.base + getattr(r, 'off0', 0)
    es = r.stride if r.array else w
    return base, es, w


SPEC_LOST = []


def resolve_ownership(M):
    """One native home per N64 byte. Roots are taken in order of quality (named / record-merged first, then by use); a root
    keeps the members and elements whose bytes are still free. What is dropped stays a view: the bytes have a better home."""
    owner = bytearray(0x800000)
    dropped = collections.Counter()
    order = sorted(M.live_roots, key=lambda r: (0 if getattr(r, 'spec_root', False) else 1, 0 if (getattr(r, 'named', False) or (r.struct is not None and any(m.named for m in r.struct.members))) else 1,
                                              -(r.weight if r.struct is None else sum(m.weight for m in r.struct.members)), r.base, r.name))

    def free(a, w):
        a &= 0x7FFFFF
        return a + w <= 0x800000 and not any(owner[a:a + w])

    def take(a, w):
        a &= 0x7FFFFF
        owner[a:a + w] = b'\x01' * w
    keep = []
    for r in order:
        if r.struct is None:
            base, es, w = root_elems(r)
            if r.count > 1 and es < w:
                # elements that overlap each other: a byte buffer read at several widths; its home is a u8 array
                dropped['plain roots with overlapping elements: u8 array'] += 1
                r.base, r.off0 = base, 0
                r.count = (r.count - 1) * es + w
                r.stride, r.ctype, r.array = 1, 'u8', True
                base, es, w = root_elems(r)
            n = 0
            while n < r.count and free(base + n * es, w):
                n += 1
            if n == 0:
                dropped['plain roots wholly owned elsewhere'] += 1
                if getattr(r, 'spec_root', False): SPEC_LOST.append((r.name, r.base, 'wholly owned elsewhere'))
                continue
            if n < r.count:
                if getattr(r, 'spec_root', False): SPEC_LOST.append((r.name, r.base, 'cut %d of %d elements' % (r.count - n, r.count)))
                dropped['plain root elements cut'] += r.count - n
                r.count = n
            for e in range(n):
                take(base + e * es, w)
            keep.append(r)
            continue
        st = r.struct
        members = list(st.members)
        count = r.count if r.array else 1
        stride = r.stride if r.array else 0
        if r.array and count > 1:
            # members that reach past the element would overlap the next element
            over = [m for m in members if m.hi() > stride]
            for m in over:
                members.remove(m)
                dropped['struct members past the element end'] += 1
                st.views.append((m.name, m.ctype, m.off, m.w, m.count, m.es))
            if not members:
                dropped['struct roots wholly owned elsewhere'] += 1
                continue
        while True:
            bad_first = None
            bad_members = set()
            for e in range(count):
                eb = r.base + e * stride
                for mi, m in enumerate(members):
                    ok = True
                    for k in range(m.count):
                        if not free(eb + m.off + k * m.es, m.w if m.ctype != 'bytes' else 1):
                            ok = False
                            break
                    if not ok:
                        bad_members.add(mi)
                        if bad_first is None:
                            bad_first = e
                if bad_first is not None:
                    break
            if bad_first is None:
                break
            if bad_first >= 1:
                dropped['struct elements cut'] += count - bad_first
                count = bad_first
            else:
                # element 0: drop the members that clash there
                for mi in sorted(bad_members, reverse=True):
                    m = members.pop(mi)
                    dropped['struct members dropped'] += 1
                    st.views.append((m.name, m.ctype, m.off, m.w, m.count, m.es))
                if not members:
                    break
        if not members:
            dropped['struct roots wholly owned elsewhere'] += 1
            if getattr(r, 'spec_root', False): SPEC_LOST.append((r.name, r.base, 'struct wholly owned elsewhere'))
            continue
        if len(members) != len(st.members):
            if getattr(r, 'spec_root', False): SPEC_LOST.append((r.name, r.base, 'members dropped: ' + ' '.join(m.name for m in st.members if m not in members)))
            st.members = members
            layout_struct(st, M.names)
        if r.array:
            r.count = count
        for e in range(count):
            eb = r.base + e * stride
            for m in members:
                for k in range(m.count):
                    take(eb + m.off + k * m.es, m.w if m.ctype != 'bytes' else 1)
        keep.append(r)
    M.live_roots = sorted(keep, key=lambda r: (r.base, r.name))
    M.owner = owner
    M.report['ownership'] = dropped
    extend_arrays(M, owner, load_trace()[0])
    # structs no root uses any more (all members dropped) stay in the type list: records and heap types are types, not blocks


def add_raw_runs(M):
    """touched bytes (access trace of the 22 sessions) that no member covers: untyped byte runs, one u8 array each"""
    touched = bytearray(0x800000)
    for l in gzip.open(TRACE_FILE, 'rt'):
        f = l.rstrip('\n').split('\t')
        if f[0] == 'fn':
            continue
        p = int(f[1], 16) & 0x1FFFFFFF
        w = int(f[2])
        if p + w <= 0x800000:
            touched[p:p + w] = b'\x01' * w
    for lo, hi in raw_unused_ranges():      # bytes no native code reads (tools/native/raw_unused.tsv) get no raw run
        touched[lo & 0x7FFFFF:hi & 0x7FFFFF] = bytes(hi - lo)
    owner = M.owner
    M.touched = touched
    M.report['touched'] = sum(touched)
    M.report['touched_typed'] = sum(1 for i in range(0x800000) if touched[i] and owner[i])
    M.report['owned_typed'] = sum(owner)
    runs = []
    i = 0
    n = 0x800000
    while i < n:
        if touched[i] and not owner[i]:
            j = i
            while j < n and touched[j] and not owner[j]:
                j += 1
            # bridge small gaps of free, untouched bytes
            while j < n and j - i < 0x4000:
                k = j
                while k < n and not touched[k] and not owner[k] and k - j < 64:
                    k += 1
                if k < n and touched[k] and not owner[k] and k - j < 64:
                    while k < n and touched[k] and not owner[k]:
                        k += 1
                    j = k
                else:
                    break
            runs.append((i, j))
            i = j
        else:
            i += 1
    raw = []
    for a, b in runs:
        r = Root('raw_%08X' % (0x80000000 + a))
        r.base = 0x80000000 + a
        r.array = True
        r.count = b - a
        r.stride = 1
        r.ctype = 'u8'
        r.struct = None
        r.members = None
        r.off0 = 0
        r.weight = 0
        r.named = False
        r.cname_want = r.name
        r.raw = True
        owner[a:b] = b'\x01' * (b - a)
        raw.append(r)
    M.live_roots = sorted(M.live_roots + raw, key=lambda r: (r.base, r.name))
    M.report['raw_runs'] = (len(raw), sum(r.count for r in raw))


_TRACE = None


def load_trace():
    """(touched bytes, leaves) of the access trace: leaves[phys addr] = {(width, type): count}"""
    global _TRACE
    if _TRACE is None:
        touched = bytearray(0x800000)
        leaves = {}
        for l in gzip.open(TRACE_FILE, 'rt'):
            f = l.rstrip('\n').split('\t')
            if f[0] == 'fn':
                continue
            p = int(f[1], 16) & 0x1FFFFFFF
            w = int(f[2])
            if p + w > 0x800000:
                continue
            touched[p:p + w] = b'\x01' * w
            d = leaves.setdefault(p, {})
            k = (w, f[3])
            d[k] = d.get(k, 0) + int(f[5])
        _TRACE = (touched, leaves)
    return _TRACE


def trace_ctype(w, t):
    if t == 'f' and w in (4, 8):
        return 'f32' if w == 4 else 'f64'
    return ('s' if t == 's' else 'u') + str(8 * w)


def extend_arrays(M, owner, touched):
    """The element count of a table is the highest element any session touched, not the count of the first instance: an
    array root grows over free bytes while the next element has a member byte the trace touched."""
    grown = []
    for r in M.live_roots:
        if not r.array or r.count < 1 or r.name in FIXED_ROOTS:
            continue
        if r.struct is not None:
            stride = r.stride
            foot = []
            for m in r.struct.members:
                for k in range(m.count):
                    foot.append((m.off + k * m.es, m.w if m.ctype != 'bytes' else 1))
            base = r.base
        else:
            w = SIZE.get(r.ctype, 4)
            stride = r.stride
            foot = [(0, w)]
            base = r.base + getattr(r, 'off0', 0)
        if stride <= 0 or not foot or max(a + w for a, w in foot) > stride:
            continue
        k0 = r.count
        k = r.count
        while True:
            eb = base + k * stride
            if (eb & 0x1FFFFFFF) + stride > 0x800000:
                break
            ok = True
            hit = False
            for a, w in foot:
                q = (eb + a) & 0x1FFFFFFF
                if any(owner[q:q + w]):
                    ok = False
                    break
                if any(touched[q:q + w]):
                    hit = True
            if not ok or not hit:
                break
            for a, w in foot:
                q = (eb + a) & 0x1FFFFFFF
                owner[q:q + w] = b'\x01' * w
            k += 1
        if k > k0:
            r.count = k
            grown.append((r.name, hex(r.base), k0, k))
    M.report['grown'] = grown


def add_free(atoms, owner, p, w, cts):
    """atoms for the free bytes of [p, p + w): the whole access when all are free, else natural pieces of the free runs"""
    if not any(owner[p:p + w]):
        atoms.append((p, w, cts, 1))
        return 1
    n = 0
    q = p
    while q < p + w:
        if owner[q]:
            q += 1
            continue
        e = q
        while e < p + w and not owner[e]:
            e += 1
        while q < e:
            piece = 4 if (q % 4 == 0 and e - q >= 4) else 2 if (q % 2 == 0 and e - q >= 2) else 1
            atoms.append((q, piece, ['u%d' % (8 * piece)], 1))
            n += 1
            q += piece
    return n


def add_placeholders(M):
    """Every byte a session touched, and every byte a state-map row names without placing it, that no member covers gets a home:
    a typed member of an unk_ placeholder block (one block per run of nearby bytes), widths and signs from the access trace.
    Bytes only a static row names (no session touched them: no access shape is known) are `bytes` members."""
    touched, leaves = load_trace()
    owner = M.owner
    n = 0x800000
    static = bytearray(n)
    sstat = collections.Counter()
    for a, sz, why in M.report.get('static_rows', []):
        pa = a & 0x1FFFFFFF
        if sz > 0 and pa + sz <= n:
            for i in range(pa, pa + sz):
                if not owner[i] and not touched[i]:
                    sstat[why] += 1
            static[pa:pa + sz] = b'\x01' * sz
    M.report['static_unowned'] = sstat
    M.report['touched'] = sum(touched)
    M.report['touched_typed'] = sum(1 for i in range(n) if touched[i] and owner[i])
    M.report['owned_before'] = sum(owner)
    atoms = []      # (addr, width, [ctypes] or None for bytes, weight)
    for p in sorted(leaves):
        d = leaves[p]
        bywidth = collections.defaultdict(list)
        for (w, t), c in d.items():
            bywidth[w].append((c, t))
        for w, lst in bywidth.items():
            lst.sort(reverse=True)
            if not any(owner[p:p + w]):
                atoms.append((p, w, [trace_ctype(w, t) for c, t in lst], sum(c for c, t in lst)))
            elif not all(owner[p:p + w]):
                q = p
                while q < p + w:
                    if owner[q]:
                        q += 1
                        continue
                    e = q
                    while e < p + w and not owner[e]:
                        e += 1
                    while q < e:
                        piece = 4 if (q % 4 == 0 and e - q >= 4) else 2 if (q % 2 == 0 and e - q >= 2) else 1
                        atoms.append((q, piece, ['u%d' % (8 * piece)], 1))
                        q += piece
    # state-map leaves (static access analysis) whose bytes still have no home: the root that held them lost its bytes or was cut
    have = set((a, w) for a, w, ct, wt in atoms)
    nleaf = 0
    for a, w, ct in sorted(M.report.get('leaf_atoms', [])):
        pa = a & 0x1FFFFFFF
        if pa + w <= n and (pa, w) not in have and not all(owner[pa:pa + w]):
            nleaf += add_free(atoms, owner, pa, w, [ct])
            have.add((pa, w))
    M.report['leaf_atoms_unowned'] = nleaf
    # literal addresses of the static scan (tools/native/data/access_scan.tsv.gz: tools/refactor/scan.py over the production sources)
    sw = {'u8': 1, 's8': 1, 'u16': 2, 's16': 2, 'u32': 4, 's32': 4, 'f32': 4, 'u64': 8, 's64': 8, 'f64': 8}
    nscan = 0
    scan_path = os.path.join(HERE, 'data', 'access_scan.tsv.gz')
    if os.path.exists(scan_path):
        for l in gzip.open(scan_path, 'rt'):
            f = l.rstrip('\n').split('\t')
            if len(f) < 8 or f[4] not in ('ld', 'st') or f[6] not in ('abs', 'indexed') or f[5] not in sw:
                continue
            try:
                pa = int(f[7], 16) & 0x1FFFFFFF
            except ValueError:
                continue
            w = sw[f[5]]
            if pa + w <= n and (pa, w) not in have and not all(owner[pa:pa + w]):
                nscan += add_free(atoms, owner, pa, w, [f[5]])
                have.add((pa, w))
    M.report['scan_atoms_unowned'] = nscan
    covered = bytearray(n)
    for a, w, ct, wt in atoms:
        covered[a:a + w] = b'\x01' * w
    i = 0
    while i < n:
        if (touched[i] or static[i]) and not owner[i] and not covered[i]:
            j = i
            while j < n and (touched[j] or static[j]) and not owner[j] and not covered[j]:
                j += 1
            atoms.append((i, j - i, None, 0))
            i = j
        else:
            i += 1
    atoms.sort(key=lambda a: (a[0], -a[1]))
    groups = []
    for at in atoms:
        if groups and at[0] - groups[-1][1] <= 64:
            groups[-1][2].append(at)
            groups[-1][1] = max(groups[-1][1], at[0] + at[1])
        else:
            groups.append([at[0], at[0] + at[1], [at]])
    names = M.names
    made = 0
    for lo, hi, ats in groups:
        base = 0x80000000 + lo
        members = []
        used = set()

        def nm(off):
            x = 'unk_%X' % off
            while x in used:
                x += '_'
            used.add(x)
            return x
        scal = [a for a in ats if a[2] is not None]
        byt = [a for a in ats if a[2] is None]
        for a, w, ct, wt in byt:
            members.append(Member('raw_%X' % (a - lo), 'bytes', a - lo, 1, w, 1, 0, False, 'static row'))
        scal.sort(key=lambda a: (a[0], a[1]))
        i = 0
        while i < len(scal):
            a, w, ct, wt = scal[i]
            j = i + 1
            if j < len(scal) and scal[j][1] == w and scal[j][2][0] == ct[0] and scal[j][0] - a >= w:
                d = scal[j][0] - a
                while j < len(scal) and scal[j][1] == w and scal[j][2][0] == ct[0] and scal[j][0] - scal[j - 1][0] == d:
                    j += 1
                cnt = j - i
                last = a + (cnt - 1) * d + w
                inside = [x for x in (scal[max(0, i - 8):i] + scal[j:j + 8]) if x[0] < last and x[0] + x[1] > a]
                if cnt >= 3 and not inside:
                    members.append(Member(nm(a - lo), ct[0], a - lo, w, cnt, d, sum(x[3] for x in scal[i:j]), False, 'access trace'))
                    i = j
                    continue
            m = Member(nm(a - lo), ct[0], a - lo, w, 1, None, wt, False, 'access trace')
            for c2 in ct[1:]:
                if c2 != ct[0]:
                    m.alts.append((m.name + '_' + c2, c2))
            members.append(m)
            i += 1
        for em in extends.get('unk_%08X' % base, ()):      # `extend unk_XXXXXXXX`: members of a placeholder block (it replaces the access-trace members that share a byte)
            members = [x for x in members if not overlaps(x, em)] + [em]
            extends_used.add('unk_%08X' % base)
        if len(members) == 1 and members[0].ctype != 'bytes' and members[0].off == 0 and ('unk_%08X' % base) not in KEEP_STRUCT:
            m = members[0]
            r = Root('unk_%08X' % base)
            r.base = base
            r.array = m.count > 1
            r.count = m.count
            r.stride = m.es if m.count > 1 else 0
            r.ctype = m.ctype
            r.struct = None
            r.members = None
            r.off0 = 0
            r.weight = m.weight
            r.named = False
            r.cname_want = r.name
            r.size = m.w
            r.placeholder = True
            M.live_roots.append(r)
            for k in range(m.count):
                owner[lo + k * m.es: lo + k * m.es + m.w] = b'\x01' * m.w
            made += 1
            continue
        kept, views = settle_struct(members, [])
        st = Struct(names.ident('unk_%08X_t' % base, 'type'))
        st.members = kept
        extent = max((m.off + ((m.count - 1) * m.es + m.w if m.ctype != 'bytes' else m.count)) for m in kept)
        st.n64_size = KEEP_STRUCT.get('unk_%08X' % base) or extent
        st.views = [(v.name, v.ctype, v.off, v.w, v.count, v.es) for v in views]
        st.sid = len(M.structs)
        for lp in LATE_PTRF:
            if lp[0] == st.name:
                for m in st.members:
                    if m.off == lp[1] and m.w == 4 and m.ctype != 'bytes':
                        m.ctype = 'ptr'
                        resolve_ptr(m, lp[2], M.typed)
                        m.alts = []
                        lp[3] = True
                        break
        layout_struct(st, names)
        M.structs.append(st)
        r = Root('unk_%08X' % base)
        r.base = base
        r.array = False
        r.count = 1
        r.stride = 0
        r.struct = st
        r.ctype = None
        r.members = list(kept)
        r.off0 = 0
        r.weight = 0
        r.named = False
        r.cname_want = r.name
        r.size = extent
        r.placeholder = True
        M.live_roots.append(r)
        for m in kept:
            for k in range(m.count):
                a = lo + m.off + k * m.es
                w = m.w if m.ctype != 'bytes' else 1
                owner[a:a + w] = b'\x01' * w
        made += 1
    M.live_roots = sorted(M.live_roots, key=lambda r: (r.base, r.name))
    M.report['placeholders'] = (made, len(atoms))
    M.report['raw_runs'] = (0, 0)
    M.report['owned_typed'] = sum(owner)


def coverage(M):
    """kind of the home of every byte: 1 scalar / pointer member, 2 bytes member; touched and static-row bytes counted by kind"""
    touched, leaves = load_trace()
    kind = bytearray(0x800000)
    for r in M.live_roots:
        if getattr(r, 'raw', False):
            continue
        if r.struct is None:
            w = SIZE.get(r.ctype, 4)
            base = r.base + getattr(r, 'off0', 0)
            es = r.stride if r.array else w
            for k in range(r.count):
                a = (base + k * es) & 0x1FFFFFFF
                kind[a:a + w] = b'\x01' * w
        else:
            cnt = r.count if r.array else 1
            for e in range(cnt):
                eb = r.base + e * (r.stride if r.array else 0)
                for m in r.struct.members:
                    for k in range(m.count):
                        a = (eb + m.off + k * m.es) & 0x1FFFFFFF
                        if m.ctype == 'bytes':
                            # view-only bytes of an access shape no union expresses: a named u8 array (typed home, PUNNING rule);
                            # bytes of a static row no session touched: shape unknown
                            kind[a:a + 1] = b'\x01' if m.src == 'view bytes' else b'\x02'
                        else:
                            kind[a:a + m.w] = b'\x01' * m.w
    t = collections.Counter()
    for i in range(0x800000):
        if touched[i]:
            t[kind[i]] += 1
    M.report['cov_touched'] = dict(t)
    st = bytearray(0x800000)
    for a, sz, why in M.report.get('static_rows', []):
        pa = a & 0x1FFFFFFF
        if sz > 0 and pa + sz <= 0x800000:
            st[pa:pa + sz] = b'\x01' * sz
    c = collections.Counter()
    for i in range(0x800000):
        if st[i] and not touched[i]:
            c[kind[i]] += 1
    M.report['cov_static_only'] = dict(c)
    return kind


def finalize(M):
    """C names of roots, struct ids, native layout"""
    names = M.names
    M.live_roots = sorted([r for r in M.roots if r.struct is not None or r.ctype is not None], key=lambda r: (r.base, r.name))
    typed = {}
    for i, st in enumerate(M.structs):
        st.sid = i
        typed[getattr(st, 'rec_type', None) or st.name] = st
    # pointer targets of members: a record type that has a struct
    for st in M.structs:
        for m in st.members:
            if m.target is not None and isinstance(m.target, str):
                m.ctype = 'ptr'
                resolve_ptr(m, m.target, typed)
                m.alts = []
        for m in st.native_extra:
            if isinstance(m.target, str):
                resolve_ptr(m, m.target, typed)
        layout_struct(st, names)
    M.typed = typed
    for r in M.roots:
        tn = PTR_ROOT_T.get(r.name) or PTR_ROOT_T.get(r.cname)
        if tn is not None and r.ctype == 'ptr':
            b = tn[6:] if tn.startswith('const:') else tn
            if typed.get(b) is None and not b.startswith('c:') and not ptype_of(b, None):
                raise SystemExit('heap_types.spec: ptrglobal %s: no struct %s' % (r.name, tn))
            resolve_ptr(r, tn, typed)
    for tn in PTR_ROOT_T:
        if not any((r.name == tn or r.cname == tn) and r.ctype == 'ptr' for r in M.roots):
            raise SystemExit('heap_types.spec: ptrglobal %s: no global pointer word of that name' % tn)


def finalize_names(M):
    for r in M.live_roots:
        if getattr(r, 'raw', False):
            r.cname = r.name
            continue
        r.cname = M.names.ident(getattr(r, 'cname_want', r.name), 'var', '%08X' % r.base)


# ---------------------------------------------------------------------------------------------------- emission
def cdecl(m):
    """C member declaration(s) of a member (an anonymous union when it has alternatives), with its spec comment"""
    if m.ctype == 'native' and m.src[1] == 'line':
        return m.cc.lstrip()
    if m.ctype == 'native':
        m.ctype = m.src[1]
        try:
            d = cdecl1(m)
        finally:
            m.ctype = 'native'
    else:
        d = cdecl1(m)
    if m.calts:
        alt = ' '.join('%s%s%s;' % (t, '' if t.endswith('*') else ' ', n) for t, n in m.calts)
        d = (d[:-3] + ' ' + alt + ' };') if d.startswith('union { ') else 'union { %s %s };' % (d, alt)
    return d + (m.cc if m.cc is not None else '')


def cdecl1(m):
    def one(name, ct, tgt):
        if name == m.name and m.cdt:
            t = m.cdt + ('' if m.cdt.endswith('*') else ' ')
        elif ct == 'ptr':
            t = (tgt.name + ' *') if tgt is not None else ((m.ptype + ' *') if (m.ptype and name == m.name) else 'void *')
            if m.cconst and name == m.name:
                t = 'const ' + t
        else:
            t = ct + ' '
        arr = '[%d]' % m.count if m.count > 1 else ''
        return '%s%s%s;' % (t, name, arr)
    if m.ctype == 'bytes':
        return 'u8 %s[%s];' % (m.name, ('0x%X' % m.count) if m.name.startswith('_pad_0x') else m.count)
    if m.ctype == 'fn':
        return '%s %s%s;' % (m.fnty, m.name, '[%d]' % m.count if m.count > 1 else '')
    if m.ctype == 'ptr' and m.fnalt and not (m.alts or m.altst):
        # a pointer word that holds a function of a callback type in some states: the pointer and the function are the two members of one union
        pt = (m.target.name + ' *') if m.target is not None else ((m.ptype + ' *') if m.ptype else 'void *')
        return 'union { %s%s%s; %s %s; };' % (pt, m.name, '[%d]' % m.count if m.count > 1 else '', m.fnty, m.fnalt)
    if m.ctype == 'nested':
        return '%s %s%s;' % (m.innerst.name, m.name, '[%d]' % m.count if m.count > 1 else '')
    if m.alts or m.altst:
        parts = [one(m.name, m.ctype, m.target)] + [one(n, c, None) for n, c in m.alts]
        for li, ly in enumerate(m.altst):
            # one layer of narrower members at their reversed native offsets, padding in between; packed when one is misaligned
            pos = 0
            body = []
            packed = False
            for (nm, ct, noff, w, n64, alts) in ly:
                if noff > pos:
                    body.append('u8 _pad_%s_%d_%d[%d];' % (m.padn or m.name, li, pos, noff - pos))
                if noff % w:
                    packed = True
                if alts:
                    body.append('union { %s %s };' % (ct + ' ' + nm + ';', ' '.join('%s %s;' % (c, n) for n, c in alts)))
                else:
                    body.append('%s %s;' % (ct, nm))
                pos = noff + w
            parts.append('struct%s { %s };' % (' __attribute__((packed))' if packed else '', ' '.join(body)))
        return 'union { ' + ' '.join(parts) + ' };'
    return one(m.name, m.ctype, m.target)


_PROXY = {}


def row_proxy(lm, outer):
    k = (id(lm), id(outer))
    if k not in _PROXY:
        c = Member(lm.name, lm.ctype, lm.off, lm.w, lm.count, lm.es, outer.weight, lm.named, outer.src, lm.target)
        c.fnalt, c.flag = lm.fnalt, lm.flag
        _PROXY[k] = (c, lm, outer)
    return _PROXY[k][0]


def flat_rows(st):
    """the serializer rows of a struct: its members, a nested struct array replaced by the leaf members of every element
    (n64 offset = off + k * es + leaf offset, native offset = offset of element k + leaf native offset). Returns
    [(name, path, n64_off, native_off, count, es, ctype, width, target Struct or None, Member)]; path is the C member designator
    (`voices[3].pitch`) for offsetof."""
    out = []
    for m in st.members:
        if m.ctype == 'nested':
            inner = flat_rows(m.innerst)
            if m.src != 'heap_types.spec':
                # a nested member with its own src= / w=: the rows of its elements carry them
                inner = [x[:9] + (row_proxy(x[9], m),) for x in inner]
            for k in range(m.count):
                for (nm, path, n64, noff, cnt, es, ct, w, tg, lm) in inner:
                    pre = '%s[%d].' % (m.name, k) if m.count > 1 else m.name + '.'
                    out.append((pre + nm, pre + path, m.off + k * m.es + n64, m.native_off + k * m.innerst.native_size + noff, cnt, es, ct, w, tg, lm))
        else:
            tg = m.target if (m.ctype == 'ptr' and m.target is not None) else None
            out.append((m.name, m.name, m.off, m.native_off, m.count, m.es, m.ctype, m.w, tg, m))
    return out


def struct_order(structs):
    """definition order for the header: a struct after the structs it nests (sids stay as they are)"""
    seen, out = set(), []

    def visit(st):
        if st.sid in seen:
            return
        seen.add(st.sid)
        for m in st.members:
            if m.ctype == 'nested':
                visit(m.innerst)
        out.append(st)
    for st in structs:
        visit(st)
    return out


def root_attrs(r):
    for k in (r.cname, r.name, getattr(r, 'cname_want', None)):
        if k in ROOT_ATTRS:
            return ROOT_ATTRS[k]
    return ({}, None)


def struct_comment(st):
    head = '/* %s: %d bytes native, %d bytes N64%s' % (st.name, st.native_size, st.n64_size,
                                                    (', heap allocation of %d bytes' % st.heap_size) if st.heap_size else '')
    out = [head]
    for k, text in PRES['cdoc'].get(st.name, ()):
        if k == 'cdoc':
            out[0] += text
        elif k == 'cdoc=':
            out[0] = '/* %s: %s' % (st.name, text)
        else:
            out.append(' * ' + text)
    out[-1] += ' */'
    return out


def struct_lines(st):
    L = struct_comment(st)
    L.append('struct %s {' % st.name)
    if st.cbody:
        L.extend('    ' + t for t in st.cbody)
    else:
        for m in sorted(st.members + st.native_extra, key=lambda m: m.native_off):
            L.append('    ' + cdecl(m))
    L.append('};')
    L.append('')
    return L


def emit_header(M):
    L = []
    A = L.append
    A('/* GENERATED by tools/native/gen_native.py -- do not edit.')
    A(' *')
    A(' * Native game state: ordinary C structs and globals for every state block the code touches (state_map.tsv,')
    A(' * rec_fields.tsv), with host byte order, typed pointers and compact layout. The N64 side of each field (offset, width,')
    A(' * big-endian, kind) is in tools/native/native_layout.tsv and in the tables of native_layout.c, which the serializer')
    A(' * (n64_ser.c) reads. Bytes no code reads or writes are not state and have no member. The bytes of placeholder members no code')
    A(' * uses by name are `u8 _pad_0x<offset>[n]` (one per run, kind bytes: tools/native/prune_used.tsv says which names are used).')
    A(' * A struct is named after its record type (Car) or <block>_t; a global has the name of its state-map block.')
    A(' * Alternative views of the same bytes are anonymous unions: the first member is the one the serializer fills.')
    A(' */')
    A('#ifndef NATIVE_TYPES_H')
    A('#define NATIVE_TYPES_H')
    A('#include "pp_rt.h"')
    A('#include <stddef.h>')
    for t, cc in PRES['hinclude']:
        A('#include %s%s' % (t, cc or ''))
    A('')
    for st in M.structs:
        if st.ext:
            continue
        if st.alias:
            A('typedef struct %s %s;%s' % (st.alias, st.name, st.alias_cc or ''))
        else:
            A('typedef struct %s %s;' % (st.name, st.name))
    if FN_TYPES:
        A('')
        A('/* function-pointer types of members (heap_types.spec fntype): the N64 word of such a member is the ROM address of the function, which only the serializer reads (layout_callbacks.c) */')
        for n in FN_TYPES:
            A('typedef %s (*%s)%s;%s' % (FN_TYPES[n][0], n, FN_TYPES[n][1], FN_CC.get(n) or ''))
    for t, cc in PRES['htypedef']:
        A('typedef %s%s' % (t, cc or ''))
    if EXT_TYPES:
        A('/* loader types the model points at (game/native/loaders): declared here, defined by the loader headers */')
        for n in sorted(EXT_TYPES):
            A('typedef struct %s %s;' % (n, n))
    A('')
    A('/* struct ids of the serializer tables (n64_obj_at, layout_structs[]) */')
    A('enum {')
    for st in M.structs:
        A('    SID_%s = %d,' % (st.name, st.sid))
    A('};')
    A('')
    # definitions: struct_order, a struct of a `place` line right after the struct it names
    order = [st for st in struct_order(M.structs) if not st.alias and not st.ext and st.name not in PRES['place']]
    by = {st.name: st for st in M.structs}
    for n, after in PRES['place'].items():
        k = next(i for i, x in enumerate(order) if x.name == after)
        order.insert(k + 1, by[n])
    for st in order:
        L.extend(struct_lines(st))
    roots = [r for r in M.live_roots if not getattr(r, 'raw', False)]
    late = late_roots(roots)
    lateset = set(id(r) for r in late)
    grouped = {}
    for g, after, names_, cc in PRES['rgroup']:
        grouped.update({n: g for n in names_})
    rby = {r.cname: r for r in roots}
    for r in reversed(late):
        A(root_decl(r, True))
    for r in roots:
        if id(r) in lateset or r.cname in grouped:
            continue
        A(root_decl(r, True))
        for g, after, names_, cc in PRES['rgroup']:
            if after == r.cname:
                if cc:
                    A(cc.lstrip())
                for n in names_:
                    A(root_decl(rby[n], True))
    A('')
    A('/* The touched bytes no member covers (untyped runs, tools/native/native_raw.tsv): one store, the runs are slices of it. */')
    A('extern u8 bytes_store[%d];' % max(1, raw_store(M)[1]))
    A('')
    A('#endif')
    return text_edits('h', '\n'.join(L) + '\n')


def late_roots(roots):
    """roots of `| late=N`: defined after the layout asserts of native_layout.c in the order of N, declared first in types.h in the reverse order"""
    return sorted((r for r in roots if 'late' in root_attrs(r)[0]), key=lambda r: int(root_attrs(r)[0]['late']))


def text_edits(which, text):
    """the spec's `text` lines of a file (h: types.h, c: native_layout.c): a line put after / before an anchor line (moved when it is there already)"""
    edits = [e for e in PRES['text'] if e[0] == which]
    if not edits:
        return text
    L = text.split('\n')
    for _, where, anchor, line in edits:
        line = line if line is not None else ''
        if line and line in L:
            L.remove(line)
        if anchor not in L:
            print('gen_native: heap_types.spec: text %s %s: no line %r (not applied)' % (which, where, anchor))
            continue
        k = L.index(anchor)
        L.insert(k + 1 if where == 'after' else k, line)
    return '\n'.join(L)


def root_decl(r, ext):
    pre = 'extern ' if ext else ''
    at, cc = root_attrs(r)
    cc = (cc or '') if ext else ''
    n = root_seats(r)
    if r.struct is not None:
        return '%s%s %s%s;%s' % (pre, r.struct.name, r.cname, '[%d]' % n if r.array else '', cc)
    if r.ctype == 'fn':
        t = at['fn'] + ' '
    elif r.ctype == 'ptr':
        t = (r.target.name + ' *') if r.target is not None else ((r.ptype + ' *') if r.ptype else 'void *')
        if r.cconst:
            t = 'const ' + t
    else:
        t = r.ctype + ' '
    return '%s%s%s%s;%s' % (pre, t, r.cname, '[%d]' % n if r.array else '', cc)


def root_seats(r):
    """the elements of a root's native array: `rootattr NAME | seats=N` (the online version's 16 seats) grows the array to N; elements from the
    original's count on are host-only seats with no N64 home (the layout row keeps the original's count, its last field is N)"""
    n = int(root_attrs(r)[0].get('seats', 0) or 0)
    if n and not r.array:
        raise SystemExit('heap_types.spec: rootattr %s | seats=%d: not an array root' % (r.cname, n))
    if n and n < r.count:
        raise SystemExit('heap_types.spec: rootattr %s | seats=%d: fewer than the original\'s %d elements' % (r.cname, n, r.count))
    return n or r.count


def seats_field(r):
    """the native element count of a layout_roots row when the array has seats past the original's count (else nothing: the field is 0)"""
    n = root_seats(r)
    return ', %d' % n if r.array and n != r.count else ''


def emit_array_counts(M, A):
    """layout_array_counts: the `arraycount` lines of the spec. BASE and COUNT are C lvalues of the layout's globals (`ROOT[]...` for every element of a
    global array: one row per element); COUNT may instead be a number (a count the allocating code fixes) and may end in `*MUL` and `+ADD`, or be `block`
    (the heap block at BASE: its header's size). A COUNT without `[]` on a row of a global array is one member for every element."""
    sids = {st.name: st.sid for st in M.structs}
    A('const LayoutArrayCount layout_array_counts[] = {')
    n = 0
    for (ty, base, count, cc) in ARRAY_COUNTS:
        if ty not in sids:
            raise SystemExit('heap_types.spec: arraycount %s: no such record type' % ty)
        mul, add = 1, 0
        if '+' in count:
            count, a = count.split('+')
            add = int(a, 0)
        if '*' in count:
            count, m = count.split('*')
            mul = int(m, 0)
        cstride = '0'
        if '[]' in base:
            root = base.split('[]')[0]
            elems, stride = 'sizeof %s / sizeof %s[0]' % (root, root), 'sizeof %s[0]' % root
            if '[]' in count:
                cstride = stride
            base, count = base.replace('[]', '[0]'), count.replace('[]', '[0]')
        else:
            elems, stride = '1', '0'
        if count == 'block':
            cw, fixed, cnt = 'NULL, 0', 0, 'block'
        elif re.match(r'^(0x[0-9a-fA-F]+|[0-9]+)$', count):
            cw, fixed, cnt = 'NULL, 0', int(count, 0), count
        else:
            cw, fixed, cnt = '&%s, sizeof %s' % (count, count), 0, count
        A('    { SID_%s, &%s, %s, %d, %d, %d, %s, %s, %s, "%s", "%s" },%s' % (ty, base, cw, mul, add, fixed, elems, stride, cstride, base.replace('[0]', '[]'),
                                                                     cnt.replace('[0]', '[]') + ('*%d' % mul if mul != 1 else '') + ('+%d' % add if add else ''), cc or ''))
        n += 1
    A('    { 0, NULL, NULL, 0, 0, 0, 0, 0, 0, 0, NULL, NULL }')
    A('};')
    A('const unsigned layout_narray_counts = %d;' % n)


def emit_layout_c(M):
    L = []
    A = L.append
    A('/* GENERATED by tools/native/gen_native.py -- do not edit. Definitions of the native state and the layout tables. */')
    for t, cc in PRES['cinclude']:
        A('#include %s%s' % (t, cc or ''))
    A('#include "native/types.h"')
    A('#include "native/layout.h"')
    A('')
    roots = [r for r in M.live_roots if not getattr(r, 'raw', False)]
    late = late_roots(roots)
    lateset = set(id(r) for r in late)
    grouped = [n for g, after, names_, cc in PRES['rgroup'] for n in names_]
    gset = set(grouped)
    rby = {r.cname: r for r in roots}
    for r in roots:
        if id(r) not in lateset and r.cname not in gset:
            A(root_decl(r, False))
    for n in grouped:
        A(root_decl(rby[n], False))
    A('u8 bytes_store[%d];' % max(1, raw_store(M)[1]))
    A('')
    for st in M.structs:
        if st.ext:
            continue
        if st.casserts:
            L.extend(st.casserts)
        else:
            A('_Static_assert(sizeof(%s) == %d, "%s size");' % (st.name, st.native_size, st.name))
            # in native order (a member placed by `at=` among the others, a native-only member of `| assert`)
            for m in sorted(st.members + [x for x in st.native_extra if x.flag == 'assert'], key=lambda m: m.native_off):
                A('_Static_assert(offsetof(%s, %s) == %d, "%s.%s");' % (st.name, m.name, m.native_off, st.name, m.name))
            for (nm, path, n64, noff, cnt, es, ct, w, tgs, lm) in flat_rows(st):
                if path != nm or '.' in path:
                    A('_Static_assert(offsetof(%s, %s) == %d, "%s.%s");' % (st.name, path, noff, st.name, nm))
        L.extend(st.casserts_more)
    for r in late:
        A(root_decl(r, False))
    A('')
    A('const LayoutMember layout_members[] = {')
    first = {}
    n = 0
    for st in M.structs:
        first[st.sid] = n
        for (nm, path, n64, noff, cnt, es, ct, w, tgs, lm) in flat_rows(st):
            tg = tgs.sid if tgs is not None else -1
            fl = lm.flag if lm.flag else (1 if (ct == 'fn' or lm.fnalt) else 0)
            A('    { %d, offsetof(%s, %s), %d, %d, %d, %d, %s, "%s", %s },' % (n64, st.name, path, cnt, es, KIND_ID[ct], w,
                                                                          ('SID_' + tgs.name) if (tgs is not None and lm.flag == 'MEMBER_VALUE') else tg, nm, fl))
            n += 1
    A('    { 0, 0, 0, 0, 0, 0, 0, 0, 0 }')
    A('};')
    A('const unsigned layout_nmembers = %d;' % n)
    A('const LayoutStruct layout_structs[] = {')
    for st in M.structs:
        rows = flat_rows(st)
        span = st.span if getattr(st, 'span', None) is not None else max((n64 + ((cnt - 1) * es + w if ct != 'bytes' else cnt) for (nm, path, n64, noff, cnt, es, ct, w, tgs, lm) in rows), default=0)
        A('    { "%s", %d, sizeof(%s), %d, %d, %d, %d },' % (st.name, st.n64_size, st.name, first[st.sid], len(rows), st.heap_size or 0, span))
    A('};')
    A('const unsigned layout_nstructs = %d;' % len(M.structs))
    macros = set(root_attrs(r)[0].get('macro') for r in roots)
    if 'PTR_ROOT' in macros:
        A('#define PTR_ROOT(name, b) { #name, (void *)&name, 0x##b##u, 1, 4, sizeof(void *), -1, 10, 4 }   /* a pointer word that is a root of its own: name, address */')
    if 'TEXT_ROOT' in macros:
        A('#define TEXT_ROOT(name, b, c) { #name, (void *)name, 0x##b##u, (c), 1, 1, -1, KIND_U8, 1 }   /* a byte (text) array that is a root of its own: name, address, bytes */')
    A('#define RAW(o, b, c) { 0, bytes_store + (o), 0x##b##u, (c), 1, 1, -1, KIND_U8, 1 }   /* an untyped run: offset in the store, address, bytes */')
    A('const LayoutRoot layout_roots[] = {')
    raw_at = raw_store(M)[0]
    for r in M.live_roots:
        if getattr(r, 'raw', False):
            A('    RAW(%d,%08X,%d),' % (raw_at[id(r)], r.base, r.count))
            continue
        mac = root_attrs(r)[0].get('macro')
        if mac == 'PTR_ROOT':
            A('    PTR_ROOT(%s, %08X),' % (r.cname, r.base + getattr(r, 'off0', 0)))
        elif mac == 'TEXT_ROOT':
            A('    TEXT_ROOT(%s, %08X, %d),' % (r.cname, r.base + getattr(r, 'off0', 0), r.count))
        elif r.struct is not None:
            A('    { "%s", %s, 0x%08Xu, %d, %d, sizeof(%s), %d, 0, 0%s },' % (r.cname, ('(void *)' + r.cname) if r.array else '(void *)&' + r.cname,
                                                                           r.base, r.count, r.stride if r.array else r.size, r.struct.name, r.struct.sid,
                                                                           seats_field(r)))
        else:
            w = SIZE.get(r.ctype, 4)
            base = r.base + getattr(r, 'off0', 0)
            es = r.stride if r.array else w
            A('    { "%s", %s, 0x%08Xu, %d, %d, %s, -1, %d, %d%s },' % (r.cname, ('(void *)' + r.cname) if r.array else '(void *)&' + r.cname,
                                                                      base, r.count, es, ('sizeof(void *)' if r.ctype in ('ptr', 'fn') else str(w)), KIND_ID[r.ctype], w,
                                                                      seats_field(r)))
    A('};')
    A('const unsigned layout_nroots = %d;' % len(M.live_roots))
    # heap record types by allocation size
    A('const LayoutHeapType layout_heap_types[] = {')
    bysize = collections.defaultdict(list)
    for st in M.structs:
        if st.heap_size:
            bysize[st.heap_size].append(st)
    k = 0
    for sz in sorted(bysize):
        st = max(bysize[sz], key=lambda s: getattr(s, 'nmem0', len(s.members)))   # the member count before the prune pass: the pick must not depend on it
        A('    { %d, %d },' % (sz, st.sid))
        k += 1
    A('    { 0, 0 }')
    A('};')
    A('const unsigned layout_nheap_types = %d;' % k)
    emit_array_counts(M, A)
    for i, (fn, lo, hi, cc) in enumerate(PRES['bssclear']):
        A('')
        if i == 0:
            A('')
        A(cc.lstrip() if cc else '/* the bss of [0x%08X, 0x%08X) */' % (lo, hi))
        A('void %s(void)' % fn)
        A('{')
        for r in M.live_roots:
            if getattr(r, 'raw', False) and r.base < hi and r.base + r.count > lo and not (lo <= r.base and r.base + r.count <= hi):
                a, b = max(lo, r.base), min(hi, r.base + r.count)
                A('    memset(bytes_store + %d, 0, %d);   /* the first %s of the untyped run 0x%08X+, inside the bss */' % (
                    raw_at[id(r)] + a - r.base, b - a, 'word' if b - a == 4 else '%d bytes' % (b - a), r.base))
        for r in M.live_roots:
            if getattr(r, 'raw', False) and lo <= r.base and r.base + r.count <= hi:
                A('    memset(bytes_store + %d, 0, %d);   /* the untyped run 0x%08X+%d */' % (raw_at[id(r)], r.count, r.base, r.count))
        for r in M.live_roots:
            if not getattr(r, 'raw', False) and lo <= r.base < hi:
                A('    memset(&%s, 0, sizeof %s);' % (r.cname, r.cname))
        A('    heap_arena_clear(0x%08Xu, 0x%Xu);   /* origin: the bss range; its bytes the overlay region block holds (the image is loaded into its arena) */' % (lo, hi - lo))
        A('}')
    for t, cc in PRES['ctail']:
        A(t)
    return text_edits('c', '\n'.join(L) + '\n')


def apply_fnalts(M):
    """`fnalt` lines: mark the pointer member of a record at an N64 offset as one that holds a function of a callback type in some states"""
    by_name = {}
    for st in M.structs:
        by_name[st.name] = st
        if getattr(st, 'rec_type', None):
            by_name.setdefault(st.rec_type, st)
    for (rec, off, altname, fnty) in FNALTS:
        st = by_name.get(rec)
        if st is None:
            raise SystemExit('heap_types.spec: fnalt %s +%d: no struct of that name' % (rec, off))
        if fnty not in FN_TYPES:
            raise SystemExit('heap_types.spec: fnalt %s +%d: no fntype %s' % (rec, off, fnty))
        for m in st.members:
            if m.off == off and m.ctype == 'ptr' and m.count == 1:
                m.fnalt, m.fnty = altname, fnty
                break
        else:
            raise SystemExit('heap_types.spec: fnalt %s +%d: no pointer member there' % (rec, off))


def emit_callbacks_c(want_header=False):
    L = []
    A = L.append
    H = []
    A('/* GENERATED by tools/native/gen_native.py from the `fntype` and `callback` lines of tools/native/heap_types.spec -- do not edit.')
    A(' *')
    A(' * The callbacks that members of the native state hold as function pointers (Blit.anim_func, BlitDescriptor.animfunc, CarSlot.cb ...) and the')
    A(' * ROM code address each one has in the N64 image word of such a member. Game code never reads an address from this table: only the serializer')
    A(' * (n64_import / n64_export) and the thunks that read a record out of the image compose and decode the word. */')
    A('#include "native/layout.h"')
    A('#include "native/layout_callbacks.h"')
    A('')
    A('/* the callbacks, by the type of the pointer that holds them; a function whose own signature differs from the type gets an adapter */')
    entry = {}
    for gi, (heading, ctext, htext) in enumerate(CB_GROUPS):
        cbs = [c for c in CALLBACKS if CB_GROUP[c[1]] == gi]
        if gi:
            A('')
            if heading:
                A(heading.lstrip())
        for (ty, addr, cn, proto) in cbs:
            ret, par = FN_TYPES[ty]
            if proto is None:
                A('%s %s%s;' % (ret, cn, par))
            else:
                A('%s %s%s;' % (proto[0], cn, proto[1]))
        if gi == 0:
            A('')
        for (ty, addr, cn, proto) in cbs:
            ret, par = FN_TYPES[ty]
            if proto is None or (split_params(proto[1]) == split_params(par) and proto[0] == ret):
                entry[addr] = cn        # the function has the type's signature (the prototype names its parameters only)
                continue
            entry[addr] = cn + '_cb'
            if CB_ADAPTER.get(addr) == 'hand':
                continue
            ftypes = split_params(par)
            ctypes = split_params(proto[1])
            args = []
            formal = []
            for i, ft in enumerate(ftypes):
                formal.append('%s a%d' % (ft, i) if ft != 'void' else 'void')
            for i, ct in enumerate(ctypes):
                if ct == 'void':
                    continue
                ft = ftypes[i] if i < len(ftypes) else ct
                if '*' in ft and '*' not in ct:
                    args.append('n64_map(a%d)' % i)       # the function still takes the N64 address of the object
                else:
                    args.append('a%d' % i)
            H.append('%s %s_cb(%s);' % (ret, cn, ', '.join(formal) if formal else 'void'))
            A('%s %s_cb(%s)' % (ret, cn, ', '.join(formal) if formal else 'void'))
            A('{')
            call = '%s(%s)' % (cn, ', '.join(args))
            A('    %s;' % (('return (%s)%s' % (ret, call)) if ret != 'void' else call))
            A('}')
        L.extend(ctext)
        H.extend(htext)
    A('')
    A('const LayoutCallback layout_callbacks[] = {')
    for (ty, addr, cn, proto) in sorted(CALLBACKS, key=lambda c: c[1]):
        A('    { 0x%08Xu, (AnyFn)%s },' % (addr, entry[addr]))
    A('    { 0, 0 }')
    A('};')
    A('const unsigned layout_ncallbacks = %d;' % len(CALLBACKS))
    if want_header:
        HL = ['/* GENERATED by tools/native/gen_native.py from the `callback` lines of tools/native/heap_types.spec -- do not edit.',
              ' *',
              ' * The callbacks of a function-pointer type whose own signature is not the type\'s (the spec line gives the prototype of the function): NAME_cb is the',
              ' * function of the type that calls NAME. A callback with the signature of its type is stored by its own name. */',
              '#ifndef NATIVE_LAYOUT_CALLBACKS_H', '#define NATIVE_LAYOUT_CALLBACKS_H', '#include "native/types.h"', ''] + H + ['', '#endif']
        return '\n'.join(HL) + '\n'
    return '\n'.join(L) + '\n'


def split_params(par):
    """the parameter types of a C parameter list in parentheses: ['Blit *', 's16'] (names dropped)"""
    inner = par.strip()[1:-1].strip()
    if inner in ('', 'void'):
        return ['void']
    out = []
    for p_ in inner.split(','):
        p_ = p_.strip()
        mm = re.match(r'(.*?[\s\*])(\w+)$', p_)
        out.append(mm.group(1).strip() if mm else p_)
    return out


def emit_tsv(M):
    L = ['# GENERATED by tools/native/gen_native.py: the native layout table. native_off = offsetof in the native struct; n64_off = byte offset in the N64 record / block; es = N64 element stride; endian is big on the N64 side, host on the native side.',
         'scope\tblock\tmember\tn64_off\tnative_off\twidth\tcount\tes\tendian\tkind\ttarget\talt\tsource\tweight']
    for r in M.live_roots:
        if getattr(r, 'raw', False):
            continue
        if r.struct is None:
            w = SIZE.get(r.ctype, 4)
            at = root_attrs(r)[0]
            L.append('\t'.join(map(str, ['root', r.cname, '', '0x%08X' % (r.base + getattr(r, 'off0', 0)), 0, w, r.count, (r.stride if r.array else w), 'be',
                                         r.ctype, at.get('tsv_target', ''), '', at.get('src', ''), at.get('w', r.weight)])))
        else:
            at = root_attrs(r)[0]
            L.append('\t'.join(map(str, ['root', r.cname, '', '0x%08X' % r.base, 0, r.struct.n64_size, r.count, r.stride if r.array else r.struct.n64_size,
                                         'be', 'struct', r.struct.name, '', at.get('src', ''), at.get('w', '')])))
    for st in M.structs:
        for (nm, path, n64, noff, cnt, es, ct, w, tgs, m) in flat_rows(st):
            L.append('\t'.join(map(str, ['member', st.name, nm, '0x%X' % n64, noff, w, cnt, es, 'be', ct,
                                         tgs.name if tgs is not None else '',
                                         ','.join(['%s:%s' % a for a in m.alts] + (['%s:fn %s' % (m.fnalt, m.fnty)] if m.fnalt else []) + ['%s:%s@%d' % (e[0], e[1], e[2]) for ly in m.altst for e in ly]), m.src, m.weight])))
    return '\n'.join(L) + '\n'


def emit_raw(M):
    L = ['# GENERATED by tools/native/gen_native.py: the untyped byte runs: touched in the 22 sessions with no member covering them, or the bytes of placeholder globals no code names (prune pass): N64 address, length, offset in bytes_store. Each is a block with no layout: a name that code starts to use (prune_keep.tsv) or a typing in the state tables brings it back as a typed global, regenerate, and it leaves this list.',
         'n64_base\tlength\tstore_offset']
    offs, size = raw_store(M)
    for r in M.live_roots:
        if getattr(r, 'raw', False):
            L.append('0x%08X\t%d\t%d' % (r.base, r.count, offs[id(r)]))
    return '\n'.join(L) + '\n'


def raw_store(M):
    """the offset of every untyped run in bytes_store and the store's size; a spec `rawgap ADDR N` leaves N unused store bytes before the run at ADDR
    (the bytes of a run a lane removed without moving the runs after it)"""
    offs = {}
    off = 0
    for r in M.live_roots:
        if getattr(r, 'raw', False):
            off += RAW_GAP.get(r.base, 0)
            offs[id(r)] = off
            off += r.count
    return offs, off


def emit_report(M):
    R = M.report
    L = ['# Native state model (generated by tools/native/gen_native.py)', '']
    nm = sum(len(s.members) for s in M.structs)
    rawn = sum(1 for r in M.live_roots if getattr(r, 'raw', False))
    plain = sum(1 for r in M.live_roots if r.struct is None) - rawn
    L.append('- global blocks (roots): %d  (%d scalars or arrays of scalars, %d structs or arrays of structs) and %d untyped byte runs' % (len(M.live_roots) - rawn, plain, len(M.live_roots) - plain - rawn, rawn))
    L.append('- struct types: %d  (%d of them heap record types), members: %d' % (len(M.structs), sum(1 for s in M.structs if s.heap_size), nm))
    ptrs = sum(1 for s in M.structs for m in s.members if m.ctype == 'ptr') + sum(1 for r in M.live_roots if r.ctype == 'ptr')
    typed = sum(1 for s in M.structs for m in s.members if m.ctype == 'ptr' and m.target is not None)
    L.append('- pointer members: %d, with a typed target: %d' % (ptrs, typed))
    L.append('- function-pointer members: %d (types: %s), pointer members that may hold a function: %d, callbacks in the table of layout_callbacks.c: %d' %
             (sum(1 for s in M.structs for m in s.members if m.ctype == 'fn'), ', '.join(sorted(FN_TYPES)),
              sum(1 for s in M.structs for m in s.members if m.fnalt), len(CALLBACKS)))
    L.append('- union alternatives: %d, views kept out of the structs: %d, bytes members covering view-only bytes: %d' %
             (sum(len(m.alts) for s in M.structs for m in s.members), sum(len(s.views) for s in M.structs),
              sum(1 for s in M.structs for m in s.members if m.ctype == 'bytes')))
    P = R.get('prune')
    if P:
        L.append('- prune pass (tools/native/prune_used.tsv: the names code uses): members %d -> %d, placeholder-named members %d -> %d, struct types %d -> %d, globals %d -> %d (%d collapsed into %d raw runs of %d bytes)'
                 % (P['before'], P['after'], P['ph_before'], P['ph_after'], P['structs_before'], P['structs_after'], P['roots_before'], P['roots_after'], P['roots_collapsed'], P['raw_runs'], P['root_bytes']))
        L.append('  - member pass: %d placeholder members no code uses collapsed into %d pads `_pad_0x<offset>` (%d holes of %d bytes between them joined); %d of the pads remain after the globals pass; %d union alternatives dropped, %d promoted to the member, %d union carriers renamed to a pad name, %d nested members collapsed'
                 % (P['members_collapsed'], P['pads'], P['holes_joined'], P['hole_bytes_joined'], P['pads_final'], P['alts_dropped'], P['promoted'], P['carriers'], P['nested_collapsed']))
    N = R.get('names')
    if N:
        L.append('- names (tools/native/names/rename.tsv, applied before the prune pass; every old name and what it is now: names/applied.tsv): %d globals, %d struct types, %d members renamed; %d struct types merged into an identical type, %d globals merged into the block over the same record'
                 % (N.get('root', 0), N.get('type', 0), N.get('field', 0), R.get('names_merged', (0, 0))[0], R.get('names_merged', (0, 0))[1]))
    L.append('')
    L.append('## Coverage of the access trace (tools/refactor/data/access_trace.tsv.gz: every address a port touched in the 22 sessions; measured before the prune pass)')
    t, tt = R.get('touched', 0), R.get('touched_typed', 0)
    ct = R.get('cov_touched', {})
    L.append('- bytes touched in the sessions: %d; in a scalar or pointer member (or a u8 array of view-only bytes): %d; in a `bytes` member: %d; with no native member: %d'
             % (t, ct.get(1, 0), ct.get(2, 0), t - sum(ct.values())))
    L.append('- of them, before the placeholder pass (blocks the state map and the record tables place): %d; the placeholder pass made %d blocks (%d access atoms)'
             % (tt, R.get('placeholders', (0, 0))[0], R.get('placeholders', (0, 0))[1]))
    cs = R.get('cov_static_only', {})
    L.append('- bytes only a state-map row names (no session touched them): in a scalar member %d, in a `bytes` member %d (static heap-block rows with no access shape), with no member %d'
             % (cs.get(1, 0), cs.get(2, 0), cs.get(0, 0)))
    L.append('- state-map leaves (static access analysis) whose bytes no root kept and no session touched: %d, given placeholder members' % R.get('leaf_atoms_unowned', 0))
    L.append('- literal addresses of the static scan (every ld/st at a constant address in the production sources) whose bytes nothing else covered: %d, given placeholder members' % R.get('scan_atoms_unowned', 0))
    L.append('- arrays that grew to the highest element a session touched: %d (%s)' % (len(R.get('grown', [])), ', '.join('%s %d->%d' % (g[0], g[2], g[3]) for g in R.get('grown', [])[:6]) + ' ...'))
    nb = nu = 0
    nmem = nnamed = 0
    for r in M.live_roots:
        if getattr(r, 'raw', False):
            continue
        if r.struct is None:
            b = r.count * SIZE.get(r.ctype, 4)
            named = bool(getattr(r, 'named', False))
            nmem += 1
            nnamed += named
        else:
            ms = r.struct.members
            b = (r.count if r.array else 1) * sum(m.w * m.count if m.ctype != 'bytes' else m.count for m in ms)
            named = any(m.named for m in ms)
            nmem += len(ms)
            nnamed += sum(1 for m in ms if m.named)
        if named:
            nb += b
        else:
            nu += b
    L.append('- typed bytes in blocks that have a named member: %d; in blocks whose every member is an unk_ name from the access trace: %d (members and plain blocks with a real name: %d of %d)' % (nb, nu, nnamed, nmem))
    L.append('- overlap resolution (one home per byte): ' + ', '.join('%s %d' % kv for kv in sorted(R.get('ownership', {}).items())))
    L.append('')
    L.append('## Left out of the model')
    for k, v in sorted(R['skipped'].items()):
        L.append('- %s: %d rows%s' % (k, v, (' (%d bytes)' % R['skipped_bytes'][k]) if R['skipped_bytes'].get(k) else ''))
    for k, v in sorted(R['rec_skipped'].items()):
        L.append('- record rows, %s: %d' % (k, v))
    for k, v in sorted(R['rec_dropped'].items()):
        L.append('- record rows dropped, %s: %d' % (k, v))
    L.append('')
    ru = R.get('rec_unplaced', {})
    L.append('## Record types (names/rec_fields.tsv): %d; fields in a struct: %d types (curated array elements, interior pieces of state blocks, heap records); no struct: %d' %
             (R.get('rec_types', 0), R.get('rec_types', 0) - len(ru), len(ru)))
    for t, why in ru.items():
        L.append('- `%s`: %s' % (t, why))
    L.append('')
    L.append('## Renamed (name clash with a macro, a C identifier or another block)')
    for a, b in M.names.renamed:
        L.append('- `%s` -> `%s`' % (a, b))
    L.append('')
    L.append('## Views (overlapping accesses kept out of the struct)')
    for s in M.structs:
        if s.views:
            L.append('- `%s`: %s' % (s.name, ', '.join('%s %s@0x%X%s' % (v[1], v[0], v[2], ('x%d' % v[4]) if v[4] > 1 else '') for v in s.views[:12]) + (' ...' if len(s.views) > 12 else '')))
    for t, cc in PRES['mdtext']:      # `mdtext ;;TEXT`: lines of the report written by a lane (its notes)
        L.append(t)
    return '\n'.join(L) + '\n'


# ---------------------------------------------------------------------------------------------------- the prune pass
# ---------------------------------------------------------------------------------------------------- names (the rename table)
RENAME = os.path.join(HERE, 'names', 'rename.tsv')       # tools/native/names_merge.py: the names of the naming lanes, merged
APPLIED = os.path.join(HERE, 'names', 'applied.tsv')     # what apply_names did: every old name, the name it has in types.h now (merges and derived names included)


def load_renames():
    """{kind: {old: new}} of names/rename.tsv; kind root | type | field (old = OldStruct.member)"""
    ren = {'root': {}, 'type': {}, 'field': {}}
    if os.path.exists(RENAME):
        for r in tsv(RENAME):
            if r[0] in ren:
                ren[r[0]][r[1]] = r[2]
    return ren


def struct_names(st):
    """every member name of a struct (members, union alternatives, narrower views, function alternatives)"""
    out = []
    for m in st.members:
        out.append(m.name)
        out.extend(n for n, c in m.alts)
        for ly in m.altst:
            for (nm, ct, noff, w, n64, al) in ly:
                out.append(nm)
                out.extend(n for n, c in al)
        if m.fnalt:
            out.append(m.fnalt)
    return out


def rename_member(st, old, new):
    """rename the member / alternative called `old` of a struct; True when there was one"""
    hit = False
    for m in st.members:
        if m.name == old:
            m.name, hit = new, True
        if m.fnalt == old:
            m.fnalt, hit = new, True
        if any(n == old for n, c in m.alts):
            m.alts = [(new if n == old else n, c) for n, c in m.alts]
            hit = True
        nl = []
        for ly in m.altst:
            ent = []
            for (nm, ct, noff, w, n64, al) in ly:
                if nm == old:
                    nm, hit = new, True
                if any(n == old for n, c in al):
                    al = [(new if n == old else n, c) for n, c in al]
                    hit = True
                ent.append((nm, ct, noff, w, n64, al))
            nl.append(ent)
        m.altst = nl
    return hit


def same_layout(a, b):
    """two structs that have the same members (name, kind, N64 offset, width, count, stride, target) at the same native offsets"""
    if a.n64_size != b.n64_size or a.native_size != b.native_size or len(a.members) != len(b.members):
        return False
    for x, y in zip(a.members, b.members):
        if (x.name, x.ctype, x.off, x.w, x.count, x.es, x.native_off, x.alts, x.altst, x.fnalt) != (y.name, y.ctype, y.off, y.w, y.count, y.es, y.native_off, y.alts, y.altst, y.fnalt):
            return False
        if (x.target.name if x.target is not None else x.ptype) != (y.target.name if y.target is not None else y.ptype):
            return False
        if x.ctype == 'nested' and x.innerst is not y.innerst:
            return False
    return True


def drop_struct(M, st, into):
    """remove `st` from the model; whatever pointed at it points at `into`"""
    for r in M.roots:
        if r.struct is st:
            r.struct = into
    for r in M.live_roots:
        if r.struct is st:
            r.struct = into
        if r.target is st:
            r.target = into
    for o in M.structs:
        for m in o.members:
            if m.target is st:
                m.target = into
            if m.innerst is st:
                m.innerst = into
                m.inner = into.name
    for k, v in list(SPEC_STRUCTS.items()):
        if v is st:
            SPEC_STRUCTS[k] = into
    M.structs = [o for o in M.structs if o is not st]
    for i, o in enumerate(M.structs):
        o.sid = i


def apply_names(M):
    """The naming lanes' names (names/rename.tsv, made by names_merge.py), applied to the finished model before the prune pass: members (old
    name `OldStruct.member`), struct types (and SID_<type> with them), globals. A global that gets a name another global has is a second
    block over the same record (same address, count and stride, other members): its members move into the first one's struct. A type that gets the name
    of another type must have the same layout and is merged into it. Every other collision is an error (names/decisions.tsv). A global renamed
    from `<old>` whose struct is `<old>_t` renames the struct `<new>_t` unless the table renames it. The result (what every old name is now) is
    names/applied.tsv, which the rewrite of the sources (tools/native/names_rewrite.py) reads."""
    ren = load_renames()
    M.report['names'] = None
    for st in M.structs:
        st.orig = st.name
        st.mold = {}
    if not any(ren.values()):
        return
    names = M.names
    problems = []
    stale = []          # rows of the naming tables for a placeholder the model no longer has (the code dropped or renamed it): reported, not fatal
    by_struct = {st.name: st for st in M.structs}
    by_root = {r.cname: r for r in M.live_roots if not getattr(r, 'raw', False)}
    applied = []
    # a field row may name its struct by the name the table gives it (a lane that named members against types.h after the rename):
    # the struct the type row renames, or the `<new>_t` struct of a renamed global
    by_new = {}
    for old, new in ren['type'].items():
        if old in by_struct:
            by_new.setdefault(new, by_struct[old])
    for old, new in ren['root'].items():
        if (old + '_t') in by_struct and (old + '_t') not in ren['type']:
            by_new.setdefault(new + '_t', by_struct[old + '_t'])
    # members
    for key, new in sorted(ren['field'].items()):
        sname, old = key.split('.', 1)
        st = by_struct.get(sname) or by_new.get(sname)
        if st is None:
            stale.append('field %s: no struct %s' % (key, sname))
            continue
        if not rename_member(st, old, new):
            stale.append('field %s: no member %s in %s' % (key, old, sname))
            continue
        st.mold[new] = old
        applied.append(('field', key, new))
    # struct types: the table's, then <new>_t for the struct of a renamed global
    trn = {}
    for old, new in ren['type'].items():
        if old not in by_struct:
            problems.append('type %s: no such struct' % old)
        else:
            trn[old] = new
    # a global named like another global: the second block over the same record
    merges = []
    for old, new in sorted(ren['root'].items()):
        r = by_root.get(old)
        if r is not None and new in by_root and new != old and new not in ren['root']:
            merges.append((r, by_root[new]))
    merged_roots = {id(r) for r, _ in merges}
    for old, new in sorted(ren['root'].items()):
        r = by_root.get(old)
        if r is None:
            stale.append('root %s: no such global' % old)
            continue
        if id(r) not in merged_roots and r.struct is not None and r.struct.name == old + '_t' and r.struct.name not in trn and (new + '_t') != r.struct.name:
            trn[r.struct.name] = new + '_t'
    # the new names, checked
    seen = {}
    for st in M.structs:
        seen[trn.get(st.name, st.name)] = ('type', st.name)
    for r in M.live_roots:
        if getattr(r, 'raw', False):
            continue
        n = ren['root'].get(r.cname, r.cname)
        if id(r) in merged_roots:
            continue
        if n in seen and seen[n][1] != r.cname:
            problems.append('root %s -> %s: the name is also %s %s' % (r.cname, n, seen[n][0], seen[n][1]))
        seen[n] = ('root', r.cname)
    tmerge = []
    for st in M.structs:
        n = trn.get(st.name, st.name)
        if n in names.sys and n != st.name:
            problems.append('type %s -> %s: a system or game identifier' % (st.name, n))
    for old, new in sorted(trn.items()):
        other = next((o for o in M.structs if o.name == new and o is not by_struct[old]), None)
        if other is not None:
            tmerge.append((by_struct[old], other))
            continue
        for o in M.structs:
            if o is not by_struct[old] and trn.get(o.name, o.name) == new:
                problems.append('type %s -> %s: another type is renamed to the same name (%s)' % (old, new, o.name))
    for r in M.live_roots:
        n = ren['root'].get(r.cname)
        if n is not None and id(r) not in merged_roots and n in names.sys and n != r.cname:
            problems.append('root %s -> %s: a system or game identifier' % (r.cname, n))
    for st in M.structs:
        ns = struct_names(st)
        dup = [n for n, c in collections.Counter(ns).items() if c > 1]
        for n in dup:
            problems.append('struct %s: member name %s twice after the rename' % (st.name, n))
        for n in ns:
            if n in names.macros and st.mold.get(n):
                problems.append('struct %s: member %s is a macro name' % (st.name, n))
    if stale:
        print('apply_names: %d stale naming rows (no such type, member or global left in the model):\n  %s' % (len(stale), '\n  '.join(stale)))
    if problems:
        raise SystemExit('apply_names:\n  ' + '\n  '.join(problems))
    # types: merge the identical ones, rename the others
    for frm, into in tmerge:
        if frm.heap_size != into.heap_size and frm.heap_size:
            raise SystemExit('apply_names: type %s -> %s: a heap record type cannot merge into %s' % (frm.name, into.name, into.name))
        if not same_layout(frm, into):
            raise SystemExit('apply_names: type %s -> %s: the structs differ, they cannot merge (names/decisions.tsv: give it another name)' % (frm.name, into.name))
        applied.append(('type', frm.name, into.name))
        applied.append(('sid', 'SID_' + frm.name, 'SID_' + into.name))
        drop_struct(M, frm, into)
    done_t = {frm.name for frm, _ in tmerge}
    for old, new in sorted(trn.items()):
        if old in done_t:
            continue
        st = by_struct[old]
        names.used.discard(old)
        names.used.add(new)
        st.name = new
        applied.append(('type', old, new))
        applied.append(('sid', 'SID_' + old, 'SID_' + new))
    # globals
    for r, into in merges:
        if r.struct is None or into.struct is None:
            raise SystemExit('apply_names: root %s -> %s: only struct globals merge' % (r.cname, into.cname))
        if (r.base, r.array, r.count, r.stride) != (into.base, into.array, into.count, into.stride):
            raise SystemExit('apply_names: root %s -> %s: not the same array (0x%08X x%d stride %d / 0x%08X x%d stride %d)' % (
                r.cname, into.cname, r.base, r.count, r.stride, into.base, into.count, into.stride))
        have = bytearray(max(into.struct.n64_size, r.struct.n64_size) + 0x100)
        for m in into.struct.members:
            for a, b in member_intervals(m):
                have[a:b] = b'\x01' * (b - a)
        for m in r.struct.members:
            for a, b in member_intervals(m):
                if any(have[a:b]):
                    raise SystemExit('apply_names: root %s -> %s: member %s overlaps a member of %s' % (r.cname, into.cname, m.name, into.struct.name))
        for m in r.struct.members:
            if m.name in struct_names(into.struct):
                raise SystemExit('apply_names: root %s -> %s: member name %s is in both structs' % (r.cname, into.cname, m.name))
        old_struct = r.struct
        into.struct.members = into.struct.members + list(r.struct.members)
        into.struct.n64_size = max(into.struct.n64_size, r.struct.n64_size)
        into.struct.native_size = 0
        layout_struct(into.struct, names)
        M.live_roots = [x for x in M.live_roots if x is not r]
        M.roots = [x for x in M.roots if x is not r]
        applied.append(('root', r.cname, into.cname))
        if not any(x.struct is old_struct for x in M.live_roots) and not any(m.target is old_struct or m.innerst is old_struct for o in M.structs for m in o.members):
            applied.append(('type', old_struct.name, into.struct.name))
            applied.append(('sid', 'SID_' + old_struct.name, 'SID_' + into.struct.name))
            drop_struct(M, old_struct, into.struct)
    for old, new in sorted(ren['root'].items()):
        r = by_root.get(old)
        if r is None or id(r) in merged_roots:
            continue
        names.used.discard(old)
        names.used.add(new)
        r.cname = new
        applied.append(('root', old, new))
    for st in M.structs:
        st.native_size = 0
    for st in struct_order(M.structs):
        if not st.native_size:
            layout_struct(st, names)
    M.report['names'] = dict(collections.Counter(k for k, o, n in applied if k != 'sid'))
    M.report['names_merged'] = (len(tmerge), len(merges))
    M.report['applied'] = applied


def emit_applied(M):
    L = ['# GENERATED by tools/native/gen_native.py (apply_names): every name the rename table (names/rename.tsv) changed, and the name it has in types.h now.',
         '# kind: root | type | field (old = OldStruct.member: the member keeps its owner name only here; sid = SID_<type>). A merged global or type has the name of the one it merged into.',
         'kind\told\tnew']
    for k, o, n in sorted(M.report.get('applied') or [], key=lambda x: ({'type': 0, 'sid': 1, 'root': 2, 'field': 3}[x[0]], x[1])):
        L.append('%s\t%s\t%s' % (k, o, n))
    return '\n'.join(L) + '\n'


def load_prune_used():
    """{kind: set} of the names code uses (prune_used.tsv + prune_keep.tsv): field -> {(struct, member)}, root / type / sid -> {name};
    None when the table does not exist (no pruning)"""
    if not os.path.exists(PRUNE_USED):
        return None
    used = {'field': set(), 'root': set(), 'type': set(), 'sid': set()}
    for p in (PRUNE_USED, PRUNE_KEEP):
        if os.path.exists(p):
            for r in tsv(p):
                if r[0] == 'field':
                    used['field'].add((r[1], r[2]))
                elif r[0] in used:
                    used[r[0]].add(r[2])
    return used


def member_intervals(m):
    """the N64 bytes (offset in the struct) a member covers, as [lo, hi) intervals"""
    if m.ctype == 'bytes':
        return [(m.off, m.off + m.count)]
    if m.ctype == 'nested':
        out = []
        for k in range(m.count):
            for (nm, path, n64, noff, cnt, es, ct, w, tg, lm) in flat_rows(m.innerst):
                b = m.off + k * m.es + n64
                if ct == 'bytes':
                    out.append((b, b + cnt))
                else:
                    out.extend((b + j * es, b + j * es + w) for j in range(cnt))
        return out
    return m.ranges()


def used_field(st, n):
    """does code use member n of struct st by name: in the table under the name it has now, or under the one it had before apply_names"""
    return (st.name, n) in used_names_field(st) or (getattr(st, 'orig', st.name), getattr(st, 'mold', {}).get(n, n)) in used_names_field(st)


_USED = {}


def used_names_field(st):
    return _USED['field']


def type_used(st, used):
    o = getattr(st, 'orig', st.name)
    return st.name in used['type'] or o in used['type'] or ('SID_' + st.name) in used['sid'] or ('SID_' + o) in used['sid']


def prune_member(st, m, used, stat):
    """what a member becomes when it is judged by the names code uses. Returns True when it stays (possibly with fewer alternative
    names or another name), False when it collapses into padding. A name is kept when code uses it or when it is a real name
    (placeholder_names.py): only placeholders are collapsed."""
    def keep_name(n):
        return used_field(st, n) or not placeholder_class(n, m.off)
    if m.ctype == 'nested':
        if keep_name(m.name):
            return True
        stat['nested_collapsed'] += 1
        return False
    alts = [(n, c) for n, c in m.alts if keep_name(n)]
    layers = []
    for ly in m.altst:
        ent = []
        for (nm, ct, noff, w, n64, al) in ly:
            al2 = [(n, c) for n, c in al if keep_name(n)]
            if keep_name(nm):
                ent.append((nm, ct, noff, w, n64, al2))
            elif al2:
                ent.append((al2[0][0], al2[0][1], noff, w, n64, al2[1:]))
        if ent:
            layers.append(ent)
    fn_ok = bool(m.fnalt) and keep_name(m.fnalt)
    if keep_name(m.name):
        stat['alts_dropped'] += (len(m.alts) - len(alts)) + sum(len(ly) for ly in m.altst) - sum(len(ly) for ly in layers)
        m.alts, m.altst = alts, layers
        return True
    if alts:
        # the primary name is a placeholder nobody uses, a same-shape view is used (or real): it becomes the member
        pick = next((a for a in alts if used_field(st, a[0])), alts[0])
        alts.remove(pick)
        stat['promoted'] += 1
        m.name, m.ctype = pick
        m.alts, m.altst = alts, layers
        return True
    if layers or fn_ok:
        # narrower views or a function alternative are used: the member stays as their storage under a padding name
        stat['carriers'] += 1
        m.name = '_pad_0x%X' % m.off
        m.alts, m.altst = [], layers
        return True
    return False


def raw_unused_ranges():
    """the [lo, hi) N64 ranges of tools/native/raw_unused.tsv: untyped runs that no native code reads (the measurement and the evidence are in the
    file); they leave the raw runs"""
    p = os.path.join(HERE, 'raw_unused.tsv')
    out = []
    if os.path.exists(p):
        for l in open(p):
            f = l.rstrip('\n').split('\t')
            if l.startswith('#') or f[0] == 'area' or len(f) < 3:
                continue
            for rg in f[2].split(','):
                lo, hi = rg.split('-')
                out.append((int(lo, 16), int(hi, 16)))
    return out


def collapse_roots(M, used, stat):
    """Placeholder globals no code names collapse into untyped byte runs (raw roots, one store: bytes_store): a scalar or array global
    whose name nobody uses, a struct global whose struct type nobody uses and whose members are all padding. The runs are the contiguous
    bytes the collapsed globals covered, so one-home-per-byte and the byte coverage are unchanged. Structs left without a root, a pointer
    to them or a user are removed from the model. Real names and globals code uses stay."""
    stat['roots_before'] = len(M.live_roots)
    keep, gone = [], []
    for r in M.live_roots:
        if getattr(r, 'raw', False) or not placeholder_class(r.cname) or r.cname in used['root']:
            keep.append(r)
            continue
        if r.struct is not None:
            st = r.struct
            if type_used(st, used) or any(not (m.ctype == 'bytes' and m.name.startswith('_pad_0x')) for m in st.members):
                keep.append(r)
                continue
        gone.append(r)
    cover = bytearray(0x800000)
    for r in gone:
        if r.struct is None:
            base, es, w = root_elems(r)
            for k in range(r.count):
                a = (base + k * es) & 0x7FFFFF
                cover[a:a + w] = b'\x01' * w
        else:
            for e in range(r.count if r.array else 1):
                eb = r.base + e * (r.stride if r.array else 0)
                for m in r.struct.members:
                    for a, b in member_intervals(m):
                        pa = (eb + a) & 0x7FFFFF
                        cover[pa:pa + (b - a)] = b'\x01' * (b - a)
    for lo, hi in raw_unused_ranges():      # bytes no native code reads (tools/native/raw_unused.tsv): no home in the model, the residue holds them
        cover[lo & 0x7FFFFF:hi & 0x7FFFFF] = bytes((hi - lo))
    raws = []
    for mt in re.finditer(rb'\x01+', bytes(cover)):
        a, b = mt.span()
        r = Root('raw_%08X' % (0x80000000 + a))
        r.base = 0x80000000 + a
        r.array = True
        r.count = b - a
        r.stride = 1
        r.ctype = 'u8'
        r.struct = None
        r.members = None
        r.off0 = 0
        r.weight = 0
        r.named = False
        r.cname_want = r.name
        r.cname = r.name
        r.raw = True
        raws.append(r)
    M.live_roots = sorted(keep + raws, key=lambda r: (r.base, r.name))
    M.report['raw_runs'] = (len(raws), sum(r.count for r in raws))
    stat['roots_collapsed'] = len(gone)
    stat['root_bytes'] = sum(r.count for r in raws)
    stat['raw_runs'] = len(raws)
    stat['roots_after'] = len(M.live_roots)
    # structs that nothing needs any more
    spec = set(id(x) for x in SPEC_STRUCTS.values())
    while True:
        refd = set(id(r.struct) for r in M.live_roots if r.struct is not None)
        for st in M.structs:
            for m in st.members:
                if m.ctype == 'nested' and m.innerst is not None:
                    refd.add(id(m.innerst))
                if m.target is not None and not isinstance(m.target, str):
                    refd.add(id(m.target))
        dead = [st for st in M.structs if id(st) not in refd and placeholder_class(st.name) and not st.heap_size and not getattr(st, 'rec_type', None)
                and id(st) not in spec and not type_used(st, used)]
        if not dead:
            break
        gone_ids = set(id(x) for x in dead)
        M.structs = [st for st in M.structs if id(st) not in gone_ids]
        stat['structs_removed'] += len(dead)
    for i, st in enumerate(M.structs):
        st.sid = i


def prune_placeholders(M):
    """Placeholder members no code uses by name collapse to padding: one `u8 _pad_0x<offset>[n]` (kind bytes) per gap between the members
    that stay (a member code uses, or a real name). The pad covers the bytes of the collapsed members and, between them, the bytes no member
    of the struct covers (never accessed), so a struct that was a scatter of 3000 unk_ members becomes a few pads. A pad does not span an
    uncovered byte when another global block has a home there at any placement of the struct (a root owns it: one home per byte): there it
    ends, and the next pad starts after. Every byte that had a member still has one, and no byte gets two.
    A name counts as used when it is in prune_used.tsv / prune_keep.tsv (tools/native/naming_worklist.py). Real names stay even when unused."""
    used = load_prune_used()
    M.report['prune'] = None
    if used is None:
        return
    _USED['field'] = used['field']
    stat = collections.Counter()
    # placements of every struct (roots only: records and heap types are placed at run time and claim what they cover)
    place = collections.defaultdict(list)
    for r in M.live_roots:
        if getattr(r, 'raw', False) or r.struct is None:
            continue
        for e in range(r.count if r.array else 1):
            place[r.struct.sid].append(((r.base + e * (r.stride if r.array else 0)) & 0x7FFFFF))
    nested_in = set()
    for st in M.structs:
        for m in st.members:
            if m.ctype == 'nested':
                nested_in.add(m.innerst.sid)
    own = M.owner
    before = after = ph_before = ph_after = 0
    for st in M.structs:
        st.nmem0 = len(st.members)
        before += len(st.members)
        ph_before += sum(1 for m in st.members if placeholder_class(m.name, m.off))
        keep, cut = [], []
        for m in st.members:
            if prune_member(st, m, used, stat):
                keep.append(m)
            else:
                stat['members_collapsed'] += 1
                cut.append(m)
        if cut:
            ext = st.n64_size
            for m in keep + cut:
                for a, b in member_intervals(m):
                    ext = max(ext, b)
            role = bytearray(ext + 1)         # 0 no member, 1 a collapsed member, 2 a member that stays
            for m in cut:
                for a, b in member_intervals(m):
                    role[a:b] = b'\x01' * (b - a)
            for m in keep:
                for a, b in member_intervals(m):
                    role[a:b] = b'\x02' * (b - a)
            # a hole (no member) may join the pads around it when no root has a home there at any placement and the struct is no nested element
            def hole_free(a, b):
                if st.sid in nested_in:
                    return False
                return not any(any(own[(p + x) & 0x7FFFFF] for x in range(a, b)) for p in place.get(st.sid, ()) if (p + b) <= 0x800000)
            pads = []
            i = 0
            while i <= ext:
                if role[i] != 1:
                    i += 1
                    continue
                a = j = i
                while j <= ext:
                    if role[j] == 1:
                        j += 1
                        continue
                    if role[j] == 2:
                        break
                    h = j
                    while h <= ext and role[h] == 0:
                        h += 1
                    if h > ext or role[h] != 1 or not hole_free(j, h):
                        break
                    stat['holes_joined'] += 1
                    stat['hole_bytes_joined'] += h - j
                    j = h
                # trim: the run [a, j) ends after a collapsed byte
                pads.append((a, j))
                i = j
            for a, b in pads:
                keep.append(Member('_pad_0x%X' % a, 'bytes', a, 1, b - a, 1, 0, False, 'prune'))
            stat['pads'] += len(pads)
        st.members = keep
        after += len(keep)
        ph_after += sum(1 for m in keep if placeholder_class(m.name, m.off))
    collapse_roots(M, used, stat)
    after = sum(len(st.members) for st in M.structs)
    ph_after = sum(1 for st in M.structs for m in st.members if placeholder_class(m.name, m.off))
    stat['pads_final'] = sum(1 for st in M.structs for m in st.members if m.ctype == 'bytes' and m.name.startswith('_pad_0x'))
    stat['structs_before'] = len(M.structs) + stat['structs_removed']
    stat['structs_after'] = len(M.structs)
    for st in M.structs:
        st.native_size = 0
    for st in struct_order(M.structs):
        if not st.native_size:
            layout_struct(st, M.names)
    M.report['prune'] = dict(dict.fromkeys(('members_collapsed', 'pads', 'alts_dropped', 'promoted', 'carriers', 'nested_collapsed', 'holes_joined', 'hole_bytes_joined', 'roots_collapsed', 'root_bytes', 'raw_runs', 'structs_removed', 'roots_before', 'roots_after', 'pads_final', 'structs_before', 'structs_after'), 0),
                             **dict(stat), before=before, after=after, ph_before=ph_before, ph_after=ph_after)


def apply_root_attrs(M):
    """`rootattr` kinds and pointees, on the final names: kind=K (a scalar root's kind), ptr=TARGET (a pointer root's pointee, as ptrglobal), fn=FNTYPE"""
    typed = {st.name: st for st in M.structs}
    # drop (a root another root's elements replaced: its bytes are theirs) and count=N (the element count a lane gave it)
    dropped = [r for r in M.live_roots if not getattr(r, 'raw', False) and root_attrs(r)[0].get('drop') == 'type']
    M.live_roots = [r for r in M.live_roots if getattr(r, 'raw', False) or 'drop' not in root_attrs(r)[0]]
    # drop=type: the record type of the dropped root goes with it when nothing else has it (no root, member, spec struct, addroot or code): its bytes
    # were never that record
    refd = set(id(r.struct) for r in M.live_roots if r.struct is not None)
    for st in M.structs:
        for m in st.members:
            if m.ctype == 'nested' and m.innerst is not None:
                refd.add(id(m.innerst))
            if m.target is not None and not isinstance(m.target, str):
                refd.add(id(m.target))
    spec, added, used = set(id(x) for x in SPEC_STRUCTS.values()), set(a[2] for a in ROOT_ADDS), load_prune_used()
    gone = set(id(r.struct) for r in dropped if r.struct is not None and id(r.struct) not in refd | spec and r.struct.name not in added and not type_used(r.struct, used))
    if gone:
        M.structs = [st for st in M.structs if id(st) not in gone]
        typed = {st.name: st for st in M.structs}
        for i, st in enumerate(M.structs):
            st.sid = i
    for (name, addr, what, count, stride) in ROOT_ADDS:
        # `addroot NAME ADDR KIND|STRUCT COUNT [STRIDE] | ... ;;TEXT`: a root a lane added (its bytes leave the untyped runs, recut_raws)
        r = Root(name)
        r.base, r.count, r.array = addr, count, count > 1
        r.cname = r.cname_want = name
        r.weight, r.named = 10 ** 6, True
        if what in typed:
            r.struct, r.ctype, r.members, r.off0 = typed[what], None, None, 0
            r.stride = stride or r.struct.n64_size
            r.size = r.stride
        else:
            r.struct, r.ctype, r.members, r.off0 = None, what, None, 0
            r.stride = stride or SIZE.get(what, 4)
            r.size = SIZE.get(what, 4)
        M.live_roots.append(r)
    M.live_roots.sort(key=lambda r: (r.base, r.name))
    for r in M.live_roots:
        if r.struct is not None and not r.array and not getattr(r, 'raw', False):
            r.size = r.struct.n64_size        # a single record: the struct's N64 size (after the spec's member edits)
    for r in M.live_roots:
        if getattr(r, 'raw', False):
            continue
        at = root_attrs(r)[0]
        if 'count' in at:
            r.count = int(at['count'], 0)
            r.array = r.count > 1 or r.array
        if 'base' in at:
            r.base = int(at['base'], 0)
        if 'struct' in at:
            # the root is an array of a record type (`struct=NAME`, stride its N64 size unless stride= says)
            r.struct, r.ctype, r.members = typed[at['struct']], None, None
            r.stride = int(at['stride'], 0) if 'stride' in at else r.struct.n64_size
            r.size = r.stride
        elif 'stride' in at:
            r.stride = int(at['stride'], 0)
        if at.get('kind') in SIZE and r.struct is not None and 'struct' not in at:
            # a struct root that is a plain array of K now (`kind=K`, count=N)
            r.struct, r.members, r.off0 = None, None, 0
            r.stride = SIZE[at['kind']]
            r.size = SIZE[at['kind']]
        if 'kind' in at:
            r.ctype = at['kind']
        if 'fn' in at:
            r.ctype = 'fn'
        if 'ptr' in at:
            r.ctype = 'ptr'
            resolve_ptr(r, at['ptr'], typed)


def recut_raws(M):
    """after the spec's root edits (rootattr count / drop, addmember): the untyped runs lose the bytes a root now holds and the bytes of the spec's
    `rawdrop LO HI` lines (runs a lane removed: no native code reads them)"""
    cut = bytearray(0x800000)
    for r in M.live_roots:
        if getattr(r, 'raw', False):
            continue
        if r.struct is None:
            base, es, w = root_elems(r)
            for k in range(r.count):
                a = (base + k * es) & 0x7FFFFF
                cut[a:a + w] = b'\x01' * w
        else:
            for e in range(r.count if r.array else 1):
                eb = r.base + e * (r.stride if r.array else 0)
                for m in r.struct.members:
                    for a, b in member_intervals(m):
                        pa = (eb + a) & 0x7FFFFF
                        cut[pa:pa + (b - a)] = b'\x01' * (b - a)
    for lo, hi in RAW_DROP:
        cut[lo & 0x7FFFFF:hi & 0x7FFFFF] = b'\x01' * (hi - lo)
    mask = bytearray(0x800000)
    tmpl = None
    for r in M.live_roots:
        if getattr(r, 'raw', False):
            tmpl = r
            lo = r.base & 0x7FFFFF
            mask[lo:lo + r.count] = b'\x01' * r.count
    mask = bytearray(x & (1 - y) for x, y in zip(mask, cut))
    for lo, hi in RAW_ADD:
        mask[lo & 0x7FFFFF:hi & 0x7FFFFF] = b'\x01' * (hi - lo)
    out = [r for r in M.live_roots if not getattr(r, 'raw', False)]
    for mt in re.finditer(rb'\x01+', bytes(mask)):
        a, b = mt.span()
        x = Root('raw_%08X' % (0x80000000 + a))
        x.__dict__.update({k: v for k, v in tmpl.__dict__.items() if k not in ('name', 'cname', 'cname_want')})
        x.base, x.count = 0x80000000 + a, b - a
        x.name = x.cname = x.cname_want = 'raw_%08X' % x.base
        out.append(x)
    M.live_roots = sorted(out, key=lambda r: (r.base, r.name))
    raws = [r for r in M.live_roots if getattr(r, 'raw', False)]
    M.report['raw_runs'] = (len(raws), sum(r.count for r in raws))


def late_last(M):
    """spec structs of `| late` after every other struct (struct ids, tables), in spec order"""
    M.structs = [st for st in M.structs if not st.late] + [st for st in M.structs if st.late]
    for i, st in enumerate(M.structs):
        st.sid = i


def apply_member_attrs(M):
    by = {st.name: st for st in M.structs}
    for sa in STRUCT_ATTRS:
        st = by.get(sa.name)
        if st is None:
            raise SystemExit('heap_types.spec: structattr %s: no such struct' % sa.name)
        st.cbody, st.casserts, st.casserts_more = sa.cbody, sa.casserts, sa.casserts_more
        st.alias, st.alias_cc, st.native_fixed, st.span = sa.alias, sa.alias_cc, sa.native_fixed, sa.span
        if sa.native_extra:
            st.native_extra = sa.native_extra
            for m in st.native_extra:
                if isinstance(m.target, str):
                    resolve_ptr(m, m.target, by)
        layout_struct(st, M.names)
    typed = {x.name: x for x in M.structs}
    for op, sn, arg in MEMBER_EDITS:
        st = by.get(sn)
        if st is None:
            raise SystemExit('heap_types.spec: %smember %s: no such struct' % (op, sn))
        if op == 'del':
            if not any(m.name == arg for m in st.members):
                raise SystemExit('heap_types.spec: delmember %s %s: no such member' % (sn, arg))
            st.members = [m for m in st.members if m.name != arg]
        else:
            m = spec_member(*arg)
            if m.ctype == 'ptr' and isinstance(m.target, str):
                resolve_ptr(m, m.target, typed)
            if m.ctype == 'nested':
                m.innerst = typed[m.inner]
            (st.native_extra if m.ctype == 'native' else st.members).append(m)
        layout_struct(st, M.names)
    for sn, mn, at, cc in MEMBER_ATTRS:
        st = by.get(sn)
        m = next((x for x in (st.members + st.native_extra if st else []) if x.name == mn), None)
        if m is None:
            raise SystemExit('heap_types.spec: memberattr %s %s: no such member' % (sn, mn))
        member_attrs(m, at, cc)
        # retypes of a generated member (the bytes and the rows stay): fn=FNTYPE (a function pointer), ptr=TARGET (a pointer: struct, scalar,
        # const:X, c:TYPE), kind=K (another scalar kind of the same width), name=NEW (a member name the naming tables do not give)
        if 'fn' in at:
            m.ctype, m.fnty = 'fn', at['fn']
            if at['fn'] not in FN_TYPES:
                raise SystemExit('heap_types.spec: memberattr %s %s: no fntype %s' % (sn, mn, at['fn']))
        if 'ptr' in at:
            m.ctype, m.alts = 'ptr', []
            resolve_ptr(m, at['ptr'], {x.name: x for x in M.structs})
        if 'kind' in at:
            m.ctype = at['kind']
        if 'name' in at:
            m.name = at['name']
        if 'count' in at:
            m.count = int(at['count'], 0)
            st.n64_size = max(st.n64_size, max(member_intervals(m))[1])
        layout_struct(st, M.names)


def write_if_changed(path, text, check):
    old = open(path).read() if os.path.exists(path) else None
    if check:
        if old != text:
            print('gen_native: %s is out of date' % os.path.relpath(path, ROOT))
            return False
        return True
    if old != text:
        os.makedirs(os.path.dirname(path), exist_ok=True)
        open(path, 'w').write(text)
    return True


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--check', action='store_true')
    ap.add_argument('--out', metavar='DIR', help='write the outputs under DIR (the same relative paths) instead of the tree; nothing is committed there')
    args = ap.parse_args()
    M = build_model()
    finalize(M)
    resolve_ownership(M)
    if os.environ.get('GEN_SPEC_LOST'):
        for n, b, why in SPEC_LOST: print('SPEC_LOST %s 0x%08X %s' % (n, b, why))
    add_placeholders(M)
    for lp in LATE_PTRF:
        if not lp[3]:
            raise SystemExit('heap_types.spec: ptrfield %s +%d: no struct of that name with a 4-byte member there' % (lp[0], lp[1]))
    M.kind = coverage(M)
    apply_fnalts(M)
    finalize_names(M)
    apply_names(M)
    prune_placeholders(M)
    late_last(M)
    apply_member_attrs(M)
    apply_root_attrs(M)
    recut_raws(M)
    ok = True
    for path, text in ((OUT_H, emit_header(M)), (OUT_C, emit_layout_c(M)), (OUT_T, emit_tsv(M)), (OUT_R, emit_raw(M)), (OUT_M, emit_report(M)), (OUT_CB, emit_callbacks_c()), (OUT_CBH, emit_callbacks_c(True)), (APPLIED, emit_applied(M))):
        if args.out:
            path = os.path.join(args.out, os.path.relpath(path, ROOT))
        ok = write_if_changed(path, text, args.check) and ok
    print('gen_native: %d roots, %d structs, %d members' % (len(M.live_roots), len(M.structs), sum(len(s.members) for s in M.structs)))
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())


