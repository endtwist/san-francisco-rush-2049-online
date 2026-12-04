#!/bin/bash
cd ~/Source/rush-2049-online-lanes/rebuild/wt
export EMSDK=~/Source/rush-2049-online-lanes/rebuild/tools/emsdk JOBS=12
web/build.sh app
echo "WEBBUILD_EXIT $?"
