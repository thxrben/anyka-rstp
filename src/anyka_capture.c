#include "anyka_capture.h"
#include "anyka_sdk.h"

#include <stdio.h>
#include <string.h>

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

    /* Field layout/units verified against venc_check_and_format_param's
     * decompile (see AnykaEncodeParam in anyka_sdk.h) - in particular
     * bitrate is KBPS here, not bps like cfg->bitrate_bps. */
    uint16_t bitrate_kbps = (uint16_t)(cfg->bitrate_bps / 1000);

    AnykaEncodeParam enc;
    memset(&enc, 0, sizeof(enc));
    enc.width = (uint16_t)cfg->width;
    enc.height = (uint16_t)cfg->height;
    enc.fps = (uint16_t)cfg->fps;
    enc.goplen = (uint16_t)(cfg->fps * 2);
    enc.bitrate_kbps = bitrate_kbps;
    enc.bitrate_max_kbps = (uint16_t)(bitrate_kbps * 2);
    enc.profile = ANYKA_PROFILE_BASE;
    enc.br_mode = ANYKA_BR_MODE_CBR;
    enc.initqp = 30;
    enc.minqp = 20;
    enc.maxqp = 45;
    enc.jpeg_qlevel = 0;
    enc.chroma_mode = 0;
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

    memset(&g_cur_vi_frame, 0, sizeof(g_cur_vi_frame));
    int ret = ak_vi_get_frame(ANYKA_VI_CHN, &g_cur_vi_frame);
    if (ret != 0) {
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
        return 1;
    }
    g_have_stream = 1;

    /* Was a one-shot ("first encoded frame produced") static, which only
     * ever fires once across the WHOLE PROCESS lifetime, not once per
     * connection - completely blind to whether frame 2+ are being produced
     * on a later connection within the same run. Rate-limited per-frame
     * counter instead, so a stuck-after-frame-1 connection is actually
     * visible in the log (2026-08-05, added after a report of only one
     * frame reaching the client even with the smolrtsp write fix in) . */
    static int frame_count = 0;
    frame_count++;
    if (frame_count <= 10 || frame_count % 50 == 0) {
        fprintf(stderr, "anyka_capture: encoded frame #%d produced, size=%u, keyframe=%d\n",
                frame_count, g_cur_stream.size, g_cur_stream.frame_type);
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
    if (g_have_stream) {
        ak_venc_release_stream((unsigned int)g_venc_handle, &g_cur_stream);
        g_have_stream = 0;
    }
    if (g_have_vi_frame) {
        ak_vi_release_frame(ANYKA_VI_CHN, &g_cur_vi_frame);
        g_have_vi_frame = 0;
    }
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
