#include "anyka_capture.h"
#include "anyka_sdk.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>   /* nanosleep, time */
#include <sys/time.h> /* gettimeofday */

/* dev_id 0 = the only sensor on this board; chn 0 = main/high-res channel
 * (see SDK_API_NOTES.md - chn addressing is 0-3 normal, 0x10/0x11 special). */
#define ANYKA_VI_DEV 0
#define ANYKA_VI_CHN 0

/* ak_vi_enable_dev hard-requires BOTH chn (dev*2) and chn (dev*2+1) to be
 * registered before it will succeed - confirmed from its decompile: it
 * walks the registered-channel list expecting exactly a main+sub pair per
 * device and fails "Channel is not existed!" if either is missing,
 * regardless of whether the app actually wants the sub stream. This POC
 * never reads from it - it's registered only to satisfy that check, with
 * the small resolution matching AnykaViDevAttr.res2_width/height above. */
#define ANYKA_VI_SUBCHN 1

/* Written by /usr/sbin/sensor_driver_install.sh at boot (main.sh runs it
 * unconditionally, long before this POC ever gets a chance to run) - the
 * full path to the matched ISP *.conf file for the detected sensor. See
 * ak_vi_load_sensor_cfg's comment in anyka_sdk.h. */
#define ANYKA_ISP_CFG_PATH_FILE "/tmp/isptmp.txt"

/* Reads the single-line path out of ANYKA_ISP_CFG_PATH_FILE into path_out
 * (path_out_size bytes). Returns 0 on success, -1 on any failure. */
static int read_isp_cfg_path(char *path_out, size_t path_out_size) {
    FILE *f = fopen(ANYKA_ISP_CFG_PATH_FILE, "r");
    if (!f) {
        fprintf(stderr, "anyka_capture: cannot open %s (has sensor_driver_install.sh run yet?)\n",
                ANYKA_ISP_CFG_PATH_FILE);
        return -1;
    }
    char *line = fgets(path_out, (int)path_out_size, f);
    fclose(f);
    if (!line) {
        fprintf(stderr, "anyka_capture: %s is empty\n", ANYKA_ISP_CFG_PATH_FILE);
        return -1;
    }
    size_t len = strlen(path_out);
    while (len > 0 && (path_out[len - 1] == '\n' || path_out[len - 1] == '\r')) {
        path_out[--len] = '\0';
    }
    if (len == 0) {
        fprintf(stderr, "anyka_capture: %s is empty\n", ANYKA_ISP_CFG_PATH_FILE);
        return -1;
    }
    return 0;
}

static int g_vi_open = 0;
static int g_venc_handle = -1;
static AnykaViFrame g_cur_vi_frame;
static int g_have_vi_frame = 0;
static AnykaVencStream g_cur_stream;
static int g_have_stream = 0;
static int g_frame_width = 0;
static int g_frame_height = 0;

/* Day/night automation, take two (2026-08-06) - see anyka_sdk.h for the
 * corrected, readelf-verified SDK call signatures. Two real bugs sank the
 * first attempt: a 184-byte stack buffer overflow in the AWB-stat
 * snapshot, and a call bound to the wrong function entirely
 * (ak_vpss_set_wb_type instead of the real ak_vi_switch_mode). Both are
 * fixed here, and this round adds an explicit mutex around every VI/VENC
 * SDK call reachable from more than one thread - the SDK's own per-handle
 * mutexes (confirmed via decompile) do NOT cover cross-function
 * consistency (e.g. ak_venc_encode_frame and ak_venc_set_attr lock
 * DIFFERENT offsets within the same handle struct), so nothing stops them
 * racing against each other except our own external serialization. */
static pthread_mutex_t g_sdk_mutex = PTHREAD_MUTEX_INITIALIZER;

/* GPIO IDs confirmed against this exact device: 42/81 (IR-cut relay A/B)
 * come directly from /etc/config/anyka_cfg.ini's [autoir]
 * ircut_a_gpio_id/ircut_b_gpio_id (not guessed). 5 (IR LED) was found
 * empirically on real hardware (2026-08-05) since neither the vendor's
 * /sys/user-gpio/ir_led sysfs path nor the devicetree leds/ircut nodes
 * exist/have data on this board - see the git history for how. */
#define GPIO_IRCUT_A 42
#define GPIO_IRCUT_B 81
#define GPIO_IR_LED 5

