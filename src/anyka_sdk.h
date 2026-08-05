/*
 * Minimal Anyka SDK prototypes for the AK3918EV331 camera, hand-written from
 * reverse-engineering the actual on-device libraries (libplat_vi.so,
 * libmpi_venc.so) in Ghidra - NOT the vendor's real header (we don't have
 * one that matches this exact SDK build). See ../../SDK_API_NOTES.md for
 * the full writeup and confidence level per field.
 *
 * Struct field layouts below are best-effort reconstructions from decompiled
 * validation code, cross-checked against a same-family-but-different-version
 * reference header (MuhammedKalkan/Anyka-Camera-Firmware's ak_vi.h/ak_venc.h).
 * Fields marked "unverified" are inferred from usage patterns, not confirmed
 * against real hardware output - expect to adjust these once this runs on
 * the actual camera.
 */
#ifndef ANYKA_SDK_H
#define ANYKA_SDK_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---------------------------------------------------------------------- *
 * Video Input (libplat_vi.so, confirmed version string "libplat_vi V3.0.02")
 * ---------------------------------------------------------------------- */

/* Recovered from ak_vi_set_dev_attr's own validation/alignment code.
 * Words [1..4] are untouched by that function - purpose unverified, zero
 * them. Word [11] is logged but not otherwise decoded - purpose unverified. */
typedef struct {
    uint32_t dev_id;        /* [0] must equal the dev_id passed to the call */
    uint32_t _reserved1;    /* [1] unverified, zero it */
    uint32_t _reserved2;    /* [2] unverified, zero it */
    uint32_t _reserved3;    /* [3] unverified, zero it */
    uint32_t _reserved4;    /* [4] unverified, zero it */
    uint32_t crop_left;     /* [5] x offset */
    uint32_t crop_top;      /* [6] y offset */
    uint32_t width;         /* [7] gets aligned up to 32px by the library */
    uint32_t height;        /* [8] gets aligned up to 8px by the library */
    uint32_t res_width;     /* [9] rewritten in place, aligned width out */
    uint32_t res_height;    /* [10] rewritten in place, aligned height out */
    uint32_t _unknown11;    /* [11] logged only, purpose unverified */
    uint32_t res2_width;    /* [12] second/sub-stream width, aligned to 32px */
    uint32_t res2_height;   /* [13] second/sub-stream height, aligned to 8px */
} AnykaViDevAttr;

/* Output of ak_vi_get_frame - 0x38 (56) bytes, only the fields we could
 * confirm from the decompile are named; rest kept as padding. OFFSETS ARE
 * IN BYTES here (unlike AnykaViDevAttr, which mirrors the library's own
 * word-pointer arithmetic) since this one is filled in by the library, not
 * validated field-by-field by code we could read. */
typedef struct {
    uint32_t _pad0;         /* +0x00 unverified */
    uint32_t _pad4;         /* +0x04 unverified */
    void *vaddr_or_token;   /* +0x08 passed back into vi_dev_release_frame */
    uint32_t _pad0c;        /* +0x0c unverified (uStack_40 in the decompile) */
    uint32_t size;          /* +0x10 = (height*width*3)/2 -> confirms YUV420 */
    uint32_t _pad14;
    uint32_t _pad18;        /* +0x18 unverified (uStack_48) */
    uint32_t _pad1c;        /* +0x1c unverified (uStack_44) */
    uint32_t _pad20;        /* +0x20 unverified (uStack_3c) */
    uint32_t _pad24;        /* +0x24 unverified (uStack_38) */
    uint32_t _pad28;        /* +0x28 unverified (uStack_34) */
    uint32_t _pad2c;
    uint32_t _pad30;
    uint32_t _pad34;        /* +0x34 unverified (uStack_30) */
} AnykaViFrame;

int ak_vi_open(unsigned int dev_id);
int ak_vi_enable_dev(unsigned int dev_id);
int ak_vi_disable_dev(unsigned int dev_id);
int ak_vi_set_dev_attr(unsigned int dev_id, AnykaViDevAttr *attr);
int ak_vi_get_dev_attr(unsigned int dev_id, AnykaViDevAttr *attr_out);
int ak_vi_enable_chn(int chn);
int ak_vi_disable_chn(int chn);
int ak_vi_set_chn_attr(unsigned int chn, void *attr);
int ak_vi_get_chn_attr(unsigned int chn, void *attr_out);
int ak_vi_get_frame(int chn, AnykaViFrame *frame_out);
int ak_vi_release_frame(int chn, AnykaViFrame *frame);
int ak_vi_close(unsigned int dev_id);
int ak_vi_switch_mode(void *handle, int mode);
int ak_vi_get_sensor_resolution(void *handle, void *res_out);
int ak_vi_load_sensor_cfg(const char *config_file_or_dir);

