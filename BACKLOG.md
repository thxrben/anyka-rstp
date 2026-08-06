# Backlog / deferred work / open questions

Written during an autonomous session (2026-08-06, session id
`a4cc0a93-6225-4298-8764-e838bdbb734f`) per explicit user instruction: track
deferred features and open questions here instead of asking synchronously,
since the user was away and unable to answer in real time.

## Completed since this file was first written

- **SD-card config file, NTP sync, real ONVIF auth - DONE (2026-08-06).**
  Added `src/anyka_config.c`/`.h`: reads `/mnt/device_config.env` (plain
  `KEY=value`, shared with `../update.nor.sh`, which now also sources it
  for WiFi/autostart settings) for `NTP_SERVER`/`ONVIF_USER`/
  `ONVIF_PASSWORD`. `prepare_sd_card.sh` now prompts for all of these and
  generates the file. NTP sync shells out to on-device `ntpd -q` at
  startup (real fix for the no-RTC-battery clock, previously a manual
  `date -s` workaround). ONVIF auth (`src/onvif_auth.c`, new) implements
  real WS-Security UsernameToken/PasswordDigest verification (from-scratch
  SHA1+base64, verified against standard test vectors) - gated on
  `ONVIF_USER` being set, open-access by default otherwise. See
  `docs/device_config.md` for full details, including a real bug (a tag-name
  substring collision that silently rejected ALL credentials, correct or
  not) caught and fixed via the same schema-validating client test suite
  used for the earlier Frigate ONVIF fix. NTP itself not yet tested
  end-to-end (no NTP server address available yet - user offered one).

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

- **Multi-client RTSP support** - DONE (2026-08-06), capped at 4
  concurrent streams per explicit user request. `main.c`'s accept loop
  now spawns a detached thread per client instead of blocking; a new
  single producer thread (`media_broadcast.c`) pulls frames from the
  SDK once and fans copies out to each client's own bounded queue,
  since the SDK wrappers themselves are not safe for concurrent
  callers. Verified end-to-end on real hardware: 4 simultaneous
  `ffmpeg` clients streamed without errors, a 5th got a clean 503
  rejection.

- **Minimal ONVIF layer** - DONE (2026-08-06). Added `src/ws_discovery.c`
  (WS-Discovery Probe/ProbeMatch over UDP multicast) and
  `src/onvif_server.c` (SOAP over HTTP on port 8080: device info,
  capabilities, media profile/stream URI, PTZ status/move/stop).
  Deliberately not spec-compliant - substring-matched SOAP dispatch, only
  the operations a basic client needs. Verified end-to-end on real
  hardware (WS-Discovery round-trip + all SOAP operations tested via
  curl/a raw multicast probe, zero errors). See `src/onvif_server.h` for
  the exact operation list.

