#!/bin/bash
# first.sh MOVIE [client args]: cold start of the engine, time until the first subtitles
cd "$(dirname "$0")/../.."; mkdir -p build/s
export TRANSLATE_VLC_MODELS=$PWD/models TRANSLATE_VLC_GPU_CACHE=$PWD/build/gpu TRANSLATE_VLC_RUNTIME=$PWD/build/runtime TRANSLATE_VLC_CACHE=$PWD/build/cache-f$$ TRANSLATE_VLC_DEBUG=1
K=build/s/$$.sock; build/translate-vlc serve $K > build/first-$$.log 2>&1 & P=$!; sleep .5
m=$1; shift; python3 tests/tools/client.py $K $m --done "$@"; kill $P
for i in $(seq 50); do kill -0 $P 2>/dev/null || break; sleep .1; done
if kill -0 $P 2>/dev/null; then echo STUCK; gdb -p $P -batch -ex "set debuginfod enabled off" -ex "thread apply all bt 25" > build/stuck.txt 2>&1; kill -9 $P; fi
cat build/first-$$.log; rm -rf $TRANSLATE_VLC_CACHE $K
