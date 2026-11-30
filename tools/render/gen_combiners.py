#!/usr/bin/env python3
"""Generate one specialised Metal fragment function per colour-combiner key the
game uses -> Rush2049-Mac/Sources/RenderHLE/RHLECombinersGen.swift

  gen_combiners.py KEYS.tsv [KEYS.tsv ...] [-o OUT.swift]

KEYS.tsv come from `rdl_dump --census OUT.md DUMPS...` (OUT.md.keys.tsv):
  w0  w1  cycle  om_l(&~7)  kind  draws
A function key is (w0, w1, cycle) for the 1- and 2-cycle modes (copy and fill
modes share rhle_fs_copy / rhle_fs_fill). A pipeline key is (function, blend
kind); the blend kind is derived from the render mode exactly as
RHLERenderer.blendKind does. Every census pipeline is created at start-up.

The selector -> expression tables are the gbi.h G_CCMUX_* / G_ACMUX_* inputs,
evaluated exactly like the uber shader (RHLEShaders.uber): the generated
functions must render identically to it (game/render/test.sh checks).
"""
import os, sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..'))
OUT = os.path.join(ROOT, 'Rush2049-Mac', 'Sources', 'RenderHLE', 'RHLECombinersGen.swift')

COMMON = {0: 'cmb.rgb', 1: 't0.rgb', 2: 't1.rgb', 3: 'u.prim.rgb', 4: 'shade.rgb', 5: 'u.env.rgb'}


def cin(sel, slot):
    if sel in COMMON:
        return COMMON[sel]
    if slot == 0:
        return 'float3(1.0)' if sel == 6 else 'float3(0.0)'          # 7 noise -> 0 (as uber)
    if slot == 1:
        return 'float3(0.0)'                                          # CENTER / K4
    if slot == 2:
        return {6: 'float3(1.0)', 7: 'float3(cmb.a)', 8: 'float3(t0.a)', 9: 'float3(t1.a)', 10: 'float3(u.prim.a)',
                11: 'float3(shade.a)', 12: 'float3(u.env.a)', 13: 'float3(lodf)', 14: 'float3(u.misc.x)'}.get(sel, 'float3(0.0)')
    return 'float3(1.0)' if sel == 6 else 'float3(0.0)'


def ain(sel, slot):
    if slot == 2:
        return {0: 'lodf', 1: 't0.a', 2: 't1.a', 3: 'u.prim.a', 4: 'shade.a', 5: 'u.env.a', 6: 'u.misc.x'}.get(sel, '0.0')
    return {0: 'cmb.a', 1: 't0.a', 2: 't1.a', 3: 'u.prim.a', 4: 'shade.a', 5: 'u.env.a', 6: '1.0'}.get(sel, '0.0')


def fields(w0, w1):
    c0 = ((w0 >> 20) & 0xF, (w1 >> 28) & 0xF, (w0 >> 15) & 0x1F, (w1 >> 15) & 0x7)
    a0 = ((w0 >> 12) & 0x7, (w1 >> 12) & 0x7, (w0 >> 9) & 0x7, (w1 >> 9) & 0x7)
    c1 = ((w0 >> 5) & 0xF, (w1 >> 24) & 0xF, w0 & 0x1F, (w1 >> 6) & 0x7)
    a1 = ((w1 >> 21) & 0x7, (w1 >> 3) & 0x7, (w1 >> 18) & 0x7, w1 & 0x7)
    return c0, a0, c1, a1


def cycle_expr(c, a, cmbvar):
    rgb = '(%s - %s) * %s + %s' % (cin(c[0], 0), cin(c[1], 1), cin(c[2], 2), cin(c[3], 3))
    al = '(%s - %s) * %s + %s' % (ain(a[0], 0), ain(a[1], 1), ain(a[2], 2), ain(a[3], 3))
    return 'clamp(float4(%s, %s), 0.0, 1.0)' % (rgb, al)


def uses(expr, name):
    return name in expr