- **Frigate ONVIF init failure - FIXED (2026-08-06).** Frigate reported
  "ONVIF initialization failed" and showed no PTZ buttons against the
  ONVIF layer above. Root-caused two real bugs by combining a Ghidra
  decompile of `anyka_ipc`'s own (proven Frigate-working) SOAP responses
  with a genuine schema-validating client test (`onvif-zeep`, same
  library family Frigate uses - see `test/onvif_compliance_test.py` and
  `docs/onvif_compliance_testing.md`): `GetProfiles` never embedded a
  `PTZConfiguration` (so a client checking for PTZ support on the
  profile saw none), and `GetConfigurationOptions`/`GetNodes`/`GetNode`
  were entirely unimplemented (real clients call these during PTZ init).
  Both fixed; also found and fixed a subtler bug the schema-validating
  test alone caught - see `docs/onvif_compliance_testing.md`'s "Lesson"
  for the full story (a real ONVIF schema element name that looks like a
  typo but isn't). All 12 steps of a full Frigate-style PTZ init sequence
  now pass against the live server with zero schema errors. **Not yet
  re-confirmed against Frigate itself** (user was away) - confidence
  comes from the schema-validating client test being the same library
  family, not a live Frigate re-test.

- **PTZ clamp removed, real ContinuousMove semantics** - DONE (2026-08-06)
  per explicit user request ("you can turn off clamping"). The hard
  step-count cap on `anyka_ptz_move_relative` is gone (caller's own
  responsibility now). Added `anyka_ptz_move_continuous` for real ONVIF
  ContinuousMove semantics (drive toward a far target until the client's
  own Stop call halts it, matching press-and-hold PTZ button behavior)
  - previously mapped to a single tiny nudge regardless of how long a
  button was held, which likely felt non-functional even before the
  Frigate init bug above was found.

- **PTZ motor control - read-only research completed further, plus a live
  MOVE test** - PARTIALLY DONE (2026-08-06). Added `src/anyka_ptz.c`/`.h`
  (safe, hard-capped relative-move API) and a standalone `ptz_test` CLI.
  A follow-up Ghidra research pass fully traced the `_calibrated` flag
  (see `docs/ptz_test_findings.md` for the full writeup) - confirmed
  normal calibration is a no-op, but the fallback path is a blind
  full-range sweep with no position feedback, and the move-issuing
  functions have zero software range clamp. **A live MOVE test was run**
  (user explicitly authorized unsupervised live testing) - the real
  `ak_motor` kernel driver accepted MOVE ioctls without error but
  produced no observable movement or kernel log output, most likely
  because it requires its own INIT ioctl (never sent this boot, since
  `anyka_ipc` isn't running) before honoring moves. Real PTZ movement is
  still NOT confirmed working end-to-end - see `docs/ptz_test_findings.md`
  for the full test log and why replicating the INIT ioctl was
  deliberately not attempted (missing steps-per-degree constant).

- **PTZ wobble + inverted pan direction - FIXED (2026-08-06).** User
  reported wobbly/jittery motion and backwards left/right after the
  Frigate ONVIF fix started working. Root cause: `anyka_ptz_move_continuous`
  unconditionally stopped and re-issued MOVE on every ONVIF `ContinuousMove`
  call, but clients resend it repeatedly during one held button-press -
  each resend was restarting the motor. Now tracks the in-flight direction
  per axis and no-ops a repeated same-direction call. Pan direction fixed
  via a per-axis sign correction in `anyka_ptz.c` (pan flipped, tilt
  unchanged). Also removed the PTZ step-count cap entirely per explicit
  user request ("you can turn off clamping").

- **OSD timestamp overlay - DONE (2026-08-06).** Added `src/anyka_osd.c`/
  `.h`, wrapping `libapp_osd_ex.so`'s text-rendering API
  (reverse-engineered from `anyka_ipc`'s own `osd_thread` via Ghidra).
  Renders the current date/time in the top-left corner, hardware-
  composited (no per-frame cost, redrawn once/second). Verified visually
  on real hardware via a captured frame - correct, unclipped timestamp.
  Camera clock is also now synced from the dev machine at deploy time
  (no RTC battery, otherwise stuck at 1980-01-01 every boot).

- **Purple/washed-out daytime tint - FIXED (2026-08-06).** Root-caused via
  Ghidra decompile of `anyka_ipc`'s real `set_video_day_night`: which
  `ircut_switch()` GPIO state means "day" is driven by a config value
  (`camera:day_ctrl` in `anyka_cfg.ini`), not a fixed constant - this
  project had hardcoded day=0/night=1 without ever reading it. This
  device's actual `day_ctrl=3` resolves to the OPPOSITE polarity
  (day=1/night=0) - meaning every previous run was driving the IR-cut
  relay into the night (filter-out, IR-passing) position while believing
  it was in day mode. Fixed by replicating the real firmware's exact
  resolution formula at startup. Verified visually - a comparison frame
  showed unmistakable purple tint before, correct color after (e.g. a
  green plant rendered as visibly purple/violet before this fix).

- **Blocky video during PTZ panning - TUNED, not empirically re-verified
  (2026-08-06).** Raised the encoder's `minqp` floor (20→30) and `goplen`
  (fps*2→60) based on a Ghidra comparison against the real device's own
  encoder config (`minqp=38` at a much lower bitrate target, `smart_mode=0`
  confirmed on both sides - no hidden motion-adaptive feature exists in
  either firmware). The real firmware's much higher QP floor narrows the
  gap between static- and motion-scene quality, which should make a
  panning transition look less visually jarring. Not empirically verified
  during a real pan - automated ONVIF `ContinuousMove` calls issued during
  this session did not produce observable physical movement in captured
  test footage (the framing changes actually observed in other frames
  during this session came from the user's own manual Frigate PTZ testing
  between test windows, not this project's own scripted calls) - needs
  real-world confirmation next time PTZ movement is confirmed working
  during active use.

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

- **Full ONVIF spec compliance** (authentication/WS-Security, full WSDL
  operation surface, real XML parsing instead of substring matching).
  The minimal layer added this session (see above) is deliberately not
  this - see `src/onvif_server.h` for exactly what's covered.

- **PTZ real movement** - the driver-level INIT step (steps-per-degree
  conversion factor, `max_range` in driver units) is still not confirmed
  - see `docs/ptz_test_findings.md`. Either run `anyka_ipc` first (so it
  performs its own correctly-parameterized INIT) or resolve the missing
  conversion factor through further reverse-engineering.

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
