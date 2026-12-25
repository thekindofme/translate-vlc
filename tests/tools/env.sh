# shellcheck shell=bash
# source this: run the engine from the source folder
R=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd); mkdir -p $R/build/gpu
export TRANSLATE_VLC_MODELS=$R/models TRANSLATE_VLC_RUNTIME=$R/build/runtime TRANSLATE_VLC_CACHE=$R/build/cache-dev TRANSLATE_VLC_GPU_CACHE=$R/build/gpu TRANSLATE_VLC_DEBUG=1