def gen_function(w0, w1, cyc):
    c0, a0, c1, a1 = fields(w0, w1)
    e0 = cycle_expr(c0, a0, 'cmb')
    body = ['        float4 cmb = float4(0.0);',
            '        cmb = %s;' % e0]
    exprs = e0
    if cyc == 1:
        e1 = cycle_expr(c1, a1, 'cmb')
        body.append('        cmb = %s;' % e1)
        exprs += e1
    need0 = 'true' if uses(exprs, 't0.') else 'false'
    need1 = 'true' if uses(exprs, 't1.') else 'false'
    name = 'rhle_fs_%06X_%08X_c%d' % (w0, w1, cyc)
    lines = ['    // %06X %08X cycle %d' % (w0, w1, cyc),
             '    fragment FOut %s(VOut in [[stage_in]], constant RHLEDrawU &u [[buffer(0)]], RHLE_TEX_PARAMS) {' % name,
             '        float4 t0, t1; float lodf;',
             '        rhle_texels(in.st, u, RHLE_TEX_PASS, t0, t1, lodf, %s, %s);' % (need0, need1),
             '        float4 shade = rhle_shade(in, u);'] + body + [
             '        return rhle_finish(rhle_reflect(cmb, in, u, envmap, envs), shade, in.pos.z, u);',
             '    }']
    return name, '\n'.join(lines)


def blend_kind(om_l, cyc):
    """Mirror of RHLERenderer.blendKind: 0 opaque, 1 alpha, 2 additive, 3 mulDst."""
    force_bl = om_l & 0x4000
    bl0 = ((om_l >> 30) & 3, (om_l >> 26) & 3, (om_l >> 22) & 3, (om_l >> 18) & 3)
    bl1 = ((om_l >> 28) & 3, (om_l >> 24) & 3, (om_l >> 20) & 3, (om_l >> 16) & 3)
    fb = bl1 if cyc == 1 else bl0
    if cyc <= 1 and (fb[2] == 1 or fb[0] == 1) and force_bl and fb[2] == 1:
        return {0: 1, 1: 2, 2: 2}.get(fb[3], 3)
    return 0


def main():
    args = sys.argv[1:]
    out = OUT
    if '-o' in args:
        i = args.index('-o'); out = args[i + 1]; del args[i:i + 2]
    keys = {}
    for path in args:
        for line in open(path):
            if line.startswith('#') or not line.strip():
                continue
            w0, w1, cyc, oml, kind, n = line.split()[:6]
            k = (int(w0, 16), int(w1, 16), int(cyc), int(oml, 16), int(kind))
            keys[k] = keys.get(k, 0) + int(n)
    funcs = {}
    pipes = {}
    for (w0, w1, cyc, oml, kind), n in keys.items():
        if cyc == 3:
            fn = 'rhle_fs_fill'
        elif cyc == 2:
            fn = 'rhle_fs_copy'
        else:
            fn, src = gen_function(w0, w1, cyc)
            funcs.setdefault((w0, w1, cyc), [fn, src, 0])[2] += n
        pk = (fn, blend_kind(oml, cyc))
        pipes[pk] = pipes.get(pk, 0) + n
    fkeys = sorted(funcs, key=lambda k: -funcs[k][2])
    total = sum(keys.values())
    o = ['// GENERATED by tools/render/gen_combiners.py from the render census (%d draws,' % total,
         '// %d combiner keys, %d pipelines). DO NOT EDIT; regenerate:' % (len(funcs), len(pipes)),
         '//   rdl_dump --census /tmp/c.md <dumps + pairs>; gen_combiners.py /tmp/c.md.keys.tsv',
         '// One specialised fragment function per (combiner w0, w1, cycle type); the',
         '// selector tables are the uber shader\'s (RHLEShaders.uber), so output is identical.',
         '',
         'enum RHLECombinersGen {',
         '    struct Key: Hashable { let w0: UInt32; let w1: UInt32; let cycle: UInt32 }',
         '    /// combiner key -> specialised fragment function',
         '    static let functions: [Key: String] = [']
    for k in fkeys:
        o.append('        Key(w0: 0x%06X, w1: 0x%08X, cycle: %d): "%s",   // %d draws' % (k[0], k[1], k[2], funcs[k][0], funcs[k][2]))
    o += ['    ]',
          '    /// census pipelines (function, blend kind: 0 opaque 1 alpha 2 additive 3 mulDst), created at start-up',
          '    static let pipelines: [(String, Int)] = [']
    for (fn, bk), n in sorted(pipes.items(), key=lambda t: -t[1]):
        o.append('        ("%s", %d),   // %d draws' % (fn, bk, n))
    o += ['    ]',
          '    static let source = """']
    for k in fkeys:
        o.append(funcs[k][1])
        o.append('')
    o += ['    """', '}', '']
    open(out, 'w').write('\n'.join(o))
    print('wrote %s: %d functions, %d pipelines, %d draws' % (out, len(funcs), len(pipes), total))


if __name__ == '__main__':
    main()