/* Threshold VALUES: originally taken from /etc/config/anyka_cfg.ini's
 * [autoir] section (day_min=1200/night_max=800), but retuned 2026-08-06
 * (third pass) per explicit user request to LUMI_NIGHT_THRESHOLD=5000 -
 * the ini's 1200 was triggering "night" too early/eagerly relative to what
 * actually felt dark to the user in practice on this specific camera's
 * placement/lighting. DAY_THRESHOLD kept proportionally below it (4000)
 * for a real hysteresis gap, rather than crowding both thresholds right
 * next to 5000.
 *
 * DIRECTION corrected 2026-08-06 (second pass): ak_vpss_get_cur_lumi's
 * value is INVERTED relative to normal "luminance" semantics - it goes UP
 * as the scene gets DARKER, not brighter. Confirmed directly by the user
 * on real hardware: lights OFF (dark) -> lumi ~16000, lights ON (bright)
 * -> lumi ~400. This tracks with isp_get_cur_lum_factor's own decompile
 * (libplat_vpss.so 0x1f1e0): it derives its return value from AE
 * exposure-TIME statistics (get_aestat/AK_ISP_get_ae_run_info), and a
 * darker scene needs a LONGER exposure - so a larger "lum_factor" number
 * more likely reflects more exposure/gain being applied, not more light
 * hitting the sensor. The [autoir] names ("day_min"/"night_max") assume
 * normal brightness-like semantics and are misleading here once you
 * account for the inversion - the comparison direction below is what
 * actually matters, not the ini field names. */
#define LUMI_NIGHT_THRESHOLD 5000 /* lumi ABOVE this -> dark -> night */
#define LUMI_DAY_THRESHOLD   4000 /* lumi BELOW this -> bright -> day */
#define LUMI_POLL_MS 2000
/* [autoir]'s lock_time=1800000 (30 minutes) is the real firmware's own
 * debounce, presumably tuned for a deployed product avoiding visible
 * flicker/relay wear over long unattended operation - way too slow for
 * active testing/development. Shortened to 5s per explicit user request
 * (2026-08-06); revisit if real-world flapping near the threshold becomes
 * a problem. */
#define MIN_SWITCH_INTERVAL_S 5

static int g_is_night = -1; /* -1 = uninitialized, 0 = day, 1 = night */
static time_t g_last_switch = 0;
static int g_daynight_active = 0;

#define ANYKA_CFG_INI_PATH "/etc/config/anyka_cfg.ini"

/* Which ircut_switch() state value means "day" is CONFIG-DRIVEN on the
 * real firmware, not a fixed constant - found 2026-08-06 while
 * investigating a purple/IR-contaminated daytime tint. Decompiled
 * set_video_day_night (anyka_ipc 0x35970):
 *   uVar3 = ((camera:day_ctrl - 1) > 1U) ? 1 : 0   (unsigned comparison,
 *   so a missing/default day_ctrl of -1 wraps to a huge unsigned value,
 *   giving uVar3=1 - matches the real firmware's own default behavior)
 *   day mode calls ircut_switch_gpio(uVar3), night calls
 *   ircut_switch_gpio(1-uVar3).
 * This project previously hardcoded day=0/night=1 without ever reading
 * day_ctrl. Confirmed on this exact device: day_ctrl=3 -> uVar3=1 - the
 * OPPOSITE polarity from that hardcoded assumption. That means every
 * previous run of this project was driving the IR-cut relay into the
 * NIGHT (filter-out, IR-passing) position while believing it was in DAY
 * mode - a direct, sufficient explanation for the reported tint, no
 * color-correction feature or ISP tuning gap needed to explain it. */
static int read_day_ircut_state(void) {
    int day_ctrl = -1;
    FILE *f = fopen(ANYKA_CFG_INI_PATH, "r");
    if (f) {
        char line[128];
        while (fgets(line, sizeof(line), f)) {
            int value;
            if (sscanf(line, " day_ctrl = %d", &value) == 1 ||
                sscanf(line, " day_ctrl=%d", &value) == 1) {
                day_ctrl = value;
                break;
            }
        }
        fclose(f);
    } else {
        fprintf(stderr, "anyka_capture: could not open %s for day_ctrl, defaulting to -1\n",
                ANYKA_CFG_INI_PATH);
    }
    unsigned int diff = (unsigned int)(day_ctrl - 1);
    int day_state = (diff > 1U) ? 1 : 0;
    fprintf(stderr, "anyka_capture: day_ctrl=%d -> resolved day ircut state=%d (night=%d)\n",
            day_ctrl, day_state, 1 - day_state);
    return day_state;
}

/* Resolved once at init via read_day_ircut_state() - see its comment.
 * ircut_switch(g_day_ircut_state) = day, ircut_switch(1 -
 * g_day_ircut_state) = night. Defaults to 1 (this device's actual
 * resolved value) until anyka_capture_init runs, so any use before init
 * still matches this device rather than the old wrong hardcoded 0. */
static int g_day_ircut_state = 1;

