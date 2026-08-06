/*
 * A TCP-interleaved RTSP session built on SmolRTSP, video (H.264) + audio
 * (G.711 A-law) - see README.md for what's deliberately left out (no UDP
 * transport, no talk-back/RECORD).
 */
#ifndef RTSP_SESSION_H
#define RTSP_SESSION_H

#include "anyka_capture.h"

/*
 * Handles one already-accept()ed client connection end to end (reads
 * requests, dispatches them, streams video/audio after PLAY, returns when
 * the client disconnects or the connection errors out). Blocking - meant to
 * be called from its own thread per client (see main.c's client_thread_main)
 * so multiple clients can stream concurrently; frame delivery itself goes
 * through media_broadcast.c's per-client queues, not directly through the
 * (single-current-frame, not thread-safe) SDK wrapper calls.
 */
void rtsp_handle_client(int client_fd, const AnykaCaptureConfig *capture_cfg);

#endif /* RTSP_SESSION_H */
