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
  need that added, plus ONVIF, plus audio, plus PTZ/IR wiring - all traced
  and documented in `../SDK_API_NOTES.md`, but not implemented here yet.
- **One client at a time**, blocking accept loop.
- **Video only** - no audio track, no 2-way talk (the API for that is
  traced in `../SDK_API_NOTES.md` under Audio, not wired up here).
- **TCP interleaved transport only** - no UDP/RTP-over-UDP support.
- **No ONVIF** - SmolRTSP is RTSP-only. Point a plain RTSP client
  (`ffplay`, VLC, `ffprobe`) at `rtsp://<camera-ip>:8554/video`, don't
  expect NVR auto-discovery to find it.
- **Real-hardware testing in progress (2026-08-05)** - see "Known unknowns" below.

## Status: builds and links cleanly, real-hardware testing in progress (2026-08-05)

The full pipeline - `fetch_libs.sh` -> `build.sh` -> `package.sh` - has been
run for real: it cross-compiles, links against the actual on-device Anyka
`.so` files with zero unresolved symbols, and produces a genuine
`ELF 32-bit ARM EABI5 ... interpreter /lib/ld-uClibc.so.0` executable
(confirmed via `readelf -A`/`-d`, matching `anyka_ipc`'s own ABI and
dependency profile). Two real build issues were hit and fixed along the
way (both now baked into `CMakeLists.txt`/`deploy/fetch_libs.sh`):

- `-shared-libgcc` is required - some Anyka libraries (float/double math)
  need a libgcc helper symbol (`__aeabi_ul2d`) visible as DSO-referenceable,
  which the default static `libgcc.a` marks hidden.
- `libm.so.0` doesn't exist on the real device either (same story as
  pthread/rt/dl - math functions are bundled into `libuClibc-1.0.28.so`
  directly), so it's now bundled into `third_party/extra_libs` alongside
  the other three.

What's *not* yet verified: whether it actually runs correctly on the
camera. See "Known unknowns" below for the specific struct-layout risks.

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

## Known unknowns (this is a POC, not a finished product)

Everything in `src/anyka_sdk.h` marked "unverified" is inferred from
decompiled validation/usage code, not confirmed against real hardware
output - expect to iterate once this actually runs on the camera:

- **`ak_vi_set_dev_attr`** - a three-round saga. First call attempt (with no
  sensor config loaded yet) segfaulted inside `libplat_vpss.so`'s
  `isp_3D_NR_create` -> `ion_alloc`; blamed on "dead code, zero static
  xrefs" and replaced with `ak_vi_set_chn_attr` alone. That then failed
  validation (rejected, not crashed) even after adding the real firmware's
  sensor-cfg-load sequence (`ak_vi_load_sensor_cfg`/`ak_vi_get_sensor_resolution`/
  `vi_dev_set_crop_attr`) - full decompile of `ak_vi_set_chn_attr` showed it
  validates channel resolution against device-struct fields that **only
  `ak_vi_set_dev_attr` ever writes**, and the "zero static xrefs" reasoning
  was bogus all along: `anyka_ipc` doesn't statically import *any* `ak_vi_*`
  symbol (confirmed via its ELF import table) - it resolves the whole API via
  `dlsym`, invisible to xref search either way. `ak_vi_set_dev_attr` is back
  in, now called after the sensor-cfg sequence - see `anyka_sdk.h` for the
  now fully-documented struct. **That still crashed again**, in the exact
  same spot (`ion_alloc` <- `isp_3D_NR_create` <- `ak_vi_set_dev_attr`,
  confirmed via a second core dump). Root cause found by decompiling
  `ion_alloc`/`ak_mem_init` in `libplat_mem.so`: any DMA allocation needs
  `ak_mem_init()` called first (it self-initializes a circular linked list,
  `mem_dma_list`, that `ion_alloc` unconditionally walks/splices into) -
  nothing does this automatically, the real `anyka_ipc` must call it itself
  very early at startup, and this POC never did on any prior attempt. Added
  as the first call in `anyka_capture_init` - **confirmed on hardware: this
  fixed it**, the whole VI pipeline (`ak_vi_set_dev_attr`, `ak_vi_set_chn_attr`
  x2, `ak_vi_enable_dev`, `ak_vi_enable_chn`) now runs with zero failures.
  `ak_vi_enable_dev` turned out to need a registered main+sub channel pair
  (its decompile walks the channel list expecting exactly two entries per
  device) - fixed by registering a second, unused placeholder channel.
- **`AnykaEncodeParam`** - the next hardware run failed at `ak_venc_open`.
  Decompiled `venc_check_and_format_param` (`libmpi_venc.so`) fully before
  the next upload (per request) and found the struct this POC had been
  using - twelve 4-byte fields, from the MuhammedKalkan/Anyka-Camera-Firmware
  reference header - doesn't match this SDK build's actual parameter blob at
  all. The real one is 0x3c (60) bytes, mostly `uint16_t` fields at specific
  byte offsets (only profile/br_mode/jpeg_qlevel/chroma_mode/enc_out_type/
  smart_mode are 4 bytes) - see the struct's own comment in `anyka_sdk.h`
  for the full offset table. Bitrate in particular is **KBPS in a 16-bit
  field**, not raw bps - the old code's `1024000` wouldn't even have fit.
  `use_chn`/`enc_grp` don't exist in this struct at all, dropped. Verified
  the rewritten struct's actual compiled offsets/size with a standalone
  host-side `offsetof`/`sizeof` check before touching hardware - all match
  the Ghidra-derived table exactly. Also sanity-checked every other Anyka
  SDK call used anywhere in the POC (`ak_venc_close`, `ak_venc_request_idr`,
  `ak_vi_close`, `ak_vi_disable_chn`, `ak_vi_disable_dev`, plus properly
  decompiling `ak_venc_encode_frame`/`ak_venc_release_stream`/
  `ak_vi_get_frame`/`ak_vi_release_frame` for the first time) - all already
  matched the header. Not yet re-tested on real hardware.
- **`AnykaViFrame`'s exact field layout** - only `vaddr_or_token` (offset
  0x08) and `size` (offset 0x10, confirmed as `(w*h*3)/2` = YUV420) are
  relied upon; whether `vaddr_or_token` is really a raw virtual address vs.
  some other kind of handle is the single biggest open question for
  `anyka_capture.c`'s NV12 Y/UV split assumption.
- **`ak_venc_encode_frame`'s `param3`/`param4`** - passed as 0 here; `param3`
  looked like it might be a second (UV) plane address in the decompile,
  which would mean the Y-only pointer this POC passes is wrong for
  semi-planar/NV12 input. First thing to check if the encoded video comes
  out with corrupted or missing chroma.
- **`frame_type` mapping** in `AnykaVencStream` (I/P/B) - best-effort guess.

If the stream doesn't come up cleanly, start by adding `ak_print`-style
logging around each Anyka SDK call's return code (they're all wired up to
return real error codes per `../SDK_API_NOTES.md`) to see which call is
actually failing, rather than assuming the RTSP/SmolRTSP side is at fault -
that half was built against a locally-cross-compiled, link-verified copy of
SmolRTSP and is much more likely to be correct than the hand-reconstructed
Anyka struct layouts.