/* Pulses the IR-cut dual-coil latching relay. `state` here is whatever
 * value the caller (day/night polarity logic - see day_ctrl_polarity())
 * has already resolved for the desired mode - this function itself has
 * no opinion on which value means "day" vs "night".
 *
 * Re-verified 2026-08-06 against a fresh, byte-counted decompile of the
 * real ircut_switch_gpio (0x2f814, exactly THREE 200ms sleeps): this
 * sequence was already correct - a STAGGERED assertion (pin A alone for
 * one full 200ms window, THEN pin B joins for a second 200ms window with
 * A still held, only then both released), not a simultaneous "set both
 * at once" pulse. No change needed here. The actual root cause under
 * investigation for the purple/IR-contaminated daytime tint turned out
 * to be day/night POLARITY (see day_ctrl_polarity() below), not this
 * sequence. GPIOs must already be exported/configured (see
 * anyka_capture_init) before this is called. */
static void ircut_switch(int state) {
    char cmd[128];
    snprintf(cmd, sizeof(cmd), "echo 0 > /sys/class/gpio/gpio%d/value", GPIO_IRCUT_A); system(cmd);
    snprintf(cmd, sizeof(cmd), "echo 0 > /sys/class/gpio/gpio%d/value", GPIO_IRCUT_B); system(cmd);
    { struct timespec ts = { 0, 200000000L }; nanosleep(&ts, NULL); }
    snprintf(cmd, sizeof(cmd), "echo %d > /sys/class/gpio/gpio%d/value", state, GPIO_IRCUT_A); system(cmd);
    { struct timespec ts = { 0, 200000000L }; nanosleep(&ts, NULL); }
    snprintf(cmd, sizeof(cmd), "echo %d > /sys/class/gpio/gpio%d/value", 1 - state, GPIO_IRCUT_B); system(cmd);
    { struct timespec ts = { 0, 200000000L }; nanosleep(&ts, NULL); }
    snprintf(cmd, sizeof(cmd), "echo 0 > /sys/class/gpio/gpio%d/value", GPIO_IRCUT_A); system(cmd);
    snprintf(cmd, sizeof(cmd), "echo 0 > /sys/class/gpio/gpio%d/value", GPIO_IRCUT_B); system(cmd);
}

/* IR LED illuminator, gpio5 (empirically confirmed - see above). on=1
 * lights it for night vision, on=0 turns it off. DO NOT extend this
 * pattern to gpio65 - confirmed on real hardware to crash the whole
 * camera when written to (2026-08-05), purpose unknown. */
static void ir_led_set(int on) {
    char cmd[128];
    snprintf(cmd, sizeof(cmd), "echo %d > /sys/class/gpio/gpio%d/value", on ? 1 : 0, GPIO_IR_LED);
    system(cmd);
}

/* Toggles the encoder's chroma_mode live via get_attr -> modify -> set_attr,
 * without closing/reopening the encoder (confirmed safe from
 * ak_venc_set_attr's own decompile: it only rejects DYNAMIC changes to
 * enc_out_type/width-height/profile, not chroma_mode - and ak_venc_get_attr
 * round-trips chroma_mode correctly, confirmed field-by-field against its
 * own decompile). Must be called with g_sdk_mutex already held. */
static void set_encoder_chroma_mode_locked(int color) {
    if (g_venc_handle < 0) {
        return;
    }
    AnykaEncodeParam attr;
    memset(&attr, 0, sizeof(attr));
    if (ak_venc_get_attr((unsigned int)g_venc_handle, &attr) != 0) {
        fprintf(stderr, "anyka_capture: ak_venc_get_attr failed (chroma switch)\n");
        return;
    }
    attr.chroma_mode = (uint32_t)(color ? 1 : 0);
    if (ak_venc_set_attr((unsigned int)g_venc_handle, &attr) != 0) {
        fprintf(stderr, "anyka_capture: ak_venc_set_attr failed (chroma switch)\n");
    }
}

/* Snapshots the current (daytime, presumably auto-converged) AWB gains and
 * pins them as fixed manual gains - matches anyka_ipc's set_video_day_night
 * night-mode branch exactly. Auto AWB doesn't work meaningfully under
 * monochrome/IR illumination, so the real firmware freezes the last known-
 * good daylight gains rather than letting it drift. Must be called with
 * g_sdk_mutex already held, BEFORE ak_vi_switch_mode(..., NIGHT). */
static void freeze_night_wb_locked(void) {
    uint8_t awb_stat[ANYKA_AWB_STAT_INFO_SIZE];
    memset(awb_stat, 0, sizeof(awb_stat));
    if (ak_vpss_get_awb_stat_info(ANYKA_VI_DEV, awb_stat) != 0) {
        fprintf(stderr, "anyka_capture: ak_vpss_get_awb_stat_info failed\n");
        return;
    }
    AnykaMwbAttr mwb;
    memcpy(&mwb, awb_stat, sizeof(mwb));
    if (ak_vpss_set_mwb_attr(ANYKA_VI_DEV, &mwb) != 0) {
        fprintf(stderr, "anyka_capture: ak_vpss_set_mwb_attr failed\n");
    }
}

