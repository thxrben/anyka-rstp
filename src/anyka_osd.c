#include "anyka_osd.h"
#include "anyka_sdk.h"

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

/* Matches anyka_capture.c's ANYKA_VI_CHN (the main/high-res stream this
 * project actually delivers - the sub-channel exists only to satisfy
 * ak_vi_enable_dev's pairing requirement, never read from, not worth
 * overlaying). */
#define OSD_CHANNEL 0
/* anyka_ipc's own clock overlay uses rect_id=1, not 0 - mirrored here,
 * see anyka_sdk.h's comment on ak_osd_ex_set_rect for why. */
#define OSD_RECT_ID 1
#define OSD_FONT_SIZE 16
#define OSD_FONT_PATH "/usr/local/ak_font_16.bin"
#define OSD_MARGIN_X 8
#define OSD_MARGIN_Y 8
/* Wide/tall enough for "YYYY-MM-DD HH:MM:SS" (19 chars) at a 16px font,
 * with margin - not derived from a confirmed real-firmware value, just
 * generously sized for this specific string. 240 was tried first and
 * confirmed too narrow on real hardware (text visibly clipped after
 * ~9 characters) - the font renders wider per character than assumed;
 * widened with margin to spare rather than measuring exactly. */
#define OSD_RECT_WIDTH 520
/* 28 (first working attempt) was confirmed clipped at the bottom on real
 * hardware - the font's actual rendered glyph height (descenders/line
 * height) needs more room than a naive ~1.75x the 16px font size
 * suggested, matching the same "generous margin, verify visually,
 * widen again if needed" pattern already used for OSD_RECT_WIDTH above. */
#define OSD_RECT_HEIGHT 44

static int g_osd_ready = 0;
static int g_clock_active = 0;

int anyka_osd_init(void) {
    /* Required before any ak_osd_ex_set_rect call - see its comment in
     * anyka_sdk.h. Missing this call was the real cause of an earlier
     * real-hardware failure (every set_rect call fails with a fixed
     * "OSD is not init" status regardless of arguments until this runs). */
    if (ak_osd_ex_init() != 0) {
        fprintf(stderr, "anyka_osd: ak_osd_ex_init failed\n");
        return -1;
    }

    if (ak_osd_ex_set_font_file(OSD_FONT_SIZE, OSD_FONT_PATH) != 0) {
        fprintf(stderr, "anyka_osd: set_font_file(%s) failed\n", OSD_FONT_PATH);
        return -1;
    }

    unsigned int max_w = 0, max_h = 0;
    if (ak_osd_ex_get_max_rect(OSD_CHANNEL, &max_w, &max_h) != 0) {
        fprintf(stderr, "anyka_osd: get_max_rect failed\n");
        return -1;
    }
    fprintf(stderr, "anyka_osd: channel %d max OSD canvas %ux%u\n", OSD_CHANNEL, max_w, max_h);

    if (ak_osd_ex_set_rect(OSD_CHANNEL, OSD_RECT_ID, OSD_MARGIN_X, OSD_MARGIN_Y, OSD_RECT_WIDTH,
                            OSD_RECT_HEIGHT) != 0) {
        fprintf(stderr, "anyka_osd: set_rect failed\n");
        return -1;
    }

    g_osd_ready = 1;
    fprintf(stderr, "anyka_osd: initialized, rect at (%d,%d) %dx%d\n", OSD_MARGIN_X, OSD_MARGIN_Y,
            OSD_RECT_WIDTH, OSD_RECT_HEIGHT);
    return 0;
}

/* Converts an ASCII string to UTF-16LE (zero-extend each byte) - see
 * ak_osd_ex_draw_str's comment in anyka_sdk.h for why this is a correct
 * encoding for the plain-ASCII subset (digits/':'/'-'/' ') this project
 * actually draws. */
static size_t ascii_to_utf16le(const char *ascii, uint16_t *out, size_t out_cap) {
    size_t n = 0;
    while (ascii[n] != '\0' && n < out_cap) {
        out[n] = (uint16_t)(unsigned char)ascii[n];
        n++;
    }
    return n;
}

static void *clock_thread(void *arg) {
    (void)arg;
    fprintf(stderr, "anyka_osd: clock thread started\n");
    int fail_count = 0;
    while (g_clock_active) {
        time_t t = time(NULL);
        struct tm tm_local;
        localtime_r(&t, &tm_local);
        char text[32];
        strftime(text, sizeof(text), "%Y-%m-%d %H:%M:%S", &tm_local);

        uint16_t wide[32];
        size_t len = ascii_to_utf16le(text, wide, 32);

        if (ak_osd_ex_draw_str(OSD_CHANNEL, OSD_RECT_ID, 0, 0, wide, (unsigned int)len) != 0) {
            fail_count++;
            if (fail_count <= 5 || fail_count % 100 == 0) {
                fprintf(stderr, "anyka_osd: draw_str failed (fail #%d)\n", fail_count);
            }
        }

        struct timespec ts = {1, 0};
        nanosleep(&ts, NULL);
    }
    fprintf(stderr, "anyka_osd: clock thread exiting\n");
    return NULL;
}

int anyka_osd_start_clock(void) {
    if (!g_osd_ready) {
        fprintf(stderr, "anyka_osd: start_clock called before successful init\n");
        return -1;
    }
    if (g_clock_active) {
        return 0;
    }
    g_clock_active = 1;
    pthread_t tid;
    if (pthread_create(&tid, NULL, clock_thread, NULL) != 0) {
        fprintf(stderr, "anyka_osd: failed to create clock thread\n");
        g_clock_active = 0;
        return -1;
    }
    pthread_detach(tid);
    return 0;
}

void anyka_osd_deinit(void) {
    g_clock_active = 0;
}
