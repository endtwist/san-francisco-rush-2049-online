#!/bin/bash
# build.sh OUTDIR [what...]: the netstart worktree's web build (default app + page), copied to OUTDIR (served by web/serve.py --dir)
set -e
cd ~/Source/rush-2049-online-lanes/netstart/wt
export EMSDK=~/Source/rush-2049-online-lanes/rebuild/tools/emsdk JOBS=2 GC_BUILD_DIR=~/Source/rush-2049-online-lanes/netstart/webgc
out="$1"; shift
what="${*:-app page}"
for w in $what; do nice web/build.sh $w; done
if [ -n "$out" ]; then rm -rf "$out"; cp -a web/build "$out"; echo "copied to $out"; fi
