#!/bin/bash
export REBUILD_ROOT=$HOME/Source/rush-2049-online-lanes/rebuild REBUILD_PYTHON=$HOME/Source/rush-2049-online-lanes/rebuild/tools/venv/bin/python
# of_run.sh CODE_DIR OUT STAGES... [-- extra args]   (stages: base remaster render clay day closeups tags)
R=~/Source/rush-2049-online-lanes/rebuild
CODE=$1; OUT=$2; shift 2
B=/Applications/Blender.app/Contents/MacOS/Blender
EXTRA=""
STAGES=""
while [ $# -gt 0 ]; do [ "$1" = "--" ] && { shift; EXTRA="$*"; break; }; STAGES="$STAGES $1"; shift; done
cd $CODE
for st in $STAGES; do
  case $st in
    day) args="render $OUT --daylight --samples ${DAYSAMPLES:-128}";;
    render) args="render $OUT --samples ${SAMPLES:-256}";;
    tags) nice -n 19 $B --background --disable-autoexec $OUT/remaster.blend --python tools/rebuild/oneframe_tags.py -- $OUT/tags.tsv > $R/logs/of_tags.log 2>&1; grep -E "^TAGS|^NOT_REPLACED" $R/logs/of_tags.log; continue;;
    *) args="$st $OUT";;
  esac
  nice -n ${NICE:-19} $B --background --disable-autoexec --threads ${THREADS:-4} --python-exit-code 1 --python tools/rebuild/oneframe.py -- $args $EXTRA > $R/logs/of_$st.log 2>&1
  rc=$?
  if [ $rc -ne 0 ] && [ $rc -ne 144 ]; then echo "STAGE_FAIL $st rc=$rc"; exit 1; fi
  grep -qE "Traceback|Error: script failed" $R/logs/of_$st.log && { echo "STAGE_FAIL $st (traceback)"; exit 1; }
  echo "STAGE_OK $st"
done
echo RUN_DONE
