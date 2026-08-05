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

BIN="$POC_ROOT/build/anyka_rtsp_poc"

# The binary is linked against the cross-toolchain's libpthread.so.0/
# librt.so.0/libdl.so.0/libm.so.0 (needed for the build to resolve
# pthread_create & co.), but those come from the toolchain's uClibc
# 0.9.33.2, not the camera's actual uClibc 1.0.28 - confirmed
# incompatible on real hardware ("symbol '__libc_fork': can't resolve
# symbol", since 1.0.28's libc only exports plain fork(), no
# __libc_fork). The camera's libc.so.0 already exports pthread_create/
# sem_init/clock_gettime/dlopen/sin/etc. directly (same as anyka_ipc,
# which links nothing but libc.so.0 despite using pthreads) so strip the
# four DT_NEEDED entries here and let the dynamic linker resolve those
# symbols from libc.so.0 at runtime instead.
if command -v patchelf >/dev/null 2>&1; then
    for lib in libpthread.so.0 librt.so.0 libdl.so.0 libm.so.0; do
        patchelf --remove-needed "$lib" "$BIN" 2>/dev/null || true
    done
    echo "Stripped toolchain-incompatible NEEDED entries (pthread/rt/dl/m) via patchelf"
else
    echo "WARNING: patchelf not found - binary still NEEDs the toolchain's" >&2
    echo "libpthread.so.0/librt.so.0/libdl.so.0/libm.so.0, which are NOT" >&2
    echo "compatible with the camera's uClibc 1.0.28 and will fail to load" >&2
    echo "on real hardware. Install patchelf and re-run this script." >&2
fi

echo
echo "Built: $BIN"
file "$BIN" 2>/dev/null || true
readelf -d "$BIN" 2>/dev/null | grep NEEDED
