# libplat_vpss.so — ISP / Video Processing Subsystem

Provides luminance readout, white-balance control, and (via
`ak_vi_switch_mode`, which physically lives in `libplat_vi.so` but
delegates straight into this library's `isp_switch`) day/night ISP
profile switching. This project uses it exclusively for the automatic
day/night feature (`src/anyka_capture.c`'s `daynight_thread`).

**History**: an earlier attempt at this feature crashed real hardware from
two compounding bugs — an undersized output buffer for
`ak_vpss_get_awb_stat_info` (stack overflow) and a call incorrectly bound
to `ak_vpss_set_wb_type` instead of the real `ak_vi_switch_mode`. Both are
covered below and were fixed via `readelf -r`-verified relocation lookups,
not guesswork — see [[rtsp-poc-vi-dev-attr-crash-fix]] rounds 16–18 for
the full story, including why Ghidra's own static analysis couldn't be
trusted for this binary's GOT-indirect thunk calls.

## `ak_vi_switch_mode(dev_id, mode)` — day/night switch

```c
#define ANYKA_ISP_MODE_DAY   0
#define ANYKA_ISP_MODE_NIGHT 1
int ak_vi_switch_mode(unsigned int dev_id, int mode);
```

Declared in `libplat_vi.so` (real 1st arg is a plain `dev_id`, not a
handle pointer as an early guess assumed) but delegates to `isp_switch`
in **this** library. Confirmed the 0/1 meaning directly from a mode-name
string table in the binary (`"day"`, `"night"`, `"usr_define_1..3"`),
not inferred from call-site context.

**Important**: this does **not** need a separate config file per mode. It
reads mode-specific *sections* out of the same single sensor `.conf` file
already loaded via `ak_vi_load_sensor_cfg` (see `libplat_vi.md`) — no
extra file management needed. It also internally reconfigures
AWB/exposure/gamma for the mode; no separate white-balance call is needed
alongside it for the ISP-level switch (though this project does one more
thing manually — see AWB freeze below).

**Serialization requirement**: must be called under the same mutex that
serializes all other VI/VENC SDK calls reachable from more than one
thread (this project's `g_sdk_mutex`) — the SDK's own per-handle mutexes
do not provide this (confirmed via decompile: `ak_venc_encode_frame` and
`ak_venc_set_attr` lock *different* offsets within the same handle
struct).

## `ak_vpss_get_cur_lumi(dev_id, &lumi_out)` — luminance readout

```c
int ak_vpss_get_cur_lumi(int dev_id, int *lumi_out);
```

Its whole call chain (`isp_get_cur_lum_factor` → `get_aestat` →
`AK_ISP_get_ae_run_info` → `isp_sdk_ioctl`) is defensively coded and safe
to call at any time, including before the ISP has warmed up.

**The value is INVERTED relative to normal "luminance" semantics — it
goes UP as the scene gets DARKER, not brighter.** Confirmed directly on
real hardware: lights off (dark) → `lumi` ≈ 16000; lights on (bright) →
`lumi` ≈ 400. This is because the underlying call derives its value from
AE (auto-exposure) *exposure-time* statistics, not a direct light-level
reading — a darker scene needs a longer exposure, so a larger number
means more exposure/gain being applied, which correlates with *less*
light, not more. Any threshold-based day/night logic built on this value
must compare in the "bigger = darker" direction, or it will be silently
backwards while still looking numerically reasonable.

This project's thresholds (`src/anyka_capture.c`): `lumi > 5000` → night,
`lumi < 4000` → day, hysteresis band in between (user-tuned; the
device's own `/etc/config/anyka_cfg.ini` `[autoir]` section ships
`day_min=1200`/`night_max=800`, which is closer to the sensor's *typical*
range but was tuned too eager for this camera's actual placement).

## `ak_vpss_get_awb_stat_info(dev_id, void *awb_stat_out)` — AWB gain readout

```c
#define ANYKA_AWB_STAT_INFO_SIZE 196
int ak_vpss_get_awb_stat_info(int dev_id, void *awb_stat_out);
```

**`awb_stat_out` must point to a buffer of at least 196 bytes.** Confirmed
from the function's own decompile: `memcpy(param_2, local, 0xc4)` — 0xc4
= 196. An earlier attempt declared only a 12-byte output struct here,
producing a 184-byte stack buffer overflow on every call — the most
likely direct cause of a real hardware segfault (`pc=0x00000000` in the
crash dump, the classic signature of a corrupted return address/function
pointer). **Always allocate the full 196 bytes** even though only the
first 6 `uint16_t` fields (which line up with `AnykaMwbAttr`, see below)
are actually used.

## `ak_vpss_set_mwb_attr(dev_id, AnykaMwbAttr *mwb)` — manual white-balance gains

```c
typedef struct {
    uint16_t r_gain;
    uint16_t g_gain;
    uint16_t b_gain;
    int16_t r_offset;
    int16_t g_offset;
    int16_t b_offset;
} AnykaMwbAttr; // 12 bytes, first 6 fields of the 196-byte AWB stat blob
```

This project's night-mode transition snapshots the current (daytime,
auto-converged) AWB gains via `ak_vpss_get_awb_stat_info` and pins them
via `ak_vpss_set_mwb_attr` **before** calling `ak_vi_switch_mode(...,
NIGHT)` — mirrors the real firmware's own `set_video_day_night` exactly.
Reason: automatic AWB doesn't converge meaningfully under
monochrome/IR-only illumination, so freezing the last known-good daylight
gains beats letting it drift.

## Related

- [[rtsp-poc-vi-dev-attr-crash-fix]] — rounds 15–20 cover the day/night feature's full debugging arc (GPIO discovery, the AWB buffer overflow, the wb_type/switch_mode mixup, and the luminance-inversion bug).
- `libplat_vi.md` — where `ak_vi_switch_mode` is declared.
