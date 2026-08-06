/*
 * Fan-out layer enabling multiple simultaneous RTSP clients.
 *
 * The Anyka SDK wrappers (anyka_capture.c/anyka_audio.c) are singleton,
 * single-current-frame APIs by construction (one g_have_frame-style slot
 * each) - calling anyka_capture_get_frame/anyka_audio_get_frame from more
 * than one thread concurrently is not safe (see their own source comments).
 * So instead of each client thread pulling frames directly from the SDK,
 * exactly ONE background thread (started by media_broadcast_start) does
 * that, and copies each frame out to every currently-registered MediaSink's
 * own small bounded queue. Each client's own thread (rtsp_session.c) only
 * ever touches its own sink - no cross-client synchronization needed there.
 *
 * Queue overflow policy: drop the oldest queued frame to make room for the
 * newest one (bounded memory, prioritizes freshness over completeness for a
 * slow client - acceptable for a live camera feed where an old frame is
 * worthless once a newer one exists).
 */
#ifndef MEDIA_BROADCAST_H
#define MEDIA_BROADCAST_H

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

typedef struct MediaSink MediaSink;

/* Starts the single background producer thread. Call once, after both
 * anyka_capture_init and anyka_audio_init have succeeded. Returns 0 on
 * success, -1 if the thread couldn't be created. */
int media_broadcast_start(void);

/* Registers a new subscriber. wants_video/wants_audio control which of the
 * two streams get copied into this sink (a client that only SETUP'd video
 * shouldn't have audio frames piling up unread). Returns NULL if the
 * registry is full (MAX_MEDIA_SINKS) - caller should just not stream in
 * that case, not treat it as fatal. */
MediaSink *media_sink_register(bool wants_video, bool wants_audio);

/* Removes the sink from the registry and frees it (including any frames
 * still queued). Safe to call even if some pops are still in flight from
 * the calling thread itself (it's the only thread that ever pops its own
 * sink) - just not from a different thread than the one that registered it. */
void media_sink_unregister(MediaSink *sink);

/* Non-blocking pop. Returns 0 and fills *data/*size (and *is_keyframe, if
 * non-NULL) on success - caller must free(*data) when done. Returns 1 if
 * nothing is queued right now (not an error, just try again later). */
int media_sink_pop_video(MediaSink *sink, uint8_t **data, size_t *size, int *is_keyframe);
int media_sink_pop_audio(MediaSink *sink, uint8_t **data, size_t *size);

#endif /* MEDIA_BROADCAST_H */
