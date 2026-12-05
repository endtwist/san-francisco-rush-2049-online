"""tools/rebuild/regress_check.py -- (phase 1h) the no-regression check: every structure, crop key and context frame graded in a
phase's self-audit against its grade in the previous phase's. Fails (exit 1) if any is worse.

  python3 tools/rebuild/regress_check.py NEW_AUDIT PREV_AUDIT [--out report.tsv]

NEW_AUDIT / PREV_AUDIT: an audit markdown file or a folder of them (phase1g/review/audit/scorecard_*.md; the 1f audit's AUDIT.md).

A target's grade is the worst severity of the defect rows that name it (A worst, then B, then C, then none):
  structures  every B### in a row (ranges B042-B047 / B042–B047 expanded)
  keys        the row's key column (16 or 4 hex digits; a structure row's key counts for the key's crop too only when the row's
              image is the crop sheet: crops/<key>)
  frames      drive_f1150 / drive_f1381 / drive_f1600 / v2_plus_f1429 / fence_* named in the row's image column
A row's severity: its section (### Severity A/B/C) or its own first column (A/B/C). The per-structure scorecards' F counts are
reported beside the grade: more F than before is worse as well.
Targets graded in the new audit and not in the previous one are new (reported, not failures: nothing to compare with). A target the
previous audit graded and the new one does not name passes (it improved to no defect).
"""
import glob
import os
import re
import sys

SEV = {'A': 3, 'B': 2, 'C': 1, '-': 0}
NAME = {3: 'A', 2: 'B', 1: 'C', 0: '-'}
FRAMES = ('drive_f1150', 'drive_f1381', 'drive_f1600', 'v2_plus_f1429', 'v2_vs_v2plus_f1429', 'fence_close', 'fence_low', 'fence_f1429')


def files(p):
    if os.path.isdir(p):
        return sorted(glob.glob(os.path.join(p, '*.md')))
    return [p]


def _ids(cell):
    out = set()
    cell = cell.replace('–', '-').replace('—', '-')
    for a, b in re.findall(r'B(\d{3})\s*-\s*B?(\d{3})', cell):
        for i in range(int(a), int(b) + 1):
            out.add('B%03d' % i)
    for a in re.findall(r'\bB(\d{3})\b', cell):
        out.add('B' + a)
    return out


def _keys(cell):
    return {k[:4].lower() for k in re.findall(r'\b([0-9a-fA-F]{16}|[0-9a-f]{4})\b', cell) if not re.fullmatch(r'\d{4}', k) or k == '0000'}


def parse(paths):
    """{target: worst severity}, {structure: F count}"""
    grade, fcount = {}, {}

    def put(t, s):
        grade[t] = max(grade.get(t, 0), s)
    for p in paths:
        sec = None
        hdr = None
        for line in open(p, encoding='utf-8'):
            m = re.match(r'#+\s*Severity\s+([ABC])', line)
            if m:
                sec = SEV[m.group(1)]
                hdr = None
                continue
            if line.startswith('#'):
                sec = None
                hdr = None
                continue
            if not line.startswith('|'):
                continue
            cells = [c.strip() for c in line.strip().strip('|').split('|')]
            if all(re.fullmatch(r':?-+:?', c) for c in cells if c):
                continue
            low = [c.lower() for c in cells]
            if 'structure' in low or 'key' in low:
                hdr = low
                continue
            if hdr is None:
                continue
            row = dict(zip(hdr, cells))
            # (the per-structure / per-key scorecards: criteria columns of P/m/F)
            if 'faith' in hdr:
                tgt = row.get('structure') or row.get('key') or ''
                nf = sum(1 for c in cells if c == 'F')
                for t in (_ids(tgt) or ({tgt[:4].lower()} if re.fullmatch(r'[0-9a-f]{4}.*', tgt) else set())):
                    fcount[t] = max(fcount.get(t, 0), nf)
                continue
            s = sec
            first = cells[0]
            if first in ('A', 'B', 'C'):
                s = SEV[first]
            if not s:
                continue
            struct = row.get('structure', '')
            img = row.get('image + px', row.get('image', ''))
            ids = _ids(struct)
            for t in ids:
                put(t, s)
            keys = _keys(row.get('key', ''))
            if not ids or 'crops/' in img:
                for k in keys:
                    put('key:' + k, s)
            for k in re.findall(r'crops/([0-9a-f]{4})', img):
                put('key:' + k, s)
            for f in FRAMES:
                if f in img:
                    put('frame:' + f, s)
    return grade, fcount


def main(argv):
    out = None
    if '--out' in argv:
        i = argv.index('--out')
        out = argv[i + 1]
        argv = argv[:i] + argv[i + 2:]
    new, prev = argv[0], argv[1]
    gn, fn = parse(files(new))
    gp, fp = parse(files(prev))
    rows, worse = [], []
    for t in sorted(set(gn) | set(gp)):
        a, b = gn.get(t, 0), gp.get(t, 0)
        st = 'worse' if a > b and t in gp else ('new' if t not in gp and a else ('better' if a < b else 'same'))
        if a > b and t not in gp:
            # (not named in the previous audit: it had no defect there, or it had no sheet -- a structure sheet the previous phase
            # did not make is "new"; a crop or structure it graded clean and now has a defect is worse)
            st = 'worse' if t.startswith(('key:', 'frame:')) or t in fp else 'new'
        # (the scorecard's fail count: more criteria failed than before is worse too, whatever the defect rows say -- a range row
        # in the previous audit (B022-B030) can give a structure a grade its own sheet did not earn)
        if st != 'worse' and t in fn and t in fp and fn[t] > fp[t]:
            st = 'worse'
        if st == 'worse':
            worse.append(t)
        rows.append((t, NAME[b], NAME[a], st, fp.get(t, ''), fn.get(t, '')))
    if out:
        with open(out, 'w') as f:
            f.write('target\tprev\tnew\tstatus\tprev_F\tnew_F\n')
            for r in rows:
                f.write('\t'.join(str(x) for x in r) + '\n')
    for r in rows:
        if r[3] == 'worse':
            print('REGRESSION', *r)
    print('REGRESS_CHECK targets %d worse %d better %d new %d' % (len(rows), len(worse), sum(r[3] == 'better' for r in rows),
                                                                   sum(r[3] == 'new' for r in rows)))
    return 1 if worse else 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
