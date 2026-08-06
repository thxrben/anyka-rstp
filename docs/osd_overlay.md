# OSD (On-Screen Display) Text Overlay

`libapp_osd_ex.so` (high-level, `ak_osd_ex_*`) delegates internally to
`libmpi_osd.so` (low-level, `ak_osd_*`) - the same two-library split as
other Anyka SDK subsystems. Reverse-engineered 2026-08-06 from
`anyka_ipc`'s own `osd_thread` (spawned by `ak_app_osd_init`) via Ghidra.

## Call sequence

```c
ak_osd_ex_init();                                   // REQUIRED, once, zero args
ak_osd_ex_set_font_file(font_size, font_path);       // once
ak_osd_ex_get_max_rect(channel, &max_w, &max_h);     // per channel
ak_osd_ex_set_rect(channel, rect_id, x, y, w, h);    // per (channel,rect_id)
// ... whenever the displayed text changes ...
ak_osd_ex_draw_str(channel, rect_id, x, y, str, len);
```

### `ak_osd_ex_init()` - easy to miss, breaks everything if skipped

Zero-argument, one-time global init. **Required before any
`ak_osd_ex_set_rect` call** - `ak_osd_create_canvas` (the function
`set_rect` delegates to) checks a global init flag as its very first
step and returns `0x11000000` ("OSD is not init") immediately if it's
unset, regardless of what arguments `set_rect` was given. That flag is
set only by `ak_osd_init()` (`libmpi_osd.so`), called only by this
function - there is no lazy/automatic init anywhere else in the call
chain. **This project's first attempt skipped this call entirely and
every `set_rect` call failed** - the failure looked argument-related
(an initial guess added extra `color`/`alpha` parameters trying to fix
it) but had nothing to do with arguments at all.

`ak_osd_ex_set_font_file` does *not* depend on this init - it only
checks file accessibility - so call ordering between the two doesn't
matter, but `ak_osd_ex_init` must precede any `set_rect` call.

### `ak_osd_ex_set_rect(channel, rect_id, x, y, width, height)`

Exactly 6 parameters - confirmed via full decompile
(`libapp_osd_ex.so` 0x1195c). Internally builds an 8-word struct for
`ak_osd_create_canvas`: `{channel, region_id, x, y, height, width,
color=0, alpha=0}` - **color and alpha are hardcoded to 0 always**,
there is no way to set them through this call. Note the field-order
quirk: this function's *own* parameter order is width-then-height, but
it writes them into the downstream struct as height-then-width.

`rect_id` is 0-2 (up to 3 simultaneous OSD regions per channel).
`anyka_ipc`'s own clock overlay uses `rect_id=1`, not 0 - mirrored here
for consistency in case region 0 has different default/reserved
behavior (not independently confirmed either way).

`ak_osd_ex_get_max_rect` confirmed the max OSD canvas size is
internally clamped to 1024px wide for even/main channels or 640px for
odd/sub channels, **regardless of actual video resolution** - not a
simple passthrough of the channel's real size. On this project's 1280px
main channel, the real usable OSD canvas is 1024px wide.

### `ak_osd_ex_draw_str(channel, rect_id, x, y, str, len)`

Renders text into the region at offset `(x,y)` *within* that region
(not screen-space - screen position comes from `set_rect`). `str` is
referred to as a "wide string" in `anyka_ipc`'s own decompiled variable
naming; this project treats it as UTF-16LE (zero-extend each ASCII
byte), which is correct for the plain-ASCII subset (digits, `:`, `-`,
` `) it actually draws - not independently confirmed for anything
beyond that subset. Internally ends with `ak_osd_set_region_to_vi`
(`libmpi_osd.so`) - the only "push to hardware" step needed, already
included in this call.

**Compositing is automatic and continuous once drawn**: the ISP/VI
hardware burns the resulting canvas into every subsequently captured
frame with zero further per-frame work. A caller only needs to call
`draw_str` again when the displayed content actually changes (e.g. once
per second for a clock) - not once per video frame. This project's
`anyka_osd.c` runs a small background thread that sleeps 1 second and
redraws unconditionally, rather than tracking whether the second
actually changed - simpler, and the overhead difference is negligible
at 1 call/second.

## This project's usage (`src/anyka_osd.c`)

- Channel 0 (the main/delivered stream - the sub-channel is never read
  from, see `libplat_vi.md`).
- `rect_id=1`, matching `anyka_ipc`'s own usage.
- Font: `/usr/local/ak_font_16.bin` at size 16 - confirmed present on
  this exact device, matches the real firmware's own `sub_osd_size=16`
  config value.
- Region: top-left corner (8,8 margin), 520x44px - wide/tall enough for
  the full `YYYY-MM-DD HH:MM:SS` string with no clipping. Both dimensions
  needed real-hardware iteration rather than measuring exactly: width
  started at 240px (clipped after ~9 characters, the font renders wider
  per character than assumed) then 460px (seconds field still clipped)
  before landing on 520px; height started at 28px (~1.75x the 16px font
  size, clipped at the bottom) before landing on 44px.
- Redrawn once per second from a dedicated thread, started after
  `anyka_capture_init` (needs the VI channel already configured -
  `ak_osd_ex_get_max_rect` depends on `ak_vi_get_chn_attr`).

Verified end-to-end on real hardware via a captured RTSP frame -
correct, unclipped `YYYY-MM-DD HH:MM:SS` timestamp visible in the
top-left corner.

## Known limitation: camera clock

This device has no RTC battery - its system clock resets to
`1980-01-01` on every boot until something sets it. The OSD timestamp
is only as accurate as the system clock; this project's deploy flow
syncs the clock from the dev machine's own time at deploy time
(`date -u` via telnet) as a practical workaround, not a permanent fix -
an on-device NTP sync (if the camera has a route to an NTP server) would
be more robust for long-running deployments.

## Related

- `libplat_vi.md` - which VI channel this attaches to.
- [[rtsp-poc-vi-dev-attr-crash-fix]] memory, round 27 - full session
  narrative including the two real bugs found getting this working.
