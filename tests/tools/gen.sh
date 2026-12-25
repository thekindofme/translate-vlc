#!/bin/bash
# gen.sh MEDIA...: run the engine on test movies from a clean cache, one after the other
cd "$(dirname "$0")/../.."; export TRANSLATE_VLC_MODELS=$PWD/models TRANSLATE_VLC_GPU_CACHE=$PWD/build/gpu TRANSLATE_VLC_RUNTIME=$PWD/build/runtime
for m in "$@"; do n=$(basename $m .mkv); export TRANSLATE_VLC_CACHE=$PWD/build/cache-$n; rm -rf $TRANSLATE_VLC_CACHE; timeout -s INT 50 build/translate-vlc generate $m -o build/$n > build/$n.log 2>&1; grep -E "done in|failed|error|status" build/$n.log | sed "s/^/$n: /"; done
