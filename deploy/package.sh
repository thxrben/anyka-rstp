#!/bin/sh
# Assembles a self-contained directory ready to copy onto the SD card:
#   dist/anyka_rtsp_poc         - the cross-compiled binary
#   dist/run_rtsp_poc.sh        - launcher setting up LD_LIBRARY_PATH
#
# No bundled lib/ directory: pthread/rt/dl/m all resolve straight from the
# camera's own libc.so.0 (deploy/build.sh patchelf's off the DT_NEEDED
# entries for the cross-toolchain's incompatible libpthread.so.0/etc - see
# comments there), and the Anyka SDK .so's already live on-device at
# /usr/lib.
set -e

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
POC_ROOT="$(dirname "$SCRIPT_DIR")"

if [ ! -f "$POC_ROOT/build/anyka_rtsp_poc" ]; then
    echo "ERROR: build/anyka_rtsp_poc not found - run deploy/build.sh first" >&2
    exit 1
fi

rm -rf "$POC_ROOT/dist"
mkdir -p "$POC_ROOT/dist"
cp "$POC_ROOT/build/anyka_rtsp_poc" "$POC_ROOT/dist/"

# Strip the cross-toolchain's incompatible libpthread.so.0/librt.so.0/
# libdl.so.0/libm.so.0 DT_NEEDED entries — see deploy/build.sh's patchelf
# section for the full explanation (these .so's come from uClibc 0.9.33.2,
# the camera runs uClibc 1.0.28, and the camera's libc.so.0 exports every
# one of these symbols directly).
if command -v patchelf >/dev/null 2>&1; then
    for lib in libpthread.so.0 librt.so.0 libdl.so.0 libm.so.0; do
        patchelf --remove-needed "$lib" "$POC_ROOT/dist/anyka_rtsp_poc" 2>/dev/null || true
    done
else
    echo "WARNING: patchelf not found — binary still NEEDs the toolchain's" >&2
    echo "libpthread.so.0/librt.so.0/libdl.so.0/libm.so.0 which are NOT" >&2
    echo "compatible with the camera's uClibc 1.0.28." >&2
fi

cat > "$POC_ROOT/dist/run_rtsp_poc.sh" << 'EOF'
#!/bin/sh
# Launches anyka_rtsp_poc. Meant to be copied onto the camera's SD card
# alongside this script's own directory (containing anyka_rtsp_poc).
# See ../README.md for full context - this runs ALONGSIDE the existing
# (patched) anyka_ipc on port 8554, it does not replace or touch it.
#
# Uses ${0%/*} instead of `dirname "$0"`: on this device /usr/bin gets
# tmpfs-remounted by update.nor.sh (to drop in the patched anyka_ipc),
# which hides the squashfs-mounted /usr/bin - including busybox's dirname
# applet - so an external `dirname` call can fail with "not found".
# ${0%/*} is a shell builtin, not an external command, so it always works.
case "$0" in
    */*) DIR="$(cd "${0%/*}" && pwd)" ;;
    *) DIR="$(pwd)" ;;
esac
# /usr/lib is where the camera's APP partition (containing the real Anyka
# SDK .so's) is squashfs-mounted at runtime - NOT /appfs/lib, which is
# only the name of the local extraction directory on the dev machine.
export LD_LIBRARY_PATH="/usr/lib:$LD_LIBRARY_PATH"
exec "$DIR/anyka_rtsp_poc" "$@" >> /tmp/anyka_rtsp_poc.log 2>&1
EOF
chmod +x "$POC_ROOT/dist/run_rtsp_poc.sh"

echo "Packaged into $POC_ROOT/dist/:"
ls -la "$POC_ROOT/dist"
echo
echo "Next: copy dist/ onto the SD card (e.g. as /mnt/rtsp_poc/), then from a"
echo "telnet session on the camera run: /mnt/rtsp_poc/run_rtsp_poc.sh &"
echo "and connect a client to rtsp://<camera-ip>:8554/video"
