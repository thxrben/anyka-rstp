/*
 * Wraps Anyka AI (audio input/mic) + audio encoder into a simple
 * init/get-encoded-frame/deinit API, mirroring anyka_capture.c's structure
 * for video. See anyka_sdk.h for what's confirmed vs. inferred about the
 * underlying calls.
 *
 * SCOPE (2026-08-06): this covers capture + encode only (camera mic ->
 * G.711 bytes) - a standalone, independently testable pipeline. It is NOT
 * yet wired into the RTSP session as a second media track (no SDP audio
 * section, no RTP audio transport) - see PROJECT_STATE.md/backlog for that
 * follow-up. Two-way talk-back (playback through the camera's speaker via
 * ak_ao_/ak_adec_ functions) is also not implemented yet - same backlog.
 */
#ifndef ANYKA_AUDIO_H
#define ANYKA_AUDIO_H

#include <stddef.h>
#include <stdint.h>

/* Returns 0 on success, -1 on failure (check stderr for the failing step).
 * Independent of anyka_capture_init - can be called before or after it. */
int anyka_audio_init(void);

/* Blocks briefly (up to ~320ms, see AnykaAudioFrame's block_retry comment
 * in anyka_sdk.h) for the next encoded audio frame. On success, *data/*size
 * point at raw G.711 bytes valid until anyka_audio_release_frame is
 * called. Returns 0 on success, -1 on error, 1 if no frame was ready
 * (caller should just retry). */
int anyka_audio_get_frame(uint8_t **data, size_t *size);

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
