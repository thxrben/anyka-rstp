/*
 * On-screen timestamp overlay, mirroring anyka_ipc's own clock-overlay
 * feature (see anyka_sdk.h's OSD section and ../docs/osd_overlay.md).
 * Uses libapp_osd_ex.so/libmpi_osd.so - the ISP/VI hardware burns the
 * text into every captured frame automatically once drawn, so this only
 * needs to redraw once per second (when the displayed second changes),
 * not per video frame.
 */
#ifndef ANYKA_OSD_H
#define ANYKA_OSD_H

/* Initializes the OSD subsystem and creates a text region in the
 * top-left corner of the main video channel. Must be called after
 * anyka_capture_init (needs the VI channel already configured - see
 * ak_osd_ex_get_max_rect's dependency on ak_vi_get_chn_attr). Returns 0
 * on success, -1 on failure (non-fatal to the caller - video keeps
 * working either way, just without the overlay). */
int anyka_osd_init(void);

/* Starts a background thread that redraws the current date/time into
 * the OSD region once per second. Must be called after a successful
 * anyka_osd_init. Returns 0 on success, -1 on failure. */
int anyka_osd_start_clock(void);

void anyka_osd_deinit(void);

#endif /* ANYKA_OSD_H */