/* ---------------------------------------------------------------------- *
 * Video Encoder (libmpi_venc.so, confirmed version string "libmpi_venc V1.0.29")
 * Real hardware register base confirmed via decompile: physical 0x20020000,
 * size 0x10000, mapped through /dev/uioN (UIO node "video-encoder").
 * ---------------------------------------------------------------------- */

enum anyka_profile_mode {
    ANYKA_PROFILE_MAIN = 0,
    ANYKA_PROFILE_HIGH,
    ANYKA_PROFILE_BASE,
};

enum anyka_encode_use_chn {
    ANYKA_ENCODE_MAIN_CHN = 0,
    ANYKA_ENCODE_SUB_CHN,
};

enum anyka_encode_group_type {
    ANYKA_ENCODE_RECORD = 0,
    ANYKA_ENCODE_MAINCHN_NET,
    ANYKA_ENCODE_SUBCHN_NET,
    ANYKA_ENCODE_PICTURE,
};

enum anyka_bitrate_ctrl_mode {
    ANYKA_BR_MODE_CBR = 0,
    ANYKA_BR_MODE_VBR,
};

enum anyka_encode_output_type {
    ANYKA_H264_ENC_TYPE = 0,
    ANYKA_MJPEG_ENC_TYPE,
    ANYKA_HEVC_ENC_TYPE,
};

/* Reference-header shape (MuhammedKalkan/Anyka-Camera-Firmware's ak_venc.h);
 * our binary's venc_compare_and_format_param explicitly treats width/height/
 * profile/enc_out_type as immutable after ak_venc_open, matching this. Not
 * independently verified byte-for-byte against our exact SDK build. */
typedef struct {
    uint32_t width;         /* must be divisible by 4 */
    uint32_t height;        /* must be divisible by 4 */
    int32_t minqp;          /* [20,25] typical */
    int32_t maxqp;          /* [45,50] typical */
    int32_t fps;
    int32_t goplen;
    int32_t bps;            /* target bitrate */
    int32_t profile;        /* enum anyka_profile_mode */
    int32_t use_chn;        /* enum anyka_encode_use_chn */
    int32_t enc_grp;        /* enum anyka_encode_group_type */
    int32_t br_mode;        /* enum anyka_bitrate_ctrl_mode */
    int32_t enc_out_type;   /* enum anyka_encode_output_type */
} AnykaEncodeParam;

/* Output of ak_venc_encode_frame - byte offsets per the decompile:
 * [0]=ptr [1]=size(bytes) ... [5]=frame_type (0=I/IDR? 1=P 2=B, not fully
 * confirmed - see SDK_API_NOTES.md). Sized generously; only named fields
 * are relied upon. */
typedef struct {
    void *data;             /* encoded Annex-B bytes, ak_mem_alloc_'d by the
                              * library - must be released via
                              * ak_venc_release_stream, not free() */
    uint32_t size;
    uint32_t _pad2;
    uint32_t _pad3;
    uint32_t _pad4;
    uint32_t frame_type;    /* observed: 1 for IDR-ish, 2 for P-ish, 0 other -
                              * unverified exact IDR/P/B mapping */
} AnykaVencStream;

int ak_venc_open(AnykaEncodeParam *param, int *handle_id_out);
int ak_venc_set_attr(unsigned int handle_id, AnykaEncodeParam *param);
int ak_venc_get_attr(unsigned int handle_id, AnykaEncodeParam *param_out);
int ak_venc_encode_frame(
    unsigned int handle_id, void *yuv_vaddr, int size_or_plane2, int force_flag,
    AnykaVencStream *out);
int ak_venc_release_stream(unsigned int handle_id, AnykaVencStream *stream);
int ak_venc_request_idr(unsigned int handle_id);
int ak_venc_close(unsigned int handle_id);
const char *ak_venc_get_version(void);

/* ---------------------------------------------------------------------- *
 * DMA memory pool (libplat_mem.so) - VI/VENC buffers must come from here,
 * not malloc(), since ak_venc_encode_frame resolves the input pointer to a
 * physical address via ak_mem_dma_vaddr2paddr internally.
 * ---------------------------------------------------------------------- */
void *ak_mem_dma_alloc_(int pool, unsigned int size, const char *tag, unsigned int ts);
void ak_mem_dma_free(void *ptr);
int ak_mem_dma_vaddr2paddr(void *vaddr, unsigned int *paddr_out);

/* ---------------------------------------------------------------------- *
 * Common plumbing used across all Anyka SDK libraries.
 * ---------------------------------------------------------------------- */
int ak_print(int module, int level, const char *fmt, ...);
unsigned int ak_get_os_timestamp(void);

#ifdef __cplusplus
}
#endif

#endif /* ANYKA_SDK_H */
