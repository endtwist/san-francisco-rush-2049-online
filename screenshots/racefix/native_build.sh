#!/bin/bash
# native_build.sh: the Mac game library of the racefix tree and tools/rollback (rollback_test, net_game) into racefix/rbbin
set -e
cd ~/Source/rush-2049-online-lanes/racefix/wt
export JOBS=2 GC_BUILD_DIR=~/Source/rush-2049-online-lanes/racefix/appgc
nice Rush2049-Mac/scripts/build_gamecore.sh
ROLLBACK_OUT=~/Source/rush-2049-online-lanes/racefix/rbbin nice tools/rollback/build.sh tools/rollback/rollback_test.c tools/rollback/net_game.c
