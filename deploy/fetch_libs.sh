#!/bin/sh
# Copies the real Anyka SDK libraries from the camera's extracted firmware
# (../../appfs/lib relative to this repo, i.e. the parent tuya/ checkout)
# into third_party/anyka_libs, for linking anyka_rtsp_poc against the exact
# same libraries that will be present on the actual device at runtime.
#
# NOTE: this used to also bundle the cross-toolchain's own
# libpthread.so.0/librt.so.0/libdl.so.0/libm.so.0 for the SD card, on the
# assumption the device needs them since it has no separate copies of its
# own. That's true, but those toolchain .so files turned out to come from
# uClibc 0.9.33.2, not the device's actual uClibc 1.0.28 - confirmed
# incompatible on real hardware ("symbol '__libc_fork': can't resolve
# symbol", since 1.0.28's libc only exports plain fork(), no
# __libc_fork). deploy/build.sh now patchelf's the resulting DT_NEEDED
# entries off the binary instead and lets those symbols resolve from the
# device's own libc.so.0 (which does export them directly, confirmed via
# readelf) - so there's nothing left to bundle here for that.
set -e

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
POC_ROOT="$(dirname "$SCRIPT_DIR")"
TUYA_ROOT="$(dirname "$POC_ROOT")"

APPFS_LIB="$TUYA_ROOT/appfs/lib"

if [ ! -d "$APPFS_LIB" ]; then
    echo "ERROR: $APPFS_LIB not found - is this script running from inside the tuya/ checkout?" >&2
    exit 1
fi

mkdir -p "$POC_ROOT/third_party/anyka_libs"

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
