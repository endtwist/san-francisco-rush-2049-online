"""tools/parity/report.py DIR -- DIR/report.md from DIR/geom.json and DIR/frames.json (tools/parity/run.sh); exits 1 when a check failed."""
import json
import os
import sys

d = sys.argv[1]
L = []
ok = True
g = json.load(open(os.path.join(d, 'geom.json'))) if os.path.exists(os.path.join(d, 'geom.json')) else None
fr = json.load(open(os.path.join(d, 'frames.json'))) if os.path.exists(os.path.join(d, 'frames.json')) else None
verdict = []
if g:
    verdict += [(c['check'], c['pass']) for c in g['checks']]
if fr:
    verdict += [(k, v['pass']) for k, v in fr['checks'].items()]
ok = bool(verdict) and all(v for _, v in verdict)
L.append(f"# Track parity: {'PASS' if ok else 'FAIL'}\n")
L.append('| check | result |\n|---|---|')
for k, v in verdict:
    L.append(f"| {k} | {'pass' if v else '**FAIL**'} |")
L.append('')
if g:
    L.append(f"## A. Geometry against the game's track data\n")
    L.append(f"Export `{g['export']}`; road `{os.path.basename(g['road'])}`; {g['stations']} stations over {g['stretch_m']} m of the stretch; "
             f"{g['drivable_samples']} drivable samples. Positions: glTF metres (Blender beside).\n")
    for c in g['checks']:
        L.append(f"### {c['check']}: {'pass' if c['pass'] else 'FAIL'}\n")
        L.append(f"![{c['check']}]({c['image']})\n")
        if c['check'] == '1 surface':
            L.append(f"{c['fail']} of {c['samples']} samples ({c['fail_fraction']:.1%}) past the tolerance: {c['past_dh']} on height, {c['past_normal']} on the "
                     f"normal, {c['holes']} with no rebuilt ground; {c['past_hard']} past the hard limit. |dh| cm: {c['abs_dh_cm']}; normal deg: {c['normal_deg']}.\n")
            L.append('By the rebuilt material under the sample:\n\n| material | samples | median dh cm | p95 abs dh cm | failing |\n|---|---|---|---|---|')
            for m, v in sorted(c['by_material'].items(), key=lambda kv: -kv[1]['fail']):
                L.append(f"| {m} | {v['samples']} | {v['median_dh_cm']} | {v['p95_abs_dh_cm']} | {v['fail']} |")
            L.append('\nWorst spots (ring numbers on the map):\n\n| # | where | s m | lateral m | dh cm | normal deg | rebuilt | samples |\n|---|---|---|---|---|---|---|---|')
            for k, w in enumerate(c['worst']):
                L.append(f"| {k} | {w['where']} | {w['s_m']} | {w['lateral_m']} | {w['dh_cm']} | {w['normal_deg']} | {w['rebuilt']} | {w['samples_near']} |")
        elif c['check'] == '2 edges':
            L.append(f"{c['fail']} of {c['station_sides']} station sides fail. Kerb offset (rebuilt - game): {c['kerb_offset']}; wall offset: {c['wall_offset']}.\n")
            L.append('| side | s m | stations | first finding | at |\n|---|---|---|---|---|')
            for r in c['runs']:
                L.append(f"| {r['side']} | {r['s0']}..{r['s1']} | {r['n']} | {r['example']} | {r['at']} |")
        elif c['check'] == '3 keep-out':
            if c.get('exempt_n64_matched'):
                L.append(f"Exempt (the N64 object of that place, judged by footprint in check 4): {', '.join(c['exempt_n64_matched'])}.\n")
            L.append(f"{c['objects']} rebuilt objects stand in the game's open space ({c['objects_outside_stretch']} of them off the stretch, on the rest "
                     f"of the course): {c['car_points']} surface points in the car volume, {c['eye_points']} at the chase camera's eye "
                     f"(envelope {c['envelope_points']} eye points).\n")
            L.append('| # | object | where | size m | car pts | eye pts | stretch |\n|---|---|---|---|---|---|---|')
            for k, o in enumerate(c['list'][:60]):
                L.append(f"| {k} | {o['object']} | {o['where']} | {o['size_m']} | {o['car_points']} | {o['eye_points']} | {'yes' if o['stretch'] else 'no'} |")
            if len(c['list']) > 60:
                L.append(f"\n... and {len(c['list']) - 60} more (geom.json).")
        elif c['check'] == '4 landmarks':
            L.append(f"Trees N64 {c['trees_n64']} / rebuilt {c['trees_rebuilt']}: {len(c['trees_unmatched'])} N64 trees with no rebuilt tree within "
                     f"tolerance, {len(c['trees_extra'])} rebuilt trees with no N64 tree. Lamps N64 {c['lamps_n64']} / rebuilt {c['lamps_rebuilt']}: "
                     f"{len(c['lamps_unmatched'])} unmatched, {len(c['lamps_extra'])} extra. Views the N64 street leaves open closed by rebuilt solids: "
                     f"{c['occlusion']['closed_by_rebuild']} of {c['occlusion']['open_rays']} rays ({c['occlusion']['fraction']:.1%}). "
                     f"N64 triangles left drawn in the rebuilt street: {c['n64_still_drawn']['count']}.\n")
            L.append(f"Gate: {c.get('strict_runs', 0)} building-line runs where the game has a wall, {len(c.get('matched_footprint_off', []))} matched "
                     f"objects off their N64 base, {c['n64_still_drawn']['count']} N64 triangles left drawn. Advisory (not a gate): `{json.dumps(c.get('advisory', {}))}`.\n")
            L.append('Building line / height runs (gate: where the game has a wall; the rest advisory):\n\n| # | gate | side | s m | stations | finding | at |\n|---|---|---|---|---|---|---|')
            for k, r in enumerate(c['line_height_runs']):
                L.append(f"| {k} | {'**gate**' if r.get('strict') else 'advisory'} | {r['side']} | {r['s0']}..{r['s1']} | {r['n']} | {r['example']} | {r['at']} |")
            if c.get('silhouettes'):
                L.append(f"\nSilhouettes from the game's cameras, advisory (N64 blue, rebuild orange, both white): {c['silhouettes_failing']} of {len(c['silhouettes'])} past the likeness score.\n")
                L.append(f"![silhouettes]({c['silhouette_image']})\n")
                L.append('| camera | look frame | eye | IoU | skyline median px | skyline run px | finding |\n|---|---|---|---|---|---|---|')
                for r in c['silhouettes']:
                    L.append(f"| {r['camera']} | {int(r['look_frame'])} | {r['eye']} | {r['iou']} | {r['skyline_median_px']} | {r['skyline_run_px']} | {'; '.join(r['fail']) or 'ok'} |")
            if c['occlusion']['spots']:
                L.append('\nWhere rebuilt solids close an open view (most rays first):\n')
                for s in c['occlusion']['spots'][:10]:
                    L.append(f"- {s['at']}: {s['rays']} rays")
            if c.get('matched_footprint_off'):
                L.append(f"\nObjects the scene matched to an N64 object (n64_match, {c['matched_objects']}) whose base is off it:\n")
                for x in c['matched_footprint_off']:
                    L.append(f"- {x['object']} ({x['n64']}): {x.get('off_m')} m off; rebuilt {x.get('rebuilt_base', '-')}, N64 {x.get('n64_base', '-')}")
            for key in ('trees_unmatched', 'trees_extra', 'lamps_unmatched', 'lamps_extra'):
                if c[key]:
                    L.append(f"\n{key.replace('_', ' ')}: " + '; '.join((x.get('n64') or x.get('rebuilt')) + f" ({x.get('nearest_m', x.get('nearest_n64_m'))} m)" for x in c[key][:12]))
        L.append('')
