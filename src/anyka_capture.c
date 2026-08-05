#include "anyka_capture.h"
#include "anyka_sdk.h"

#include <stdio.h>
#include <string.h>

/* dev_id 0 = the only sensor on this board; chn 0 = main/high-res channel
 * (see SDK_API_NOTES.md - chn addressing is 0-3 normal, 0x10/0x11 special). */
#define ANYKA_VI_DEV 0
#define ANYKA_VI_CHN 0

static int g_vi_open = 0;
static int g_venc_handle = -1;
static AnykaViFrame g_cur_vi_frame;
static int g_have_vi_frame = 0;
static AnykaVencStream g_cur_stream;
static int g_have_stream = 0;

int anyka_capture_init(const AnykaCaptureConfig *cfg) {
    memset(&g_cur_vi_frame, 0, sizeof(g_cur_vi_frame));
    memset(&g_cur_stream, 0, sizeof(g_cur_stream));

    if (ak_vi_open(ANYKA_VI_DEV) != 0) {
        fprintf(stderr, "anyka_capture: ak_vi_open failed\n");
        return -1;
    }
    g_vi_open = 1;

    AnykaViDevAttr dev_attr;
    memset(&dev_attr, 0, sizeof(dev_attr));
    dev_attr.dev_id = ANYKA_VI_DEV;
    dev_attr.crop_left = 0;
    dev_attr.crop_top = 0;
    dev_attr.width = (uint32_t)cfg->width;
    dev_attr.height = (uint32_t)cfg->height;
    dev_attr.res_width = (uint32_t)cfg->width;
    dev_attr.res_height = (uint32_t)cfg->height;
    dev_attr.res2_width = (uint32_t)cfg->width;
    dev_attr.res2_height = (uint32_t)cfg->height;

    if (ak_vi_set_dev_attr(ANYKA_VI_DEV, &dev_attr) != 0) {
        fprintf(stderr, "anyka_capture: ak_vi_set_dev_attr failed\n");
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

    AnykaEncodeParam enc;
    memset(&enc, 0, sizeof(enc));
    enc.width = (uint32_t)cfg->width;
    enc.height = (uint32_t)cfg->height;
    enc.minqp = 20;
    enc.maxqp = 45;
    enc.fps = cfg->fps;
    enc.goplen = cfg->fps * 2;
    enc.bps = cfg->bitrate_bps;
    enc.profile = ANYKA_PROFILE_BASE;
    enc.use_chn = ANYKA_ENCODE_MAIN_CHN;
    enc.enc_grp = ANYKA_ENCODE_MAINCHN_NET;
    enc.br_mode = ANYKA_BR_MODE_CBR;
    enc.enc_out_type = ANYKA_H264_ENC_TYPE;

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
         * "try again", not an error, unless it happens continuously. */
        return 1;
    }
    g_have_vi_frame = 1;

    /* Assumes NV12 (Y plane followed by interleaved UV plane) at
     * vaddr_or_token, contiguous, matching the (w*h*3)/2 total size
     * confirmed from the library's own YUV420 size computation. UNVERIFIED
     * on real hardware - if the encoded image looks wrong (green/corrupted
     * chroma), this Y/UV split or the plane order is the first thing to
     * check. */
    uint8_t *y_vaddr = (uint8_t *)g_cur_vi_frame.vaddr_or_token;

    memset(&g_cur_stream, 0, sizeof(g_cur_stream));
    ret = ak_venc_encode_frame(
        (unsigned int)g_venc_handle, y_vaddr, 0, 0, &g_cur_stream);
    if (ret != 0 || g_cur_stream.data == NULL || g_cur_stream.size == 0) {
        ak_vi_release_frame(ANYKA_VI_CHN, &g_cur_vi_frame);
        g_have_vi_frame = 0;
        return 1;
    }
    g_have_stream = 1;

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
