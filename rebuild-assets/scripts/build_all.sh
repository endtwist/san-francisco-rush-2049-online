#!/bin/bash
set -e
cd ~/Source/rush-2049-online-lanes/rebuild/wt
export EMSDK=~/Source/rush-2049-online-lanes/rebuild/tools/emsdk JOBS=12
render2/web/build.sh
web/build.sh app
PY=~/Source/rush-2049-online-lanes/rebuild/tools/venv/bin/python render2/web/stage.sh
echo BUILD_ALL_OK
