# libplat_vi.so — Video Input

Confirmed on-device version string: `libplat_vi V3.0.02`. Provides the
capture side of the pipeline: sensor config, channel setup, and frame
delivery from the ISP/VI hardware.

All declarations here are reverse-engineered from this exact library build
via Ghidra decompilation, not a vendor header (see `../src/anyka_sdk.h` for
the canonical source of truth with full per-field citations). Init order
matters a lot for this library — see "Required call sequence" below;
skipping or reordering steps caused three separate hardware crashes/
failures during development (see [[rtsp-poc-vi-dev-attr-crash-fix]] rounds
1–4).

## Required call sequence

`ak_mem_init` (libplat_mem.so, **must** run first — see that library's doc)
must happen before any of this, since some of these calls trigger DMA
allocations internally.

```c
ak_vi_open(dev_id);
ak_vi_load_sensor_cfg(dev_id, isp_cfg_path);      // path from /tmp/isptmp.txt
ak_vi_get_sensor_resolution(dev_id, &sensor_res);
vi_dev_set_crop_attr(dev_id, 0, 0, sensor_res.width, sensor_res.height);
ak_vi_set_dev_attr(dev_id, &dev_attr);            // MUST come after the above
ak_vi_set_chn_attr(main_chn, &chn_attr);          // main stream
ak_vi_set_chn_attr(sub_chn, &sub_chn_attr);        // sub stream, see below
ak_vi_enable_dev(dev_id);
ak_vi_enable_chn(main_chn);
// ... capture loop: ak_vi_get_frame / ak_vi_release_frame ...
ak_vi_disable_chn(main_chn);
ak_vi_disable_dev(dev_id);
ak_vi_close(dev_id);
```

**Why each step is where it is:**
- `ak_vi_load_sensor_cfg` → `ak_vi_get_sensor_resolution` → `vi_dev_set_crop_attr`
  mirrors the real firmware's own `start_ipc_app` init order exactly
  (confirmed from `anyka_ipc`'s decompile). Skipping straight to
  `ak_vi_set_chn_attr` without this sequence fails validation (its bounds
  checks read state this sequence populates).
- `ak_vi_set_dev_attr` is the **only** function in this library that writes
  the device struct's `res_width`/`res_height` fields — exactly what
  `ak_vi_set_chn_attr` validates a channel's requested resolution against.
  Must run after the sensor-cfg/crop sequence (it internally triggers a
  3D-noise-reduction buffer allocation sized from crop width/height, which
  needs ISP state already initialized) and before `ak_vi_set_chn_attr`.
- `ak_vi_enable_dev` hard-requires **both** a main (`dev_id*2`) and sub
  (`dev_id*2+1`) channel registered via `ak_vi_set_chn_attr` before it will
  succeed — walks a fixed two-entry list and fails `"Channel [%d] is not
  existed!"` if either is missing, even if the caller never wants the sub
  stream. This project registers a small (640×360) sub-channel purely to
  satisfy this check; it's never read from.

## Key structs

### `AnykaViDevAttr` (passed to `ak_vi_set_dev_attr`)

14 × `uint32_t` fields. The two that actually matter for this project:
`width`/`height` (crop dimensions, feeds the 3D-NR buffer allocation —
must be real/nonzero) and `res_width`/`res_height` (main-stream max
resolution, valid range `[18, 2593]`, aligned to 32px/8px — this becomes
the bound `ak_vi_set_chn_attr` checks channel resolution against). See
`anyka_sdk.h` for the full 14-field offset table including the unverified/
reserved slots.

### `AnykaChnAttr` (passed to `ak_vi_set_chn_attr`)

```c
typedef struct {
    uint32_t chn_id;
    uint32_t frame_rate;  // packed num<<16|den; 0 = leave sensor/ISP fps alone
    uint32_t width;       // aligned up to 32px, validated against dev max
    uint32_t height;      // aligned up to 8px, validated against dev max
    uint32_t frame_depth; // buffer count, must be in [2,4]
} AnykaChnAttr;
```

### `AnykaViFrame` (output of `ak_vi_get_frame`) — the most error-prone struct in this project

36 bytes, **not** 56 as originally guessed from a same-family reference
header. Getting this wrong caused nine consecutive rounds of encoder
failures (`0xd000006`, hangs, a segfault) before being re-derived from
scratch — see [[rtsp-poc-vi-dev-attr-crash-fix]] round 10 for the full
story.

```c
typedef struct {
    void *token;          // +0x00 — the REAL frame data pointer (V4L2 userptr)
    uint32_t frame_size;  // +0x04 — (width*height*3)/2, confirms YUV420
    uint32_t ts;           // +0x08 — timestamp low/combined
    uint32_t ts_hi;          // +0x0c — timestamp high
    uint32_t frame_count;      // +0x10 — monotonic frame counter
    uint32_t _unused14;          // +0x14 — unverified, unset
    uint32_t seq_no;                // +0x18 — real V4L2 sequence number
    uint32_t _unused1c;               // +0x1c — unverified, unset
    void *memRegion;                    // +0x20 — motion-detect stat buffer
} AnykaViFrame;
```

**The trap**: an earlier reference header put the data pointer at `+0x08`
(named `vaddr_or_token`) — that offset is actually the timestamp. Passing
a timestamp value to the encoder as if it were a frame pointer produced
every single encoder failure mode this project hit before the struct was
fixed (rejection, hang, segfault) — all from the same root cause. `token`
at `+0x00` is the real, already-usable virtual address (V4L2
`VIDIOC_DQBUF` with `V4L2_MEMORY_USERPTR` returns the same userspace
pointer back, no separate mmap step needed).

## Function reference

| Function | Notes |
|---|---|
| `ak_vi_open(dev_id)` | Open the VI device. |
| `ak_vi_load_sensor_cfg(dev_id, path)` | Real signature takes `(dev_id, path)`, not just `(path)`. `path` comes from `/tmp/isptmp.txt` (written by `/usr/sbin/sensor_driver_install.sh` at boot). |
| `ak_vi_get_sensor_resolution(dev_id, &res)` | Delegates to `vi_dev_get_sensor_crop`. Native sensor resolution. |
| `vi_dev_set_crop_attr(dev_id, left, top, w, h)` | **Not** `ak_`-prefixed (internal export, still directly callable — `anyka_ipc` calls it the same way). Raw V4L2 ioctl crop setter. |
| `ak_vi_set_dev_attr(dev_id, &attr)` | See "Required call sequence" above — the crash-prone one. |
| `ak_vi_get_dev_attr(dev_id, &attr_out)` | Read-back, unused by this project. |
| `ak_vi_set_chn_attr(chn, &attr)` | chn 0–3 normal path; chn 4/5 redirect internally to a third-channel path, not used here. |
| `ak_vi_enable_dev(dev_id)` / `ak_vi_disable_dev(dev_id)` | Requires both main+sub channel registered first (see above). |
| `ak_vi_enable_chn(chn)` / `ak_vi_disable_chn(chn)` | Per-channel start/stop. |
| `ak_vi_get_frame(chn, &frame_out)` | Can internally block for real seconds (`select()` with a 2s timeout, retried up to 3×) if the sensor pipeline has nothing ready — near-zero CPU time while blocked is expected, not a hang. |
| `ak_vi_release_frame(chn, &frame)` | Must be called once per successful `ak_vi_get_frame` before the next call — the SDK rejects a `get_frame` while a frame is still held. |
| `ak_vi_close(dev_id)` | Requires every channel to already show disabled status — `ak_vi_disable_dev` covers this for both main+sub in one call. |
| `ak_vi_switch_mode(dev_id, mode)` | Day/night switch — see `libplat_vpss.md`, this is where it's documented in full even though it lives in this library. |

## Related

- [[rtsp-poc-vi-dev-attr-crash-fix]] — full round-by-round hardware debugging history (rounds 1–14 for this library specifically).
- `libmpi_venc.md` — what `AnykaViFrame.token` feeds into.
- `libplat_mem.md` — `ak_mem_init` must run before any of this.