static void set_night_mode(void) {
    fprintf(stderr, "anyka_capture: switching to NIGHT mode\n");
    pthread_mutex_lock(&g_sdk_mutex);
    freeze_night_wb_locked();
    if (ak_vi_switch_mode(ANYKA_VI_DEV, ANYKA_ISP_MODE_NIGHT) != 0) {
        fprintf(stderr, "anyka_capture: ak_vi_switch_mode(NIGHT) failed\n");
    }
    set_encoder_chroma_mode_locked(0);
    pthread_mutex_unlock(&g_sdk_mutex);

    ircut_switch(1 - g_day_ircut_state);
    ir_led_set(1);

    g_is_night = 1;
    g_last_switch = time(NULL);
}

static void set_day_mode(void) {
    fprintf(stderr, "anyka_capture: switching to DAY mode\n");

    ir_led_set(0);
    ircut_switch(g_day_ircut_state);

    pthread_mutex_lock(&g_sdk_mutex);
    if (ak_vi_switch_mode(ANYKA_VI_DEV, ANYKA_ISP_MODE_DAY) != 0) {
        fprintf(stderr, "anyka_capture: ak_vi_switch_mode(DAY) failed\n");
    }
    set_encoder_chroma_mode_locked(1);
    pthread_mutex_unlock(&g_sdk_mutex);

    g_is_night = 0;
    g_last_switch = time(NULL);
}

static void *daynight_thread(void *arg) {
    (void)arg;
    fprintf(stderr, "anyka_capture: day/night monitor started\n");
    int status_counter = 0;
    while (g_daynight_active) {
        int lumi = -1;
        pthread_mutex_lock(&g_sdk_mutex);
        int lumi_ret = ak_vpss_get_cur_lumi(ANYKA_VI_DEV, &lumi);
        pthread_mutex_unlock(&g_sdk_mutex);

        if (lumi_ret == 0 && lumi >= 0) {
            int should_be_night;
            if (lumi >= LUMI_DAY_THRESHOLD && lumi <= LUMI_NIGHT_THRESHOLD) {
                /* Hysteresis zone: stay in whatever mode we're already in. */
                should_be_night = (g_is_night == 1);
            } else {
                should_be_night = (lumi > LUMI_NIGHT_THRESHOLD);
            }

            if (g_is_night == -1) {
                fprintf(stderr, "  [ir] lumi=%d -> initial sync: %s\n",
                        lumi, should_be_night ? "NIGHT" : "DAY");
                if (should_be_night) set_night_mode(); else set_day_mode();
            } else if (should_be_night != (g_is_night == 1)) {
                time_t now = time(NULL);
                int since_last = (int)(now - g_last_switch);
                if (since_last >= MIN_SWITCH_INTERVAL_S) {
                    if (should_be_night) set_night_mode(); else set_day_mode();
                } else {
                    fprintf(stderr, "  [ir] lumi=%d -> want %s but debounced (%ds < %ds)\n",
                            lumi, should_be_night ? "NIGHT" : "DAY",
                            since_last, MIN_SWITCH_INTERVAL_S);
                }
            }

            status_counter++;
            if (status_counter % 3 == 0) {
                fprintf(stderr, "  [ir] lumi=%d  mode=%s  ircut=%s  irled=%s\n",
                        lumi, (g_is_night == 1) ? "NIGHT" : "DAY",
                        (g_is_night == 1) ? "out" : "in",
                        (g_is_night == 1) ? "on" : "off");
            }
        }

        for (int i = 0; i < LUMI_POLL_MS / 100 && g_daynight_active; i++) {
            struct timespec ts = { 0, 100000000L };
            nanosleep(&ts, NULL);
        }
    }
    return NULL;
}

int anyka_capture_start_auto_daynight(void) {
    if (g_daynight_active) {
        return 0;
    }
    g_daynight_active = 1;
    pthread_t tid;
    if (pthread_create(&tid, NULL, daynight_thread, NULL) != 0) {
        fprintf(stderr, "anyka_capture: failed to create day/night thread\n");
        g_daynight_active = 0;
        return -1;
    }
    pthread_detach(tid);
    return 0;
}

