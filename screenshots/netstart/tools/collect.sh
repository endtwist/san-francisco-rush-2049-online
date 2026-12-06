#!/bin/bash
# collect.sh: the lane's evidence into the worktree (screenshots/netstart): runs (out, load, trace tables, report, page logs, page traces
# gzipped), the start clips, the Chromium trace summaries, the tables, the logs and the scripts. The raw Chromium traces (200-300 MB each) stay
# in netstart/runs.
cd ~/Source/rush-2049-online-lanes/netstart
E=wt/screenshots/netstart; mkdir -p $E/runs $E/clips $E/chrome $E/logs $E/tools
for r in b0_nyc p0_nyc r2_b r2_a r3_b r3_a r4_b r4_a r5_b r5_a t1_b t1_a clip_b clip_a gate_race gate_battle gate_stunt gate_race_nyc; do
  mkdir -p $E/runs/$r
  for f in runs/$r.out runs/$r.load runs/$r.trace.md; do [ -f $f ] && cp $f $E/runs/; done
  for f in report.json page0.log page1.log; do [ -f runs/$r/$f ] && cp runs/$r/$f $E/runs/$r/; done
  for f in runs/$r/page*_trace.json; do [ -f "$f" ] && gzip -c "$f" > $E/runs/$r/$(basename $f).gz; done
done
for r in clip_b clip_a; do mkdir -p $E/clips/$r; cp evidence/$r/*.mp4 evidence/$r/*sheet.png $E/clips/$r/; cp evidence/$r/page1_first2s_*.png $E/clips/$r/; done
cp evidence/chrome/*.txt $E/chrome/
cp agg_r2-5.md tables_r2-5.md conditions.txt $E/
for f in unit_online unit_webonline gates pair_r2 pair_r345 det; do [ -f logs/$f.log ] && cp logs/$f.log $E/logs/; done
[ -d native ] && mkdir -p $E/native && cp native/*.log $E/native/
cp run_e2e.sh pair.sh gates.sh det.sh clip.sh build.sh collect.sh $E/tools/; cp tools/*.mjs $E/tools/
du -sh $E