if fr:
    L.append(f"## B. In game: the recorded drive, reference against {'render2' if fr['kind'] == 'r2' else 'a second reference run'}\n")
    L.append(f"Advisory (likeness, not a gate): {fr.get('advisory')}.\n")
    L.append(f"{fr['frames']} sampled frames ({fr.get('airborne_frames', 0)} with the player's car more than 1 m over the game's ground: jumps), "
             f"{fr['failing_frames']} with a failing check; by check: {fr['by_check']}.\n")
    if fr['visibility']:
        L.append('Visibility over the whole run (render2 counts):\n')
        for v in fr['visibility']:
            L.append(f'- {v}')
        L.append('')
    if fr.get('stats'):
        L.append(f"render2 stats: `{json.dumps(fr['stats'])}`\n")
    cars = [c for r in fr['rows'] for c in r['cars']]
    if cars:
        import statistics as st
        lifts = [abs(c['lift_cm']) for c in cars]
        gaps = [abs(c['gap_cm']) for c in cars if 'gap_cm' in c]
        L.append(f"Cars measured: {len(cars)}; |lift| cm median {st.median(lifts):.1f}, max {max(lifts):.1f}" +
                 (f"; |gap| cm median {st.median(gaps):.1f}, max {max(gaps):.1f}" if gaps else '') + '.\n')
    L.append('Contact sheets (reference left, test right, failing frames boxed red):\n')
    for s in fr['sheets']:
        L.append(f'![{s}]({s})')
    L.append('\nFailing frames:\n\n| field | stretch | failing checks |\n|---|---|---|')
    for r in fr['rows']:
        if r['fail']:
            L.append(f"| {r['field']} | {r['stretch']} | {'; '.join(r['fail'])[:400]} |")
open(os.path.join(d, 'report.md'), 'w').write('\n'.join(L) + '\n')
sys.exit(0 if ok else 1)