int anyka_capture_init(const AnykaCaptureConfig *cfg) {
    memset(&g_cur_vi_frame, 0, sizeof(g_cur_vi_frame));
    memset(&g_cur_stream, 0, sizeof(g_cur_stream));
    g_frame_width = cfg->width;
    g_frame_height = cfg->height;

    /* Must happen before anything that can trigger a DMA allocation (see
     * ak_mem_init's comment in anyka_sdk.h) - in particular ak_vi_set_dev_attr
     * below, which is what actually crashed twice from this being missing. */
    static int mem_inited = 0;
    if (!mem_inited) {
        if (ak_mem_init(0, 0) != 0) {
            fprintf(stderr, "anyka_capture: ak_mem_init failed\n");
            return -1;
        }
        mem_inited = 1;
    }

    if (ak_vi_open(ANYKA_VI_DEV) != 0) {
        fprintf(stderr, "anyka_capture: ak_vi_open failed\n");
        return -1;
    }
    g_vi_open = 1;

    /* Mirrors anyka_ipc's start_ipc_app sequence (load sensor ISP config ->
     * query native sensor resolution -> set full-frame crop) before
     * touching any channel - confirmed via its own device log. This alone
     * was NOT enough to make ak_vi_set_chn_attr succeed (confirmed on real
     * hardware): the max-resolution bounds it checks against live in the
     * VI device struct itself and are only ever written by ak_vi_set_dev_attr
     * (see below and its struct comment in anyka_sdk.h), not by anything in
     * this sequence. */
    char isp_cfg_path[256];
    if (read_isp_cfg_path(isp_cfg_path, sizeof(isp_cfg_path)) != 0) {
        goto fail;
    }
    if (ak_vi_load_sensor_cfg(ANYKA_VI_DEV, isp_cfg_path) != 0) {
        fprintf(stderr, "anyka_capture: ak_vi_load_sensor_cfg(%s) failed\n", isp_cfg_path);
        goto fail;
    }

    AnykaSensorRes sensor_res;
    memset(&sensor_res, 0, sizeof(sensor_res));
    if (ak_vi_get_sensor_resolution(ANYKA_VI_DEV, &sensor_res) != 0) {
        fprintf(stderr, "anyka_capture: ak_vi_get_sensor_resolution failed\n");
        goto fail;
    }

    if (vi_dev_set_crop_attr(ANYKA_VI_DEV, 0, 0, (int)sensor_res.width, (int)sensor_res.height) != 0) {
        fprintf(stderr, "anyka_capture: vi_dev_set_crop_attr failed\n");
        goto fail;
    }

    /* This is the ONLY call that populates the device's res_width/res_height
     * bounds ak_vi_set_chn_attr validates channel resolution against (see
     * the long comment on AnykaViDevAttr in anyka_sdk.h) - without it, that
     * call always fails since those bounds default to 0. Sub-stream fields
     * are set to a small valid placeholder (this POC never opens chn 1). */
    AnykaViDevAttr dev_attr;
    memset(&dev_attr, 0, sizeof(dev_attr));
    dev_attr.dev_id = ANYKA_VI_DEV;
    dev_attr.crop_left = 0;
    dev_attr.crop_top = 0;
    dev_attr.width = sensor_res.width;
    dev_attr.height = sensor_res.height;
    dev_attr.res_width = sensor_res.width;
    dev_attr.res_height = sensor_res.height;
    dev_attr.res2_width = 640;
    dev_attr.res2_height = 360;

    if (ak_vi_set_dev_attr(ANYKA_VI_DEV, &dev_attr) != 0) {
        fprintf(stderr, "anyka_capture: ak_vi_set_dev_attr failed\n");
        goto fail;
    }

    /* Register the channel's resolution/framerate/buffer-depth BEFORE
     * ak_vi_enable_dev - that call only starts capture on channels already
     * registered via ak_vi_set_chn_attr (confirmed from its decompile: it
     * walks the registered-channel list and errors "Channel is not
     * existed!" for anything not found there yet). */
    AnykaChnAttr chn_attr;
    memset(&chn_attr, 0, sizeof(chn_attr));
    chn_attr.chn_id = ANYKA_VI_CHN;
    chn_attr.frame_rate = 0; /* 0 = leave fps at whatever the sensor/ISP already has */
    chn_attr.width = (uint32_t)cfg->width;
    chn_attr.height = (uint32_t)cfg->height;
    chn_attr.frame_depth = 3; /* must be in [2,4] per ak_vi_set_chn_attr's own check */

    if (ak_vi_set_chn_attr(ANYKA_VI_CHN, &chn_attr) != 0) {
        fprintf(stderr, "anyka_capture: ak_vi_set_chn_attr failed\n");
        goto fail;
    }

    AnykaChnAttr sub_chn_attr;
    memset(&sub_chn_attr, 0, sizeof(sub_chn_attr));
    sub_chn_attr.chn_id = ANYKA_VI_SUBCHN;
    sub_chn_attr.frame_rate = 0;
    sub_chn_attr.width = 640;
    sub_chn_attr.height = 360;
    sub_chn_attr.frame_depth = 2;

    if (ak_vi_set_chn_attr(ANYKA_VI_SUBCHN, &sub_chn_attr) != 0) {
        fprintf(stderr, "anyka_capture: ak_vi_set_chn_attr(sub) failed\n");
        goto fail;
    }

    if (ak_vi_enable_dev(ANYKA_VI_DEV) != 0) {
        fprintf(stderr, "anyka_capture: ak_vi_enable_dev failed\n");
        goto fail;
    }

    if (ak_vi_enable_chn(ANYKA_VI_CHN) != 0) {
        fprintf(stderr, "anyka_capture: ak_vi_enable_chn failed\n");
        goto fail;
    }

    /* Initialize IR-cut + IR LED GPIOs: export, direction=out, drive=3,
     * pullup, pull_enable=1, slew_rate=fast. Matches the stock firmware's
     * ircut_gpio_init() (anyka_ipc FUN_0002faf4) called from start_ipc_app
     * right before ircut_switch_gpio. Without this the GPIOs may not have
     * the right electrical drive strength to flip the latching relay.
     * GPIO_IR_LED only needs export+direction (no relay-drive tuning - it's
     * a plain LED enable line, not a latching coil). */
    {
        char cmd[128];
        int gpios[] = { GPIO_IRCUT_A, GPIO_IRCUT_B };
        for (size_t i = 0; i < sizeof(gpios) / sizeof(gpios[0]); i++) {
            int g = gpios[i];
            snprintf(cmd, sizeof(cmd), "[ -e /sys/class/gpio/gpio%d/value ] || echo %d > /sys/class/gpio/export", g, g);
            system(cmd);
            snprintf(cmd, sizeof(cmd), "echo out > /sys/class/gpio/gpio%d/direction", g); system(cmd);
            snprintf(cmd, sizeof(cmd), "echo 3 > /sys/class/gpio/gpio%d/drive", g); system(cmd);
            snprintf(cmd, sizeof(cmd), "echo pullup > /sys/class/gpio/gpio%d/pull_polarity", g); system(cmd);
            snprintf(cmd, sizeof(cmd), "echo 1 > /sys/class/gpio/gpio%d/pull_enable", g); system(cmd);
            snprintf(cmd, sizeof(cmd), "echo fast > /sys/class/gpio/gpio%d/slew_rate", g); system(cmd);
        }
        snprintf(cmd, sizeof(cmd), "[ -e /sys/class/gpio/gpio%d/value ] || echo %d > /sys/class/gpio/export", GPIO_IR_LED, GPIO_IR_LED);
        system(cmd);
        snprintf(cmd, sizeof(cmd), "echo out > /sys/class/gpio/gpio%d/direction", GPIO_IR_LED); system(cmd);
    }

    /* Resolve real day/night ircut polarity from device config - see
     * read_day_ircut_state()'s comment. Must happen before the very first
     * ircut_switch() call below (and before set_day_mode/set_night_mode
     * can ever run from the day/night thread). */
    g_day_ircut_state = read_day_ircut_state();

    /* Force a known starting state: day position + IR LED off. Needed
     * regardless of whatever a previous run/crash left the GPIOs in (board
     * state persists across our own process restarts - see git history for
     * the purple-tint incident this caused before this explicit reset
     * existed). anyka_capture_start_auto_daynight (called separately, after
     * init) will correct this quickly via a real luminance reading if it's
     * actually dark - this is just a safe, deterministic default. */
    ircut_switch(g_day_ircut_state);
    ir_led_set(0);

    /* Bitrate/QP tuning, 2026-08-06 (second pass) - the previous comment
     * here claimed this "matches the stock config's QP range", which was
     * never actually confirmed and turned out to be wrong: Ghidra
     * research into the real ON-DEVICE anyka_cfg.ini (not a template)
     * found the stock config runs minqp=38 (a much HIGHER floor) against
     * a much LOWER bitrate ceiling (700/900 kbps target/max at 1080p,
     * vs our 10/20 Mbps) and a longer GOP (60 vs our fps*2). The
     * per-frame encode call path itself has zero motion-adaptive
     * behavior in the real firmware either (smart_mode=0 on both sides,
     * no motion-vector/VPSS feedback into QP or bitrate, confirmed via
     * full decompile of app_video_vi_stream_do_venc) - so the user's
     * "blocky specifically during panning" complaint is best explained
     * by the QP FLOOR/CEILING GAP, not a hidden feature we're missing:
     * with minqp=20, static-scene quality is high, so a sudden
     * full-frame content change (panning defeats normal inter-frame
     * redundancy) forces a big, visually jarring jump toward maxqp=49
     * to stay in budget. Raising the floor (not all the way to the
     * stock 38, which is tuned for a much lower bitrate target and
     * would look overly compressed at rest here) narrows that gap so
     * the motion-time compression is less visually jarring, while
     * keeping our much more generous bitrate ceiling (unlike the stock
     * device, this runs over a fast local network, not a constrained
     * remote link, so being generous with bits is cheap). GOP length
     * bumped closer to the stock value too, secondary effect. */

    /* Field layout/units verified against venc_check_and_format_param's
     * decompile (see AnykaEncodeParam in anyka_sdk.h) - in particular
     * bitrate is KBPS here, not bps like cfg->bitrate_bps. */
    uint16_t bitrate_kbps = (uint16_t)(cfg->bitrate_bps / 1000);

    AnykaEncodeParam enc;
    memset(&enc, 0, sizeof(enc));
    enc.width = (uint16_t)cfg->width;
    enc.height = (uint16_t)cfg->height;
    enc.fps = (uint16_t)cfg->fps;
    enc.goplen = 60;
    enc.bitrate_kbps = bitrate_kbps;
    enc.bitrate_max_kbps = (uint16_t)(bitrate_kbps * 2);
    enc.profile = ANYKA_PROFILE_MAIN;
    enc.br_mode = ANYKA_BR_MODE_VBR;
    enc.initqp = 35;
    enc.minqp = 30;
    enc.maxqp = 49;
    enc.jpeg_qlevel = 0;
    enc.chroma_mode = 1; /* 0 = monochrome/gray, 1 = color (NV12-order), 2 = color (NV21-order? — unverified, same orange/red as 1 when AWB was off) */
    enc.enc_out_type = ANYKA_H264_ENC_TYPE;
    enc.enc_level = 40; /* unverified exact meaning, valid range is [10,50] */
    enc.smart_mode = 0; /* "smart" encoding features left off entirely */

    if (ak_venc_open(&enc, &g_venc_handle) != 0) {
        fprintf(stderr, "anyka_capture: ak_venc_open failed\n");
        goto fail;
    }

    fprintf(stderr, "anyka_capture: initialized %dx%d @ %dfps, %d bps, venc handle=%d\n",
            cfg->width, cfg->height, cfg->fps, cfg->bitrate_bps, g_venc_handle);
    return 0;

fail:
    if (g_vi_open) {
        ak_vi_close(ANYKA_VI_DEV);
        g_vi_open = 0;
    }
    return -1;
}

