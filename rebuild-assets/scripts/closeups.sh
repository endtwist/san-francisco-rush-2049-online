#!/bin/bash
export REBUILD_ROOT=$HOME/Source/rush-2049-online-lanes/rebuild REBUILD_PYTHON=$HOME/Source/rush-2049-online-lanes/rebuild/tools/venv/bin/python
R=~/Source/rush-2049-online-lanes/rebuild
OUT=$1; shift
P=n64_68a115d02371b4ec_004,n64_b171acf1d4ecd7ed_000,n64_b171acf1d4ecd7ed_002,n64_ca5a7d5f82036f7f_000,n64_24bf94243e9083f5_000,n64_24bf94243e9083f5_003,n64_50c6bc2ae14c4b7e_001,n64_1699839b604819b7_000,n64_7e8693591d8c0e69_002,n64_8b8345bfae5d6daa_006,n64_c8a00e26dcd6c4ae_000,n64_b1989bd7fa0a3478_000,n64_68a115d02371b4ec_007,n64_ce0daf2ec2ad2ba1_000
B=/Applications/Blender.app/Contents/MacOS/Blender
cd $R/wt
for mode in "--blend base" "" "--daylight"; do
  nice -n ${NICE:-19} $B --background --disable-autoexec --threads ${THREADS:-4} --python-exit-code 1 --python tools/rebuild/oneframe.py -- closeups $OUT --pieces $P $mode "$@" > $R/logs/of_closeups.log 2>&1
  grep -q "Traceback" $R/logs/of_closeups.log && { echo "CLOSEUP_FAIL $mode"; grep -A8 Traceback $R/logs/of_closeups.log; exit 1; }
  echo "CLOSEUP_OK $mode $(grep -c '^CLOSEUP ' $R/logs/of_closeups.log)"
done
