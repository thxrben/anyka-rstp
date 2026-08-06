# libplat_ai.so — Audio Input (mic capture)

Provides raw PCM capture from the camera's microphone. Reverse-engineered
2026-08-06 to the same standard as VI/VENC (real decompiled validation
logic, not a looser reference-header pass). Unlike VI/VENC, this library's
API worked correctly on the very first real-hardware attempt — no crash
history to document here.

## Call sequence

```c
ak_ai_open(&param, &handle_id);
ak_ai_start_capture(handle_id);
// ... per frame ...
ak_ai_get_frame(handle_id, &frame_out, block_retry);
// ... use frame_out.data/len, e.g. feed straight into ak_aenc_send_frame ...
ak_ai_release_frame(handle_id, &frame_out);
// ...
ak_ai_stop_capture(handle_id);
ak_ai_close(handle_id);
```

## `AnykaAiParam` (input to `ak_ai_open`)

```c
typedef struct {
    uint32_t sample_rate; // one of 8000/11025/12000/16000/22050/24000/32000/44100/48000
    uint32_t sample_bits; // MUST be 16 — any other value rejected outright
    uint32_t channels;    // 1 (mono) or 2 (stereo) — mono ONLY valid when dev_id==0
                           // ("only adc support mono" — other devices reject mono)
    uint32_t dev_id;      // 0-3, this SoC exposes up to 4 audio input devices
} AnykaAiParam;
```

Confirmed byte-accurate from `check_ai_open_param`'s own decompile
(`libplat_ai.so` offset `0x12dc0`), called internally by `ak_ai_open`
before touching hardware. This project uses `{8000, 16, 1, dev_id=0}` —
8kHz mono, matching G.711's constraints one level up in the pipeline (see
`libmpi_aenc.md`).

## `ak_ai_get_frame(handle_id, &frame_out, block_retry)`

```c
int ak_ai_get_frame(unsigned int handle_id, AnykaAudioFrame *frame_out, int block_retry);
```

`block_retry` is **not** a millisecond timeout despite what a same-family
reference header's field naming might suggest:
- `0` = try once, return immediately if nothing is ready.
- `1` = retry internally up to 32 times with a 10ms sleep between calls
  (~320ms max wait) — confirmed from the function's own decompile
  (`libplat_ai.so` offset `0x147a0`).

Caller must zero `*frame_out` (specifically the `data` field) before each
call — the function explicitly rejects a non-NULL `data` field at entry as
"frame already has data", the same defensive pattern `AnykaVencStream`
uses on the video side.

## Shared `AnykaAudioFrame` struct

This same 5-word struct is used for `ak_ai_get_frame`'s output **and**
both the input to `ak_aenc_send_frame` and the output of
`ak_aenc_get_stream` (see `libmpi_aenc.md`) — confirmed all three fill/
read the identical shape via their own decompiles, so a captured PCM frame
can be passed straight into the encoder with no repacking.

```c
typedef struct {
    void *data;
    uint32_t len;
    uint32_t ts_lo;
    uint32_t ts_hi;
    uint32_t seq;
} AnykaAudioFrame;
```

## Related

- `libmpi_aenc.md` — where the captured PCM frame goes next.
- [[rtsp-poc-vi-dev-attr-crash-fix]] round 22 — the audio pipeline's implementation and first-hardware-attempt-success writeup.
