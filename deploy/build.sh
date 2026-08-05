#!/bin/sh
# Cross-compiles anyka_rtsp_poc. Run deploy/fetch_libs.sh first at least once.
set -e

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
POC_ROOT="$(dirname "$SCRIPT_DIR")"
TUYA_ROOT="$(dirname "$POC_ROOT")"

: "${ANYKA_TOOLCHAIN_ROOT:=$TUYA_ROOT/new_squashfs/arm-anykav200-crosstool/arm-anykav200-crosstool}"
export ANYKA_TOOLCHAIN_ROOT
export LD_LIBRARY_PATH="$ANYKA_TOOLCHAIN_ROOT/usr/lib:$LD_LIBRARY_PATH"

cmake -S "$POC_ROOT" -B "$POC_ROOT/build" \
    -DCMAKE_TOOLCHAIN_FILE="$POC_ROOT/cmake/arm-anykav200-toolchain.cmake" \
    -DANYKA_TOOLCHAIN_ROOT="$ANYKA_TOOLCHAIN_ROOT" \
    -DANYKA_LIBS_DIR="$POC_ROOT/third_party/anyka_libs" \
    -DCMAKE_BUILD_TYPE=RelWithDebInfo

cmake --build "$POC_ROOT/build" -j"$(nproc)"

echo
echo "Built: $POC_ROOT/build/anyka_rtsp_poc"
file "$POC_ROOT/build/anyka_rtsp_poc" 2>/dev/null || true
