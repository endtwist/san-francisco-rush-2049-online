#!/bin/bash
set -e
R=~/Source/rush-2049-online-lanes/rebuild
cd $R/tools
python3 -m venv venv && ./venv/bin/pip -q install numpy pillow scipy
echo VENV_OK
[ -d emsdk ] || git clone -q https://github.com/emscripten-core/emsdk.git emsdk
cd emsdk && nice -n 19 ./emsdk install 7.0.0 && ./emsdk activate 7.0.0
echo EMSDK_OK
