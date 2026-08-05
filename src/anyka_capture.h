/*
 * Wraps Anyka VI (video input) + VENC (hardware H.264 encoder) into a
 * simple init / get-encoded-frame / deinit API for the RTSP server to
 * consume. See anyka_sdk.h and ../../SDK_API_NOTES.md for what's confirmed
 * vs. inferred about the underlying calls.
 */
#ifndef ANYKA_CAPTURE_H
#define ANYKA_CAPTURE_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    int width;
    int height;
    int fps;
    int bitrate_bps;
} AnykaCaptureConfig;

/* Returns 0 on success, -1 on failure (check stderr for the failing step). */
int anyka_capture_init(const AnykaCaptureConfig *cfg);

/* Starts a background thread that polls ISP luminance and switches between
 * day (color, IR-cut filter in) and night (grayscale, IR-cut filter out,
 * IR LEDs on) modes automatically, using real thresholds/debounce from
 * /etc/config/anyka_cfg.ini. Must be called AFTER anyka_capture_init.
 * Returns 0 on success, -1 if thread creation fails (non-fatal to call
 * without - the camera just stays in whatever mode init left it in). */
int anyka_capture_start_auto_daynight(void);

/*
 * Blocks until the next encoded frame is available (or an error/interval
 * elapses). On success, *data/*size point at Annex-B H.264 bytes (may
 * contain multiple NAL units back to back, separated by start codes) valid
 * until anyka_capture_release_frame is called. *is_keyframe is best-effort
 * (see AnykaVencStream.frame_type caveat in anyka_sdk.h).
 *
 * Returns 0 on success, -1 on error, 1 if no frame was ready (caller should
 * just retry).
 */
int anyka_capture_get_frame(
    uint8_t **data, size_t *size, int *is_keyframe);

/* Must be called after each successful anyka_capture_get_frame before the
 * next call. */
void anyka_capture_release_frame(void);

/* Requests the next frame be a keyframe (IDR) - useful right after a new
 * RTSP client connects, so it doesn't have to wait for the GOP boundary. */
void anyka_capture_request_idr(void);

void anyka_capture_deinit(void);

#endif /* ANYKA_CAPTURE_H */
