# Backlog / deferred work / open questions

Written during an autonomous session (2026-08-06, session id
`a4cc0a93-6225-4298-8764-e838bdbb734f`) per explicit user instruction: track
deferred features and open questions here instead of asking synchronously,
since the user was away and unable to answer in real time.

## Deferred features (decided NOT to build this session, or partially built)

- **Audio delivery over RTSP.** `anyka_audio.c`/`.h` implements mic
  capture + G.711 encode and is confirmed working on real hardware (see
  `PROJECT_STATE.md` and memory `rtsp-poc-vi-dev-attr-crash-fix.md` round
  22), but isn't wired into the RTSP session as a second media track yet.
  Needs: an SDP audio media section in `RtspSession_describe`, a second
  `SmolRTSP_RtpTransport` (own SSRC, payload type 0=PCMU or 8=PCMA, clock
  rate 8000), a second branch in `RtspSession_setup` keyed off the request
  URI (`/audio` vs `/video`), and polling `anyka_audio_get_frame` in the
  per-connection loop in `rtsp_session.c` alongside video. Tracked as
  TaskList item (see task list at time of writing, "Wire audio into RTSP
  as a second media track").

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

- **G.711 A-law vs u-law.** `anyka_audio.c` currently hardcodes
  `ANYKA_AENC_CODEC_G711_A` (codec_type 0x11). The decompile of
  `ak_aenc_open`'s codec dispatch (`FUN_00011ad4` in `libmpi_aenc.so`)
  shows codec_type 0x11 and 0x12 both call the identical
  `_SD_G711_Encode_login(0)` with no visible differentiating argument at
  that call site - which one is actually A-law and which is u-law is
  unresolved from static analysis alone. Determine empirically once RTSP
  delivery exists: play the stream with `ffplay -f alaw ...` vs
  `-f mulaw ...` and listen for which one is undistorted, or byte-compare
  a known-tone capture against reference A-law/u-law encoding tables.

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
- Priority order confirmation: is RTSP audio delivery (task above) or
  2-way talk-back the more valuable next audio milestone? Capture+encode
  alone (current state) is already useful for e.g. audio-triggered
  recording/analysis even without full RTSP delivery.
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
