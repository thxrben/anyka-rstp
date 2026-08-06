# libmpi_venc.so — H.264 Video Encoder

Confirmed on-device version string: `libmpi_venc V1.0.29`. Hardware
register base confirmed via decompile: physical `0x20020000`, size
`0x10000`, mapped through `/dev/uioN` (UIO node `"video-encoder"`) — a
background thread (`mpp_venc_irq`, spawned internally by `ak_venc_open`)
`select()`s on that UIO fd and calls `AKV_Encoder_Interrupt_Handler()` on
each real hardware completion interrupt.

## Call sequence

```c
ak_venc_open(&enc_param, &handle_id);
// ... per frame ...
ak_venc_encode_frame(handle_id, y_vaddr, 0, uv_vaddr, &stream_out);
// ... use stream_out.data/size ...
ak_venc_release_stream(handle_id, &stream_out);
// ...
ak_venc_close(handle_id);
```

`ak_venc_request_idr(handle_id)` can be called at any time to force the
next encoded frame to be a keyframe (used on every client PLAY in this
project, so a newly-joining client doesn't have to wait for the next
scheduled GOP boundary). `ak_venc_get_attr`/`ak_venc_set_attr` allow
changing a subset of encoder parameters live, without closing/reopening —
see `chroma_mode` below for the one this project actually uses live.

## `AnykaEncodeParam` — the struct that must NOT be guessed from a reference header

Exactly **0x3c (60) bytes**, mostly `uint16_t` fields at specific byte
offsets — confirmed field-by-field from `venc_check_and_format_param`
(`ak_venc_open`'s internal validator). A same-family reference header
(twelve plain 4-byte fields) does **not** match this SDK build at all and
fails immediately if used — see [[rtsp-poc-vi-dev-attr-crash-fix]] round 5.

| Offset | Field | Notes |
|---|---|---|
| 0x00 | `width` (u16) | |
| 0x02 | `height` (u16) | |
| 0x04 | `fps` (u16) | |
| 0x06 | `goplen` (u16) | valid `[1,1000]` |
| 0x08 | `bitrate_kbps` (u16) | **KBPS, not bps** — a bps value like `1024000` doesn't even fit in a u16 |
| 0x0a | `bitrate_max_kbps` (u16) | must be ≥ `bitrate_kbps` |
| 0x0c | `profile` (u32) | valid `[0,3]`, exact per-value meaning unverified |
| 0x10 | `br_mode` (u32) | **only** 0 (CBR) or 1 (VBR) accepted — 2/3 explicitly rejected |
| 0x14 | `initqp` (u16) | ≤100, must be within `[minqp,maxqp]` |
| 0x16 | `minqp` (u16) | |
| 0x18 | `maxqp` (u16) | `minqp<=maxqp<=51` for h264/h265 |
| 0x1a | reserved | unread, zero it |
| 0x1c | `jpeg_qlevel` (u32) | valid `[0,3]`, validated even for non-JPEG output |
| 0x20 | `chroma_mode` (u32) | valid `[0,2]` — `0`=monochrome/gray, `1`=color, live-toggleable (see below) |
| 0x24 | `enc_out_type` (u32) | 0=H264, 1=MJPEG, 2=HEVC |
| 0x28 | reserved | copied through unvalidated, zero it |
| 0x2c | `enc_level` (u16) | valid `[10,50]`, likely H.264 "level", exact encoding unverified |
| 0x2e | reserved | unread, zero it |
| 0x30 | `smart_mode` (u32) | valid `[0,3]`, 0=off (this project leaves it off) |
| 0x34 | `smart_goplen` (u16) | valid `[0,1000)` |
| 0x36 | `smart_quality` (u16) | valid `[0,100]` |
| 0x38 | `smart_static_value` (u16) | valid `[0,0x300]` |
| 0x3a | padding | pads to 0x3c total |

### `chroma_mode` — day/night live toggle

Not just a validated-but-inert value: `0` genuinely produces monochrome
output, `1` produces color. Confirmed safe to change **live** via
`ak_venc_get_attr` → modify → `ak_venc_set_attr` without closing/reopening
the encoder (`ak_venc_set_attr`'s decompile only rejects dynamic changes to
`enc_out_type`/width/height/profile, not `chroma_mode`). This project
toggles it on every day↔night mode switch, in lockstep with the IR-cut
filter relay and IR LED (see `libplat_vpss.md`).

## `ak_venc_encode_frame` — the UV pointer trap

```c
int ak_venc_encode_frame(unsigned int handle_id, void *yuv_vaddr, int param3,
                          void *uv_vaddr, AnykaVencStream *out);
```

- `yuv_vaddr` (2nd arg): the Y-plane pointer — must be `AnykaViFrame.token`
  (see `libplat_vi.md`), a genuinely tracked DMA allocation. Gets
  translated virtual→physical **internally** by this function via
  `ak_mem_dma_vaddr2paddr` — the caller does not need to (and must not)
  pre-translate it.
- `param3` (3rd arg): unverified purpose, this project always passes `0`
  (matches the one known-working call pattern).
- `uv_vaddr` (4th arg): **the UV/chroma plane address, not a generic flag**
  — a same-family reference header's naming was misleading here. Must be
  computed as `y_vaddr + width*height` (NV12, contiguous). **Must be a
  plain VIRTUAL address, NOT physical** — passing `0`/NULL here is why an
  early attempt hung forever waiting on a hardware interrupt that never
  fired (the codec dispatched a real job against garbage/no chroma data),
  and passing a *physical* address (an earlier, disproven theory) crashed
  inside the codec on a direct CPU load instruction — confirmed via `gdb`
  disassembly of the faulting PC. Unlike the Y pointer, nothing in this
  function's call path translates the UV pointer for the caller.

## `AnykaVencStream` (output)

```c
typedef struct {
    void *data;          // Annex-B encoded bytes, library-allocated —
                          // release via ak_venc_release_stream, not free()
    uint32_t size;
    uint32_t _pad2, _pad3, _pad4;
    uint32_t frame_type; // observed: 1≈IDR, 2≈P, 0=other — exact I/P/B
                          // mapping not fully confirmed
} AnykaVencStream;
```

## Related

- [[rtsp-poc-vi-dev-attr-crash-fix]] — rounds 5, 7, 8, 11 cover this library's bugs in full detail.
- `libplat_vi.md` — where `yuv_vaddr` comes from.
- `libplat_mem.md` — the DMA/`ak_mem_dma_vaddr2paddr` machinery this function relies on internally for the Y plane.
