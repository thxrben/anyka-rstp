# anyka-rtsp-poc

A standalone RTSP server for the Tuya IPC camera (Anyka AK3918EV331 SoC),
built from scratch against the real on-device Anyka SDK libraries
(hardware H.264 video capture/encode, G.711 audio capture/encode) and
[SmolRTSP](https://github.com/OpenIPC/smolrtsp) for the RTSP/RTP protocol
layer. Designed to run alongside the existing (patched) `anyka_ipc` on a
different port (8554) without touching it - but per the current
deployment decision, `anyka_ipc` is deliberately not started, and this
project is the sole application running on-device. This does mean the
hardware watchdog (normally fed by `anyka_ipc`'s own thread) isn't being
fed by anything - confirmed non-fatal on this specific device (the HW
watchdog isn't enabled by default here, see memory
`phase-6-network-investigation.md`), but worth knowing if that config
ever changes.

Confirmed working end to end on real hardware: color H.264 video,
automatic day/night IR switching, G.711 A-law audio as a second RTP
track, up to 4 simultaneous clients, a minimal ONVIF layer with real
WS-Security authentication (WS-Discovery + device/media/PTZ SOAP, see
`src/onvif_server.h`), an OSD timestamp overlay, and NTP-synced clock -
all configurable via one plain file on the SD card
(`docs/device_config.md`), no recompiling needed.

## Scope

- TCP-interleaved RTP only (no UDP transport).
- ONVIF is minimal, not spec-compliant - just enough for a basic
  client/NVR to discover the camera, get the RTSP URI, and drive PTZ
  (see `src/onvif_server.h` for exactly what's implemented). Real
  WS-Security auth is available (`docs/device_config.md`) but off by
  default - open access until `ONVIF_USER` is configured.
- PTZ: the ioctl protocol and safety-conservative move API
  (`src/anyka_ptz.c`) are implemented, but real motor movement is not
  yet confirmed working - see `docs/ptz_test_findings.md`.
- No 2-way audio talk-back.

See `BACKLOG.md` for what's deliberately deferred and why, `docs/` for a
per-library reference of the Anyka SDK calls this project uses, and
`docs/hardware.md` for a general hardware reference (SoC, kernel modules,
GPIOs, sensors) independent of this project's own code.

## Building

Requires the `ricardojlrufino/arm-anykav200-crosstool` toolchain unpacked
somewhere, and network access for CMake to `FetchContent` SmolRTSP.

```sh
./deploy/fetch_libs.sh   # one-time: copy real Anyka .so's + toolchain shims
                          # in from the parent tuya/ checkout
./deploy/build.sh        # cross-compile (set ANYKA_TOOLCHAIN_ROOT if needed)
./deploy/package.sh      # produce a self-contained dist/ folder
```

## Deploying

1. Copy `dist/` onto the SD card (e.g. as `/mnt/rtsp_poc/`).
2. Over telnet (see `../README.md`), run:
   ```sh
   /mnt/rtsp_poc/run_rtsp_poc.sh &
   ```
3. From another machine on the same network:
   ```sh
   ffplay rtsp://<camera-ip>:8554/video
   ```
   Or point an ONVIF client/NVR at it - WS-Discovery should find it
   automatically, or use `http://<camera-ip>:8080/onvif/device_service`
   directly.

`run_rtsp_poc.sh` bundles/points `LD_LIBRARY_PATH` at toolchain copies of
`pthread`/`rt`/`dl`/`m` - the camera's own `libuClibc` bundles these
directly and has no separate `.so` files for them, so the cross-compiled
binary's `NEEDED` entries wouldn't otherwise resolve on-device.

## Troubleshooting

Check the log for `ak_print`-style Anyka SDK error codes first - nearly
every real bug found in this project lived in the Anyka SDK struct/call
layer (see `docs/`), not the RTSP/SmolRTSP side.

For implementation history and hardware-debugging detail, see the
project's memory system (`rtsp-poc-vi-dev-attr-crash-fix.md`) and
`../PROJECT_STATE.md`.
