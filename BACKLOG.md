# Backlog / deferred work / open questions

Written during an autonomous session (2026-08-06, session id
`a4cc0a93-6225-4298-8764-e838bdbb734f`) per explicit user instruction: track
deferred features and open questions here instead of asking synchronously,
since the user was away and unable to answer in real time.

## Completed since this file was first written

- **Audio delivery over RTSP** - DONE (2026-08-06). `anyka_audio.c` is
  now wired into `rtsp_session.c` as a second RTP media track: SDP audio
  media section, a second `SmolRTSP_RtpTransport` (payload type 8=PCMA,
  clock rate 8000), URI-suffix routing in `RtspSession_setup` (`/audio`
  vs `/video`), and non-blocking polling of `anyka_audio_get_frame` in
  the per-connection loop alongside video. Verified end-to-end on real
  hardware via `ffprobe`/`ffmpeg` against the live RTSP server (both
  `h264` and `pcm_alaw` streams recognized and captured).

- **G.711 A-law vs u-law** - DETERMINED (2026-08-06). Captured raw RTP
  audio payload bytes from the live camera and decoded the same bytes
  both as mu-law and A-law offline: A-law decode produced a ~10x
  smoother waveform (mean sample-to-sample delta 9.3 vs 98.7), the
  expected signature of correctly- vs incorrectly-decoded G.711.
  `codec_type` 0x11 (`ANYKA_AENC_CODEC_G711_A`) is A-law. SDP now
  correctly advertises `PCMA/8000` (was incorrectly `PCMU` before this
  fix - would have produced distorted audio in any real client).

## Deferred features (decided NOT to build this session, or partially built)

- **Two-way audio (talk-back/playback).** Not started. Needs `ak_ao_open`/
  `ak_ao_send_frame`/`ak_ao_close` (`libplat_ao.so`) + `ak_adec_open`/
  `ak_adec_send_stream`/`ak_adec_get_frame`/`ak_adec_close`
  (`libmpi_adec.so`) - both libraries already linked but their param
  structs have NOT been decompiled/verified yet (only the capture-side
  `ak_ai_*`/`ak_aenc_*` structs were done this session). Also unclear
  whether SmolRTSP supports *receiving* RTP/audio data from a client at
  all (it may be send-only) - needs checking before assuming a RECORD-style
  or interleaved-receive path is even possible without deeper SmolRTSP
  changes or a custom receive path.

- **ONVIF (full protocol implementation in our own binary).** Not
  started this session - see the "ONVIF SOAP" investigation section below
  for what WAS done (read-only research in the *existing* `anyka_ipc`
  binary, not our POC). Building actual ONVIF service endpoints
  (authentication, device management, media, PTZ) into `anyka_rtsp_poc`
  itself is a substantial undertaking not attempted this session.

- **PTZ motor control - live actuation.** Explicitly NOT done this
  session, by design. Fully decompiled and documented the motor control
  mechanism in `anyka_ipc` (see `SDK_API_NOTES.md`'s PTZ section, updated
  2026-08-06) but did not issue any live motor-move commands: full ioctl
  set confirmed (`0x40046d00`=init, `0x40046d40`=move, `0x40046d42`=stop,
  `0x40046d43`=read status/position on `/dev/motor0`/`/dev/motor1`), but
  **all movement is gated behind a `_calibrated` flag that this
  investigation did not trace the origin of** - `platform_ptz_pan_to`
  (renamed from `FUN_000239d8`) refuses to move at all if it's unset. No
  explicit software-side degree/step range clamp was found in the actual
  move-issuing code (`platform_ptz_issue_move`, renamed from
  `FUN_00022558`) - if range limiting exists beyond the one-time init
  values, it must live in the kernel driver, unconfirmed. Given the
  servos have no physical safety stops and no one was available to watch
  the camera while testing, live actuation was ruled out for this
  session entirely. Safe to revisit next session WITH the user present.

- **Multi-client RTSP support.** User mentioned this as a nice-to-have
  mid-session ("you can also add multi-client support for the server,
  multiple connections and stuff"). Currently `main.c`'s accept loop is
  deliberately single-client-blocking (documented POC scope limitation in
  `README.md`). Not attempted this session - would need either a
  poll()/select()-based multiplexed accept loop or a thread-per-client
  model (the latter would need the same kind of `pthread_mutex_t`
  serialization around shared VI/VENC/audio state that `g_sdk_mutex`/
  `g_audio_mutex` already provide for the day/night thread, extended to
  cover concurrent client sessions too).

## Open questions for the user (no urgent blocker found this session - proceeding on reasonable defaults, but worth confirming later)

- Is 8000 Hz mono the right audio quality target long-term, or is 16000 Hz
  (also valid per the decompile) preferred for better voice clarity at
  the cost of losing the well-known static RTP payload type (would need a
  dynamic payload type + explicit `rtpmap` in SDP, same pattern already
  used for the H.264 video track)?
- For PTZ: is there a way to get a *visual* confirmation of motor travel
  limits (e.g. physical end-stop markings, a spec sheet, or the original
  Tuya app's own PTZ range) rather than relying solely on inferring safe
  bounds from the decompiled ioctl calls? That would make live actuation
  testing meaningfully safer whenever it's attempted.

## Notes on session tooling

- `expect`/`sshpass`/`nc` are NOT available in this environment. A small
  scripted-telnet helper was written this session at
  `/tmp/claude-1000/.../scratchpad/telnet_session.py` (raw sockets + IAC
  option-negotiation byte stripping) to allow autonomous deploy/test
  cycles without an interactive user. It's scratch-space-only (not part of
  the repo) - recreate it if needed in a future session, or ask for it to
  be moved into the repo under e.g. `deploy/telnet_session.py` if this
  pattern proves durably useful.
