/*
 * A single-client, video-only, TCP-interleaved RTSP session built on
 * SmolRTSP. POC scope: one client at a time, H.264 video only (no audio,
 * no UDP transport) - see README.md for what's deliberately left out.
 */
#ifndef RTSP_SESSION_H
#define RTSP_SESSION_H

#include "anyka_capture.h"

/*
 * Handles one already-accept()ed client connection end to end (reads
 * requests, dispatches them, streams video after PLAY, returns when the
 * client disconnects or sends TEARDOWN). Blocking; call from its own
 * thread/process per client if you want concurrent clients later - the
 * POC handles one at a time by construction.
 */
void rtsp_handle_client(int client_fd, const AnykaCaptureConfig *capture_cfg);

#endif /* RTSP_SESSION_H */
