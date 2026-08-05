#!/bin/sh
# Copies the real Anyka SDK libraries from the camera's extracted firmware
# (../../appfs/lib relative to this repo, i.e. the parent tuya/ checkout)
# into third_party/anyka_libs, for linking anyka_rtsp_poc against the exact
# same libraries that will be present on the actual device at runtime.
#
# Also copies the toolchain's own libpthread.so.0/librt.so.0/libdl.so.0/
# libm.so.0 into third_party/extra_libs - none of these exist on the real
# device (confirmed: its uClibc bundles pthread/rt/dl/math functions
# straight into libc.so.0), so they must be bundled onto the SD card
# ourselves; see README.md "Why the extra libs" section.
set -e

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
POC_ROOT="$(dirname "$SCRIPT_DIR")"
TUYA_ROOT="$(dirname "$POC_ROOT")"

APPFS_LIB="$TUYA_ROOT/appfs/lib"
TOOLCHAIN_ROOT="${ANYKA_TOOLCHAIN_ROOT:-$TUYA_ROOT/new_squashfs/arm-anykav200-crosstool/arm-anykav200-crosstool}"
TOOLCHAIN_SYSROOT="$TOOLCHAIN_ROOT/usr/arm-anykav200-linux-uclibcgnueabi/sysroot"

if [ ! -d "$APPFS_LIB" ]; then
    echo "ERROR: $APPFS_LIB not found - is this script running from inside the tuya/ checkout?" >&2
    exit 1
fi

mkdir -p "$POC_ROOT/third_party/anyka_libs" "$POC_ROOT/third_party/extra_libs"

LIBS="libapp_ats.so libapp_osd_ex.so libmpi_mux.so libmpi_demux.so libmpi_osd.so \
libmpi_venc.so libmpi_aenc.so libmpi_adec.so libplat_vi.so libplat_ai.so \
libplat_ao.so libplat_vpss.so libplat_isp_sdk.so libplat_mem.so libplat_thread.so \
libplat_log.so libplat_common.so libplat_vqe.so libakv_encode.so libakmedia.so \
libakaudiofilter.so libakaudiocodec.so libak_mrd.so libak_mt.so libplat_timer.so \
libplat_dbg.so libplat_osal.so libapp_its.so liblvhsr.so libapp_video.so"

for lib in $LIBS; do
    if [ ! -f "$APPFS_LIB/$lib" ]; then
        echo "WARNING: $APPFS_LIB/$lib missing, skipping" >&2
        continue
    fi
    cp -f "$APPFS_LIB/$lib" "$POC_ROOT/third_party/anyka_libs/"
done
echo "Copied $(ls "$POC_ROOT/third_party/anyka_libs" | wc -l) Anyka SDK libraries."

if [ -d "$TOOLCHAIN_SYSROOT/lib" ]; then
    for lib in libpthread.so.0 librt.so.0 libdl.so.0 libm.so.0; do
        cp -f "$TOOLCHAIN_SYSROOT/lib/$lib" "$POC_ROOT/third_party/extra_libs/" 2>/dev/null || \
            echo "WARNING: $lib not found in toolchain sysroot" >&2
    done
    echo "Copied $(ls "$POC_ROOT/third_party/extra_libs" | wc -l) extra (pthread/rt/dl) libraries."
else
    echo "WARNING: toolchain sysroot not found at $TOOLCHAIN_SYSROOT - set ANYKA_TOOLCHAIN_ROOT" >&2
fi
