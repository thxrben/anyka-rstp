# libmpi_aenc.so — Audio Encoder

Encodes raw PCM (from `libplat_ai.so`, see `libplat_ai.md`) into a
compressed bitstream. Reverse-engineered 2026-08-06 to the same standard
as VI/VENC.

## Call sequence

```c
ak_aenc_open(&param, &handle_id);
// ... per PCM frame from ak_ai_get_frame ...
ak_aenc_send_frame(handle_id, &pcm_frame, block_flag);
ak_aenc_get_stream(handle_id, &encoded_out, block_flag);
// ... use encoded_out.data/len ...
ak_aenc_release_stream(handle_id, &encoded_out);
// ...
ak_aenc_close(handle_id);
```

## `AnykaAencParam` (input to `ak_aenc_open`)

Same 4-field shape as `AnykaAiParam` (see `libplat_ai.md`), but the last
field is a codec selector instead of a device id:

```c
typedef struct {
    uint32_t sample_rate;
    uint32_t sample_bits; // MUST be 16, same check as AnykaAiParam
    uint32_t channels;
    uint32_t codec_type;
} AnykaAencParam;

#define ANYKA_AENC_CODEC_MP3    2
#define ANYKA_AENC_CODEC_AMR    3   // mono+8000Hz only — matches AMR narrowband
#define ANYKA_AENC_CODEC_AAC    4
#define ANYKA_AENC_CODEC_G711_A 0x11
#define ANYKA_AENC_CODEC_G711_B 0x12
```

Confirmed from `ak_aenc_open`'s own decompile (`libmpi_aenc.so` offset
`0x12584`) plus its internal codec dispatch table (`FUN_00011ad4`).
`0x11`/`0x12` (G.711) both accept 8000 or 16000 Hz. The valid `codec_type`
range checked at entry is 1–22, but only 2/3/4/0x11/0x12 have been traced
to real codec backends.

### G.711 A-law vs u-law — resolved empirically, not from the decompile

The decompile alone could **not** distinguish which of `0x11`/`0x12` is
A-law vs u-law: both dispatch through the identical
`_SD_G711_Encode_login(0)` call with no differentiating argument visible
at that call site. **Resolved empirically (2026-08-06)** by capturing raw
RTP payload bytes from the live camera and decoding the same bytes both as
mu-law and A-law offline: A-law decode produced a ~10× smoother waveform
(mean sample-to-sample delta 9.3 vs 98.7 — the expected signature of
correctly- vs incorrectly-decoded G.711, since decoding under the wrong
law maps each 8-bit codeword to a very different, essentially
uncorrelated PCM value, producing high-frequency noise).

**`codec_type = 0x11` (`ANYKA_AENC_CODEC_G711_A`) is A-law.** This
project's RTSP delivery (`src/rtsp_session.c`) advertises the audio track
as `PCMA/8000` (RTP static payload type 8) accordingly — an earlier
version of the SDP incorrectly advertised `PCMU` (u-law), which would have
produced audibly distorted audio in any real client that trusted the SDP.

## `ak_aenc_send_frame` / `ak_aenc_get_stream`

```c
int ak_aenc_send_frame(unsigned int handle_id, AnykaAudioFrame *pcm_in, unsigned int block_flag);
int ak_aenc_get_stream(unsigned int handle_id, AnykaAudioFrame *stream_out, unsigned int block_flag);
```

`block_flag` has the same 0/1 meaning as `ak_ai_get_frame`'s
`block_retry` (see `libplat_ai.md`) — confirmed both functions reject
`block_flag > 1` (`libmpi_aenc.so` offsets `0x130ac`/`0x13708`). `pcm_in`
for `send_frame` can be passed straight through from `ak_ai_get_frame`'s
output — identical struct shape (`AnykaAudioFrame`, see `libplat_ai.md`),
no repacking needed.

## Related

- `libplat_ai.md` — where the input PCM frame comes from.
- [[rtsp-poc-vi-dev-attr-crash-fix]] round 23 — the A-law determination and RTSP wiring writeup.
