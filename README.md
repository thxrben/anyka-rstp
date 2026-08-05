# anyka-rtsp-poc

A standalone RTSP server proof-of-concept for the Tuya IPC camera
(Anyka AK3918EV331 SoC), built from scratch using:

- the real on-device Anyka SDK libraries (`libplat_vi.so` for video capture,
  `libmpi_venc.so` for the *hardware* H.264 encoder) - reverse-engineered
  this session, see `../SDK_API_NOTES.md`,
- [SmolRTSP](https://github.com/OpenIPC/smolrtsp) (OpenIPC) for the RTSP/RTP
  protocol layer,
- the [ricardojlrufino/arm-anykav200-crosstool](https://github.com/ricardojlrufino/arm-anykav200-crosstool)
  cross-compiler.

## Why this exists

The alternative to this has been binary-patching the vendor's `anyka_ipc` to
strip Tuya cloud dependencies (see `../README.md`, `../PROJECT_STATE.md`).
This project explores whether writing a small custom RTSP server directly
against the SDK is a *better* path than continued patching - see the
"patch vs. build new" discussion in `../PROJECT_STATE.md`'s 2026-08-05
session notes for the reasoning. Short version: yes, worth prototyping,
because it sidesteps the fragility of guessing which patched function has
side effects we haven't traced (the whole `mount_mmc_`/`__auto_mnt` saga
earlier in that investigation is exactly the kind of thing binary patching
keeps surfacing).

## Deliberate POC scope - what this does NOT do (yet)

- **Runs alongside the existing (patched) `anyka_ipc`, not instead of it.**
  Listens on port 8554, not 554. This means: if this crashes, the camera
  keeps working normally through the existing setup, and the hardware
  watchdog keeps getting fed by `anyka_ipc`'s own `wdt_thread` - this POC
  does not feed `/dev/watchdog` itself. Replacing `anyka_ipc` entirely would
  need that added, plus a full ONVIF service implementation, plus 2-way
  audio playback, plus PTZ - all traced in `../SDK_API_NOTES.md`, none
  implemented here yet (see `BACKLOG.md`).
- **One client at a time**, blocking accept loop (multi-client support is
  on the backlog, not yet implemented).
- **Video + one-way audio capture, no delivery/playback yet.** Audio
  capture+encode (G.711) is implemented and confirmed working on real
  hardware (`src/anyka_audio.c`), but not yet wired into the RTSP stream
  as a second media track, and there's no playback/talk-back path. See
  `BACKLOG.md`.
- **TCP interleaved transport only** - no UDP/RTP-over-UDP support.
- **No ONVIF** - SmolRTSP is RTSP-only. Point a plain RTSP client
  (`ffplay`, VLC, `ffprobe`) at `rtsp://<camera-ip>:8554/video`, don't
  expect NVR auto-discovery to find it.
- **No PTZ.** Motor control is fully understood at the ioctl level (see
  `../SDK_API_NOTES.md`'s PTZ section) but deliberately not wired up here -
  these servos have no physical safety stops, so live actuation needs a
  human present watching the camera, not something to automate blind.

## Status (2026-08-06): confirmed working end to end on real hardware

Continuous color H.264 video streaming to VLC/ffplay, automatic day/night
switching (IR-cut filter relay + IR LED + live grayscale/color toggle,
driven by real ISP luminance readings), and a standalone audio
capture+encode pipeline are all **confirmed working on the real camera**,
not just "builds cleanly." Full round-by-round debugging history (14+
hardware iterations for video/day-night, plus the audio implementation)
lives in the project's memory system (`rtsp-poc-vi-dev-attr-crash-fix.md`)
and `../PROJECT_STATE.md` - short version of the biggest fixes:

- `AnykaViFrame`'s struct layout was wrong from the first hardware attempt
  (assumed 56 bytes, real is 36) - the field read as the frame data
  pointer was actually a raw timestamp. Real frame vaddr is `token` at
  offset `+0x00`.
- `ak_venc_encode_frame`'s 4th argument is the UV/chroma plane pointer
  (not a flag) and must be a plain virtual address, not physical -
  confirmed via `gdb` disassembly of a crashing instruction that directly
  dereferenced it.
- RTP timestamps must be real elapsed time, not a literal `0` (which froze
  playback on the client after the first frame).
- Day/night mode switch is `ak_vi_switch_mode(dev_id, 0|1)` - loads an
  entirely different embedded ISP config section (day/night/
  usr_define_1-3) from the same sensor `.conf` file already in use, not a
  separate file per mode.
- `ak_vpss_get_cur_lumi`'s value is **inverted** relative to normal
  luminance semantics - it goes UP as the scene gets darker (derived from
  AE exposure-time statistics, not a direct light reading).
- **GPIO map, confirmed on real hardware**: `gpio42`/`gpio81` = IR-cut
  filter relay (from the camera's own `/etc/config/anyka_cfg.ini`),
  `gpio5` = IR LED (found empirically, not from any string/devicetree
  reference - see the memory file for how). **`gpio65` crashes the whole
  camera when written to - never touch it, purpose unknown.**

See `BACKLOG.md` for what's deliberately deferred (audio RTSP delivery,
2-way talk-back, ONVIF, PTZ, multi-client) and open questions.

## Building

Requires the real `ricardojlrufino/arm-anykav200-crosstool` toolchain
unpacked somewhere (see `../PROJECT_STATE.md` for how it was obtained/
verified this session), and network access for CMake to `FetchContent` the
pinned SmolRTSP commit (and its own `slice99`/`metalang99` dependencies).

```sh
# One-time: copy the real Anyka .so files + toolchain's pthread/rt/dl shims
# in from the parent tuya/ checkout.
./deploy/fetch_libs.sh

# Cross-compile. Set ANYKA_TOOLCHAIN_ROOT if the toolchain isn't at the
# default path this script guesses (../new_squashfs/arm-anykav200-crosstool/...).
./deploy/build.sh

# Package a self-contained dist/ folder ready for the SD card.
./deploy/package.sh
```

## Deploying to the camera

1. Copy `dist/` onto the SD card (e.g. as `/mnt/rtsp_poc/`).
2. Over telnet (see `../README.md` for how to get in), run:
   ```sh
   /mnt/rtsp_poc/run_rtsp_poc.sh &
   ```
3. From another machine on the same network:
   ```sh
   ffplay rtsp://<camera-ip>:8554/video
   ```

### Why the extra `lib/pthread.so.0` etc. get bundled

The camera's actual `libuClibc-1.0.28.so` bundles pthread/rt/dl/math
directly (confirmed: `pthread_create`, `sem_init`, `timer_create`,
`dlopen`, `sin`, `cos`, `sqrt`, `pow` are all exported straight from it) -
there is no separate `libpthread.so.0`/`librt.so.0`/`libdl.so.0`/`libm.so.0`
on the device. The cross-toolchain's own uClibc build splits them out as
separate libraries instead, so our binary ends up with `NEEDED` entries for
files that don't exist on the camera. `deploy/fetch_libs.sh` copies the
toolchain's own copies of those four libraries alongside the binary, and
`run_rtsp_poc.sh` points `LD_LIBRARY_PATH` at them - a real device only has
whatever's in `rootfs/`/`appfs/`/`conffs/`, nothing else preinstalled, so
anything extra has to be carried in ourselves.

## Remaining known-unverified items

Everything structural about the core VI/VENC/audio pipeline (struct
layouts, the day/night switch, GPIO map) has been confirmed against real
hardware - the list above used to document a long chain of crashes and
fixes here, now superseded by the "Status" section above and the memory
system's full history. What's still genuinely open:

- **`frame_type` mapping** in `AnykaVencStream` (I/P/B) - best-effort
  guess, never explicitly cross-checked against a real decoder's IDR
  detection logic.
- **G.711 A-law vs u-law** - `anyka_audio.c` picks `codec_type=0x11`
  without knowing for certain which law that is; see `BACKLOG.md`.
- Everything else deliberately deferred (audio delivery, talk-back,
  ONVIF, PTZ live actuation, multi-client) - see `BACKLOG.md` for the
  full list with context on why each was deferred.

If something doesn't come up cleanly on a fresh checkout, start by
checking the log for `ak_print`-style Anyka SDK error codes (all wired up
to return real codes per `../SDK_API_NOTES.md`) rather than assuming the
RTSP/SmolRTSP side is at fault - that half has been stable throughout this
project's hardware debugging; almost every real bug found lived in the
Anyka SDK struct/call layer.
