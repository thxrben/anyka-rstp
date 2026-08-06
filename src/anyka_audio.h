/*
 * Wraps Anyka AI (audio input/mic) + audio encoder into a simple
 * init/get-encoded-frame/deinit API, mirroring anyka_capture.c's structure
 * for video. See anyka_sdk.h for what's confirmed vs. inferred about the
 * underlying calls.
 *
 * SCOPE (2026-08-06): capture + encode (camera mic -> G.711 bytes), now
 * consumed by rtsp_session.c as a second RTP media track (audio delivery
 * over RTSP - confirmed wired up, see rtsp_session.c's audio_rtp field and
 * send_encoded_audio_frame). Two-way talk-back (playback through the
 * camera's speaker via ak_ao_/ak_adec_ functions) is NOT implemented yet -
 * see BACKLOG.md.
 */
#ifndef ANYKA_AUDIO_H
#define ANYKA_AUDIO_H

#include <stddef.h>
#include <stdint.h>

/* Returns 0 on success, -1 on failure (check stderr for the failing step).
 * Independent of anyka_capture_init - can be called before or after it. */
int anyka_audio_init(void);

/* block_retry: 0 = try once, return immediately (1) if nothing is ready
 * yet - use this from a loop that also has other time-sensitive work to
 * do (e.g. the RTSP per-connection loop, which must keep servicing video
 * frames/requests too). 1 = block briefly (up to ~320ms, see
 * AnykaAudioFrame's comment in anyka_sdk.h) - fine for a dedicated
 * audio-only thread with nothing else to do.
 *
 * On success, *data/*size point at raw G.711 bytes valid until
 * anyka_audio_release_frame is called. Returns 0 on success, -1 on error,
 * 1 if no frame was ready (caller should just retry later). */
int anyka_audio_get_frame(uint8_t **data, size_t *size, int block_retry);

/* Must be called after each successful anyka_audio_get_frame before the
 * next call. */
void anyka_audio_release_frame(void);

void anyka_audio_deinit(void);

/* Starts a background thread that continuously runs the capture->encode
 * loop and logs periodic stats (frame count/size), proving the pipeline
 * works without needing RTSP delivery wired up yet. Must be called AFTER
 * anyka_audio_init. Returns 0 on success, -1 if thread creation fails. */
int anyka_audio_start_test_thread(void);

#endif /* ANYKA_AUDIO_H */