int anyka_capture_get_frame(uint8_t **data, size_t *size, int *is_keyframe) {
    if (g_have_vi_frame || g_have_stream) {
        fprintf(stderr,
                "anyka_capture: get_frame called before releasing the previous one\n");
        return -1;
    }

    /* Serialized against the day/night thread's ak_vi_switch_mode/
     * ak_venc_set_attr calls (see g_sdk_mutex's comment above) - the SDK's
     * own per-handle mutexes don't cover cross-function consistency, so
     * this is the only thing preventing those from racing against capture.
     * ak_vi_get_frame can block for real seconds internally (confirmed
     * earlier in this project); holding the mutex for that isn't a
     * problem since day/night switches are rare, not per-frame. */
    pthread_mutex_lock(&g_sdk_mutex);

    memset(&g_cur_vi_frame, 0, sizeof(g_cur_vi_frame));
    int ret = ak_vi_get_frame(ANYKA_VI_CHN, &g_cur_vi_frame);
    if (ret != 0) {
        pthread_mutex_unlock(&g_sdk_mutex);
        /* Non-fatal: the VI rollback/advance detection (see
         * SDK_API_NOTES.md) silently drops occasional frames - treat as
         * "try again", not an error, unless it happens continuously. Logged
         * (rate-limited) since this was previously completely silent,
         * making a stuck-forever "no frames" failure indistinguishable
         * from occasional/expected drops. */
        static int fail_count = 0;
        fail_count++;
        if (fail_count <= 5 || fail_count % 50 == 0) {
            fprintf(stderr, "anyka_capture: ak_vi_get_frame returned 0x%x (fail #%d)\n",
                    ret, fail_count);
        }
        return 1;
    }
    g_have_vi_frame = 1;

    /* Ninth-round finding (2026-08-05): the previous field used here
     * (`vaddr_or_token` at the OLD, wrong assumed offset +0x08) was never
     * the frame data pointer at all - it was a raw timestamp value, per a
     * full re-derivation of AnykaViFrame's real 36-byte layout from
     * vi_to_channel_'s Ghidra-typed struct (see anyka_sdk.h). Every
     * previous encoder failure (0xd000006, hangs, segfault) traces back to
     * this: we were handing the hardware encoder a timestamp disguised as
     * a pointer. `token` (+0x00) is the real one, confirmed as the V4L2
     * buffer's USERPTR value. Assumes NV12 (Y plane followed by
     * interleaved UV plane), contiguous, matching frame_size == (w*h*3)/2.
     * UNVERIFIED on real hardware - if the encoded image looks wrong
     * (green/corrupted chroma), this Y/UV split or the plane order is the
     * first thing to check. */
    uint8_t *y_vaddr = (uint8_t *)g_cur_vi_frame.token;

    /* ak_venc_encode_frame's 4th arg (previously always passed as 0) is the
     * UV/chroma plane address, not a generic "force" flag - confirmed from
     * its own decompile: when nonzero, it's stored directly into the frame
     * descriptor handed to AKV_Encoder_Process alongside a stride/format
     * word, and the real firmware's own VI->VENC feeder always passes a
     * real value there. NV12 buffer is contiguous per AnykaViFrame.frame_size
     * == (w*h*3)/2, so UV starts right after the full Y plane in VIRTUAL
     * address space.
     *
     * Tenth-round finding (2026-08-05): earlier rounds (8-9) theorized this
     * needed to be a PHYSICAL address instead, translated via
     * ak_mem_dma_vaddr2paddr - that theory is WRONG, disproven at the
     * instruction level. A core dump from passing a physical UV address
     * (computed correctly, once `token`/round-10's struct fix made Y valid
     * too) crashed inside AKV_Encoder_Process on a plain ARM `ldrh
     * r2,[r3,#2]!` - a genuine CPU load instruction dereferencing our UV
     * pointer directly (confirmed via gdb disassembly of the faulting PC;
     * r3 at fault time equalled our computed physical uv address, offset by
     * a small codec-internal constant). A physical DRAM address is never
     * mapped into this process's virtual address space, so any direct CPU
     * load from it faults immediately - the codec needs a real,
     * dereferenceable VIRTUAL pointer here, unlike Y (which
     * ak_venc_encode_frame's own decompile shows DOES get translated
     * internally via ak_mem_dma_vaddr2paddr before use - that part was
     * always correct). The round-8 segfault that originally motivated the
     * physical-address theory was misdiagnosed - it was actually caused by
     * Y being garbage at the time (the AnykaViFrame struct-layout bug fixed
     * this same round), not by UV being virtual. */
    uint8_t *uv_vaddr = y_vaddr + (size_t)g_frame_width * (size_t)g_frame_height;

    memset(&g_cur_stream, 0, sizeof(g_cur_stream));
    ret = ak_venc_encode_frame(
        (unsigned int)g_venc_handle, y_vaddr, 0, uv_vaddr, &g_cur_stream);
    if (ret != 0 || g_cur_stream.data == NULL || g_cur_stream.size == 0) {
        static int fail_count = 0;
        fail_count++;
        if (fail_count <= 5 || fail_count % 50 == 0) {
            fprintf(stderr,
                    "anyka_capture: ak_venc_encode_frame ret=0x%x data=%p size=%u (fail #%d)\n",
                    ret, g_cur_stream.data, g_cur_stream.size, fail_count);
        }
        ak_vi_release_frame(ANYKA_VI_CHN, &g_cur_vi_frame);
        g_have_vi_frame = 0;
        pthread_mutex_unlock(&g_sdk_mutex);
        return 1;
    }
    g_have_stream = 1;
    pthread_mutex_unlock(&g_sdk_mutex);

    /* FPS counter: print a one-line status every ~60 frames (~4s at 15fps). */
    {
        static int frame_count = 0;
        static struct timeval t0 = {0, 0};
        frame_count++;
        if (frame_count == 1) {
            gettimeofday(&t0, NULL);
        } else if (frame_count % 60 == 0) {
            struct timeval t1;
            gettimeofday(&t1, NULL);
            double elapsed = (double)(t1.tv_sec - t0.tv_sec)
                           + (double)(t1.tv_usec - t0.tv_usec) / 1e6;
            double fps = 60.0 / elapsed;
            fprintf(stderr, "  [enc] fps=%.1f  size=%u  key=%d  frames=%d\n",
                    fps, g_cur_stream.size, g_cur_stream.frame_type, frame_count);
            t0 = t1;
        }
    }

    *data = (uint8_t *)g_cur_stream.data;
    *size = g_cur_stream.size;
    if (is_keyframe) {
        /* frame_type mapping is unverified - see anyka_sdk.h. Treat "1" as
         * the keyframe signal for now; adjust once tested against a real
         * decoder's IDR detection. */
        *is_keyframe = (g_cur_stream.frame_type == 1);
    }
    return 0;
}

void anyka_capture_release_frame(void) {
    pthread_mutex_lock(&g_sdk_mutex);
    if (g_have_stream) {
        ak_venc_release_stream((unsigned int)g_venc_handle, &g_cur_stream);
        g_have_stream = 0;
    }
    if (g_have_vi_frame) {
        ak_vi_release_frame(ANYKA_VI_CHN, &g_cur_vi_frame);
        g_have_vi_frame = 0;
    }
    pthread_mutex_unlock(&g_sdk_mutex);
}

void anyka_capture_request_idr(void) {
    if (g_venc_handle >= 0) {
        ak_venc_request_idr((unsigned int)g_venc_handle);
    }
}

void anyka_capture_deinit(void) {
    anyka_capture_release_frame();
    if (g_venc_handle >= 0) {
        ak_venc_close((unsigned int)g_venc_handle);
        g_venc_handle = -1;
    }
    if (g_vi_open) {
        ak_vi_disable_chn(ANYKA_VI_CHN);
        ak_vi_disable_dev(ANYKA_VI_DEV);
        ak_vi_close(ANYKA_VI_DEV);
        g_vi_open = 0;
    }
}
