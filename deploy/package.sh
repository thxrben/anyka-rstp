#!/bin/sh
# Assembles a self-contained directory ready to copy onto the SD card:
#   dist/anyka_rtsp_poc         - the cross-compiled binary
#   dist/lib/*.so               - the pthread/rt/dl shims not present on-device
#   dist/run_rtsp_poc.sh        - launcher setting up LD_LIBRARY_PATH
set -e

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
POC_ROOT="$(dirname "$SCRIPT_DIR")"

if [ ! -f "$POC_ROOT/build/anyka_rtsp_poc" ]; then
    echo "ERROR: build/anyka_rtsp_poc not found - run deploy/build.sh first" >&2
    exit 1
fi

rm -rf "$POC_ROOT/dist"
mkdir -p "$POC_ROOT/dist/lib"
cp "$POC_ROOT/build/anyka_rtsp_poc" "$POC_ROOT/dist/"
if [ -d "$POC_ROOT/third_party/extra_libs" ] && [ -n "$(ls -A "$POC_ROOT/third_party/extra_libs" 2>/dev/null)" ]; then
    cp "$POC_ROOT/third_party/extra_libs/"* "$POC_ROOT/dist/lib/"
else
    echo "WARNING: no extra libs found in third_party/extra_libs - run deploy/fetch_libs.sh first" >&2
fi

cat > "$POC_ROOT/dist/run_rtsp_poc.sh" << 'EOF'
#!/bin/sh
# Launches anyka_rtsp_poc. Meant to be copied onto the camera's SD card
# alongside this script's own directory (containing anyka_rtsp_poc + lib/).
# See ../README.md for full context - this runs ALONGSIDE the existing
# (patched) anyka_ipc on port 8554, it does not replace or touch it.
DIR="$(cd "$(dirname "$0")" && pwd)"
export LD_LIBRARY_PATH="$DIR/lib:/appfs/lib:$LD_LIBRARY_PATH"
exec "$DIR/anyka_rtsp_poc" "$@" >> /tmp/anyka_rtsp_poc.log 2>&1
EOF
chmod +x "$POC_ROOT/dist/run_rtsp_poc.sh"

echo "Packaged into $POC_ROOT/dist/:"
ls -la "$POC_ROOT/dist" "$POC_ROOT/dist/lib"
echo
echo "Next: copy dist/ onto the SD card (e.g. as /mnt/rtsp_poc/), then from a"
echo "telnet session on the camera run: /mnt/rtsp_poc/run_rtsp_poc.sh &"
echo "and connect a client to rtsp://<camera-ip>:8554/video"
