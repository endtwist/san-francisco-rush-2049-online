#!/bin/bash
# clip.sh RUN PAGE [LEAD_S] [LEN_S]: the race start of page PAGE of runs/RUN as evidence/RUN/page<P>_start.mp4 (video + the page's sound,
# lined up by report.recordings) and full-size PNG frames every 0.25 s (page<P>_start_<k>.png), from LEAD_S (default 2) before the page's
# "every page is racing" line for LEN_S (default 8) seconds
set -e
R=~/Source/rush-2049-online-lanes/netstart
run=$1; p=$2; lead=${3:-2}; len=${4:-8}
d=$R/runs/$run; o=$R/evidence/$run; mkdir -p $o
v=$(ls $d/video_page$p/*.webm)
read voff aoff < <(python3 -c "
import json;r=json.load(open('$d/report.json'))['recordings'][$p];print(0, (r['audio'][0]['startedAt']-r['videoStartedAt'])/1000 if r.get('audio') else -1)")
t=$(grep -m1 'every page is racing' $R/runs/$run.out | sed -E 's/^\[e2e ([0-9.]+) s\].*/\1/')
ss=$(python3 -c "print(max(0, $t - $lead))")
if [ "$aoff" != "-1" ]; then
  ffmpeg -loglevel error -y -i $v -itsoffset $aoff -i $d/audio_page${p}_0.webm -map 0:v -map 1:a -ss $ss -t $len -c:v libx264 -preset veryfast -crf 18 -c:a aac $o/page${p}_start.mp4
else
  ffmpeg -loglevel error -y -i $v -ss $ss -t $len -c:v libx264 -preset veryfast -crf 18 $o/page${p}_start.mp4
fi
ffmpeg -loglevel error -y -i $o/page${p}_start.mp4 -vf fps=4 $o/page${p}_start_%02d.png
ffmpeg -loglevel error -y -i $o/page${p}_start.mp4 -vf fps=4,scale=240:-1,tile=9x4 $o/page${p}_start_sheet.png
echo "$o: from $ss s, $(ls $o/page${p}_start_*.png | wc -l) frames"
