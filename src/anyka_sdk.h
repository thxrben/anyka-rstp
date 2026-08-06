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
 * Video Processing Subsystem / ISP (libplat_vpss.so)                     *
 * ---------------------------------------------------------------------- *
 * History (2026-08-05/06): an earlier day/night automation attempt crashed
 * real hardware from two compounding bugs in a previous session's ad-hoc
 * declarations here: (1) it declared ak_vpss_get_awb_stat_info's output as
 * a 12-byte struct when the real function writes up to 196 bytes - a stack
 * buffer overflow smashing 184 bytes past the local variable, the most
 * likely direct cause of the crash; (2) it assumed a day/night mode switch
 * happens via ak_vpss_set_wb_type, based on an UNVERIFIED guess (matching
 * anyka_ipc's `thunk_FUN_003e34a0` call in set_video_day_night by
 * proximity/context alone, never checking what it actually resolves to).
 * That guess was wrong: cross-checked this round via `readelf -r` against
 * the real ELF relocation table (ground truth - Ghidra's own static
 * analysis of this GOT-indirect PLT-style thunk pattern doesn't reliably
 * resolve real targets, evidenced repeatedly across this project) -
 * `thunk_FUN_003e34a0`'s GOT slot (offset 0x33e524) is an
 * R_ARM_JUMP_SLOT relocation to `ak_vi_switch_mode`, not
 * `ak_vpss_set_wb_type`. The OTHER two calls in that same function
 * (`ak_vpss_get_awb_stat_info` at GOT offset 0x33e6c0,
 * `ak_vpss_set_mwb_attr` at 0x33e318) were cross-checked the same way and
 * DID match the earlier guess - so only the struct-size bug and the
 * wb_type/switch_mode mixup were wrong, not everything. All declarations
 * below are re-added with this corrected, `readelf`-verified understanding. */

/* dev_id 0-based. mode: 0=day (color, auto AWB), 1=night (IR) - loads an
 * entirely different ISP tuning config file per mode. Confirmed via
 * `isp_switch`'s decompile (libplat_vpss.so 0x160c8, the function
 * ak_vi_switch_mode delegates to after a dev_id range check): it allocates
 * a 200KB buffer and calls `isp_cfg_file_load`/`isp_switch_mode`, using a
 * mode-name string table at 0x35088 that decodes (32 bytes/entry) to
 * exactly "day", "night", "usr_define_1", "usr_define_2", "usr_define_3" -
 * confirming the 0/1 meaning directly rather than inferring it. Per
 * `isp_cfg_file_load`'s own decompile, this reads the SAME single sensor
 * .conf file this POC already loads via ak_vi_load_sensor_cfg (path cached
 * in a global buffer at dev_id*0x100+0x3fbd8) and locates a mode-specific
 * section within it via `validate_and_find_isp_mode` - i.e. there's no
 * separate "day.conf"/"night.conf" file to worry about missing; it's
 * embedded sections of the one file this POC's init already proved works.
 * Internally reconfigures AWB/exposure/gamma for the mode - no separate
 * white-balance call is needed alongside this one. */
int ak_vi_switch_mode(unsigned int dev_id, int mode);
#define ANYKA_ISP_MODE_DAY   0
#define ANYKA_ISP_MODE_NIGHT 1

/* Manual white-balance gain/offset struct, passed BY POINTER to
 * ak_vpss_set_mwb_attr. Reverse-engineered from anyka_ipc's
 * set_video_day_night (0x35b80): on the night-mode branch, it reads
 * exactly these 6 uint16 fields out of the front of
 * ak_vpss_get_awb_stat_info's output, copies them into a local variable of
 * this exact 12-byte shape, and passes ITS address to
 * ak_vpss_set_mwb_attr - i.e. "freeze whatever the daytime auto-AWB gains
 * were, right before switching to night mode" (auto AWB doesn't work
 * meaningfully under monochrome/IR illumination, so the real firmware
 * pins the last known-good daylight gains instead of letting it drift). */
typedef struct {
    uint16_t r_gain;
    uint16_t g_gain;
    uint16_t b_gain;
    int16_t r_offset;
    int16_t g_offset;
    int16_t b_offset;
} AnykaMwbAttr;

/* dev_id 0-based, mwb points to a 12-byte AnykaMwbAttr (see above). */
int ak_vpss_set_mwb_attr(int dev_id, AnykaMwbAttr *mwb);

/* awb_stat_out must point to a buffer of AT LEAST 196 bytes
 * (ANYKA_AWB_STAT_INFO_SIZE) - confirmed from ak_vpss_get_awb_stat_info's
 * own decompile (libplat_vpss.so 0x17480): `memcpy(param_2, local, 0xc4)`
 * from a 200-byte local stack buffer, i.e. 0xc4=196 bytes really get
 * written. A previous session declared only a 12-byte output struct here -
 * a stack buffer overflow smashing 184 bytes past the local variable,
 * almost certainly the direct cause of a real hardware segfault (see
 * anyka_capture.c's git history). Only the first 6 uint16 fields (which
 * line up byte-for-byte with AnykaMwbAttr above) are understood/used by
 * this project; the rest of the 196 bytes are unidentified AWB
 * statistics - always allocate the full size even though only the front
 * is read. */
#define ANYKA_AWB_STAT_INFO_SIZE 196
int ak_vpss_get_awb_stat_info(int dev_id, void *awb_stat_out);

/* Get the ISP's current luminance estimate. dev_id = 0 for the main
 * sensor. Returns 0 on success with value in *lumi_out. Its whole call
 * chain (isp_get_cur_lum_factor -> get_aestat -> AK_ISP_get_ae_run_info ->
 * isp_sdk_ioctl) was fully decompiled and confirmed defensively coded
 * against any uninitialized ISP state (returns error codes, never
 * crashes) - safe to call at any time, including before the ISP has
 * fully warmed up. */
int ak_vpss_get_cur_lumi(int dev_id, int *lumi_out);

/* ---------------------------------------------------------------------- *
 * Video Input (libplat_vi.so, confirmed version string "libplat_vi V3.0.02")
 * ---------------------------------------------------------------------- */

/* Fully reverse-engineered from ak_vi_set_dev_attr's own decompile
 * (Ghidra, 2026-08-05, second pass). This is the ONLY function in
 * libplat_vi.so that writes the device struct's res_width/res_height
 * fields (dev_base+0x30/+0x34, via a straight memcpy of this whole struct
 * to dev_base+0xc) - and those exact fields are what ak_vi_set_chn_attr
 * later validates a channel's requested width/height against. Skipping
 * this call is why a bare ak_vi_set_chn_attr was rejected even after
 * loading the sensor ISP config: the bounds it checks were never set to
 * anything but 0.
 *
 * CAUTION: an earlier standalone test of this call segfaulted on real
 * hardware, deep inside libplat_vpss.so's isp_3D_NR_create -> libplat_mem.so's
 * ion_alloc. At the time this was blamed on the function being "dead code
 * never called by anyka_ipc" (zero static xrefs found) - that reasoning
 * turned out to be invalid: anyka_ipc doesn't statically import *any*
 * ak_vi_* symbol (confirmed via its ELF import table), it resolves the
 * entire API via dlsym from a string table that contains this function's
 * name right next to ak_vi_set_chn_attr's, so "no static xrefs" proves
 * nothing about whether the real firmware calls it. The more likely
 * explanation for the earlier crash: isp_3D_NR_create sizes its buffer
 * from THIS call's crop width/height, and at the time of that test the ISP/
 * sensor config had not been loaded yet (ak_vi_load_sensor_cfg wasn't being
 * called at all). Now that the sensor cfg -> get_sensor_resolution -> crop
 * sequence runs first, this is being retried - still unconfirmed on real
 * hardware, watch for a repeat segfault here specifically. */
typedef struct {
    uint32_t dev_id;        /* [0] must equal the dev_id passed to the call */
    uint32_t _reserved1;    /* [1] unverified, zero it */
    uint32_t _reserved2;    /* [2] unverified, zero it */
    uint32_t _reserved3;    /* [3] unverified, zero it */
    uint32_t _reserved4;    /* [4] unverified, zero it */
    uint32_t crop_left;     /* [5] x offset */
    uint32_t crop_top;      /* [6] y offset */
    uint32_t width;         /* [7] crop width - feeds isp_3D_NR_create's
                              * buffer size directly, must be real/nonzero */
    uint32_t height;        /* [8] crop height - same caveat as width */
    uint32_t res_width;     /* [9] main-stream max width; validated range
                              * [18, 2593], aligned to 32px; this (aligned)
                              * value becomes the max ak_vi_set_chn_attr
                              * checks channel width against */
    uint32_t res_height;    /* [10] main-stream max height; validated range
                              * [18, 2593], aligned to 8px; becomes the max
                              * ak_vi_set_chn_attr checks channel height
                              * against */
    uint32_t _unknown11;    /* [11] logged only ("vi%d_frame_rate=%d"),
                              * purpose/validation unverified */
    uint32_t res2_width;    /* [12] sub-stream max width; validated range
                              * [18, 1281] AND must be <= crop width [7],
                              * aligned to 32px */
    uint32_t res2_height;   /* [13] sub-stream max height; same range/<=
                              * crop-height [8] constraint, aligned to 8px */
} AnykaViDevAttr;

/* Fields, from ak_vi_set_chn_attr's decompiled bounds/logging:
 *  [0] chn_id     - must equal the `chn` argument passed to the call
 *  [1] frame_rate - packed (num<<16 | den); 0 skips fps validation/set
 *                   entirely (leaves whatever the sensor/ISP already has)
 *  [2] width      - rewritten in place by the library, aligned up to 32px;
 *                   validated against the device's max width for this chn
 *  [3] height     - rewritten in place, aligned up to 8px; validated
 *                   against the device's max height for this chn
 *  [4] frame_depth - buffer count, must be in [2,4] inclusive (checked as
 *                   unsigned frame_depth-2 < 3)
 * chn 0-3 take this normal path; chn 4/5 (raw channel index, not this
 * struct's chn_id) redirect internally to vi_set_third_chn_attr instead -
 * not used by this POC (only chn 0, the main stream, is used).
 */
typedef struct {
    uint32_t chn_id;
    uint32_t frame_rate;
    uint32_t width;
    uint32_t height;
    uint32_t frame_depth;
} AnykaChnAttr;

/* Output of ak_vi_get_frame - 0x24 (36) bytes total, NOT 0x38 like earlier
 * rounds guessed. Byte-accurate layout reverse-engineered 2026-08-05 by
 * fully tracing vi_to_channel_ (libplat_vi.so 0x12654, which Ghidra's own
 * auto-analysis had already typed as a 36-byte struct named "param_struct"
 * with named fields - `get_struct_layout` confirms it directly) and the
 * data flow feeding it from vi_dev_get_frame/ak_vi_get_frame_ex.
 *
 * CRITICAL FIX: earlier rounds assumed a data pointer lived at +0x08 (named
 * "vaddr_or_token") and a size at +0x10 - WRONG on both counts, and the
 * actual root cause of every single encoder failure so far (0xd000006,
 * hangs, segfault) - we were feeding ak_venc_encode_frame a raw TIMESTAMP
 * value disguised as a pointer. The real frame data address is `token` at
 * +0x00 - confirmed as the V4L2 buffer's `m.userptr` union field
 * (vi_dev_get_frame's ioctl setup writes `memory=2` i.e. V4L2_MEMORY_USERPTR
 * at the right offset into its internal v4l2_buffer copy, so DQBUF returns
 * the same userspace-supplied virtual address back - already a real usable
 * vaddr, no extra dereference needed). The real frame size is `frame_size`
 * at +0x04 (traced from ak_vi_get_frame_ex's own `(width*height*3)/2`
 * computation, which earlier rounds correctly identified the VALUE of but
 * attributed to the wrong offset).
 *
 * ak_vi_release_frame (0x15344) independently corroborates this layout: it
 * reads `*param_2` (== token, +0x00) and `param_2[6]` (== +0x18, `seq_no`
 * here) to identify which buffer to release - never touches +0x08 or
 * +0x10 - so release calls were unaffected by the old wrong offsets (we
 * always passed the whole struct through blind). */
typedef struct {
    void *token;          /* +0x00 real V4L2 userptr - frame Y-plane vaddr */
    uint32_t frame_size;  /* +0x04 = (height*width*3)/2 -> confirms YUV420 */
    uint32_t ts;           /* +0x08 timestamp (low/combined part) */
    uint32_t ts_hi;          /* +0x0c timestamp (high part or 2nd half) */
    uint32_t frame_count;      /* +0x10 monotonic frame counter */
    uint32_t _unused14;          /* +0x14 unverified ("uvarx"), unset by vi_to_channel_ */
    uint32_t seq_no;                /* +0x18 real V4L2 sequence number */
    uint32_t _unused1c;               /* +0x1c unverified ("uvary"), unset */
    void *memRegion;                    /* +0x20 motion-detect stat buffer, ak_mem_free'd by ak_vi_release_frame if nonzero */
} AnykaViFrame;

int ak_vi_open(unsigned int dev_id);
int ak_vi_enable_dev(unsigned int dev_id);
int ak_vi_disable_dev(unsigned int dev_id);
int ak_vi_set_dev_attr(unsigned int dev_id, AnykaViDevAttr *attr);
int ak_vi_get_dev_attr(unsigned int dev_id, AnykaViDevAttr *attr_out);
int ak_vi_enable_chn(int chn);
int ak_vi_disable_chn(int chn);
int ak_vi_set_chn_attr(unsigned int chn, AnykaChnAttr *attr);
int ak_vi_get_chn_attr(unsigned int chn, void *attr_out);
int ak_vi_get_frame(int chn, AnykaViFrame *frame_out);
int ak_vi_release_frame(int chn, AnykaViFrame *frame);
int ak_vi_close(unsigned int dev_id);
/* ak_vi_switch_mode is declared above, in the ISP/VPSS section - its real
 * 1st arg is a plain dev_id, not a handle pointer as originally guessed
 * here; see that declaration for the full day/night writeup. */

/* Output of ak_vi_get_sensor_resolution - just delegates straight to
 * vi_dev_get_sensor_crop(dev_id, &out->width, &out->height) per its
 * decompile, confirmed 2026-08-05 (anyka-rtsp-poc project). */
typedef struct {
    uint32_t width;
    uint32_t height;
} AnykaSensorRes;

int ak_vi_get_sensor_resolution(unsigned int dev_id, AnykaSensorRes *res_out);

/* Real signature is (dev_id, path), not just (path) - confirmed 2026-08-05
 * from anyka_ipc's start_ipc_app, which calls this right after ak_vi_open
 * with dev_id=0 and a path read from /tmp/isptmp.txt (itself written by
 * /usr/sbin/sensor_driver_install.sh at boot: the full path to the matched
 * *.conf file for the detected sensor, e.g. under /usr/local). This call
 * loads and applies that ISP config (drives the "[isp.conf]version:..."/
 * "[isp_module_init]"/"[isp_set_sensor_fps]" log lines) - skipping it is
 * very likely why a fresh ak_vi_set_chn_attr call fails validation (the
 * device's cached max-resolution bounds it checks against never get set).
 * anyka_ipc never checks whether /tmp/isptmp.txt already exists before
 * reading it (main.sh already ran sensor_driver_install.sh once at boot,
 * long before this POC gets a chance to run), so this POC just reads the
 * already-present file rather than re-running that script itself. */
int ak_vi_load_sensor_cfg(unsigned int dev_id, const char *config_path);

/* Not "ak_"-prefixed (an internal/lower-level export, not part of the
 * public ak_vi_* namespace) but still directly callable - anyka_ipc calls
 * it directly too. Raw V4L2-ioctl-based crop setter operating on the
 * physical /dev/v4l-subdev0 node, confirmed from its own decompile
 * (VIDIOC_QUERYCAP/CROPCAP/S_CROP-style ioctls, no relation to the
 * AnykaChnAttr resolution validation despite the similar-sounding name -
 * that's cached elsewhere, most likely as a side effect of
 * isp_match_sensor_cfgfile inside ak_vi_load_sensor_cfg above). Called by
 * anyka_ipc as vi_dev_set_crop_attr(dev_id, 0, 0, native_width,
 * native_height) - full sensor frame, no actual cropping - right after
 * ak_vi_get_sensor_resolution. */
int vi_dev_set_crop_attr(unsigned int dev_id, int crop_left, int crop_top,
                          int width, int height);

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

enum anyka_bitrate_ctrl_mode {
    ANYKA_BR_MODE_CBR = 0,  /* the only two values venc_check_and_format_param
                              * actually accepts (values 2/3 are explicitly
                              * rejected as "NOT support") */
    ANYKA_BR_MODE_VBR = 1,
};

enum anyka_encode_output_type {
    ANYKA_H264_ENC_TYPE = 0,
    ANYKA_MJPEG_ENC_TYPE,
    ANYKA_HEVC_ENC_TYPE,
};

/* Byte-accurate layout reverse-engineered 2026-08-05 from libmpi_venc.so's
 * venc_check_and_format_param (called by ak_venc_open, address 0x128c8),
 * which reads every one of these fields at the exact byte offset shown by
 * ushort-indexed/uint-cast pointer arithmetic on its raw input pointer -
 * NOT the same shape as the MuhammedKalkan/Anyka-Camera-Firmware reference
 * header this was originally (wrongly) modeled on. That earlier version
 * used twelve 4-byte fields and does not match this SDK build at all -
 * confirmed on real hardware: ak_venc_open failed immediately when called
 * with it (predictably: e.g. the old single 32-bit "bps" field doesn't
 * exist here at all, and a bps-range value like 1024000 wouldn't fit in
 * the real 16-bit bitrate field anyway).
 *
 * Total size is exactly 0x3c (60) bytes - confirmed from ak_venc_open's own
 * memcpy(dst, param_1, 0x3c) of this same struct. Field types below (u16 vs
 * u32) were chosen so natural C struct alignment reproduces these offsets
 * without needing pragma pack; reserved fields are there anyway for
 * self-documentation. Fields not read by venc_check_and_format_param at
 * all (there is no validation gap - every byte from 0x00-0x3c is either a
 * real field or an explicit reserved slot here) are zeroed safely. */
typedef struct {
    uint16_t width;             /* 0x00 */
    uint16_t height;             /* 0x02 */
    uint16_t fps;                 /* 0x04 */
    uint16_t goplen;              /* 0x06, valid [1,1000] */
    uint16_t bitrate_kbps;         /* 0x08, target bitrate in KBPS (not bps -
                                    * this is a 16-bit field, max 65535) */
    uint16_t bitrate_max_kbps;      /* 0x0a, must be >= bitrate_kbps */
    uint32_t profile;                /* 0x0c, valid [0,3] for h264 (exact
                                       * semantic mapping per value unverified -
                                       * see enum anyka_profile_mode) */
    uint32_t br_mode;                 /* 0x10, enum anyka_bitrate_ctrl_mode -
                                        * ONLY 0 or 1 accepted */
    uint16_t initqp;                   /* 0x14, <=100, must be within
                                         * [minqp,maxqp] for h264/h265 */
    uint16_t minqp;                     /* 0x16 */
    uint16_t maxqp;                      /* 0x18, h264/h265: minqp<=maxqp<=0x33 (51) */
    uint16_t _reserved1a;                 /* 0x1a, unread, zero it */
    uint32_t jpeg_qlevel;                  /* 0x1c, valid [0,3], always
                                             * validated even for non-JPEG */
    uint32_t chroma_mode;                   /* 0x20, valid [0,2] */
    uint32_t enc_out_type;                    /* 0x24, enum anyka_encode_output_type */
    uint32_t _reserved28;                      /* 0x28, copied through
                                                 * unvalidated, zero it */
    uint16_t enc_level;                         /* 0x2c, valid [10,50] -
                                                  * likely an H.264/H.265
                                                  * "level" value, exact
                                                  * encoding unverified */
    uint16_t _reserved2e;                        /* 0x2e, unread, zero it */
    uint32_t smart_mode;                          /* 0x30, valid [0,3], 0=off */
    uint16_t smart_goplen;                          /* 0x34, valid [0,1000) */
    uint16_t smart_quality;                          /* 0x36, valid [0,100] */
    uint16_t smart_static_value;                      /* 0x38, valid [0,0x300] */
    uint16_t _reserved3a;                              /* 0x3a, pads struct
                                                         * to the required
                                                         * 0x3c (60) bytes */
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
/* 3rd arg ("param3") is passed straight through into the frame descriptor
 * handed to AKV_Encoder_Process, unverified purpose (this POC passes 0,
 * matches known-working call #1). 4th arg is the UV/chroma plane address,
 * NOT a generic flag - confirmed 2026-08-05 from the decompile (nonzero
 * drives a stride/format computation and gets stored into the frame
 * descriptor); the real firmware's VI->VENC feeder always passes a real
 * pointer here. Passing NULL is why a real hardware encode job hung
 * forever.
 *
 * Must be a VIRTUAL address, NOT physical - confirmed 2026-08-05 at the
 * instruction level: a core dump with a physical UV address crashed inside
 * AKV_Encoder_Process on a plain `ldrh r2,[r3,#2]!`, a genuine ARM CPU load
 * dereferencing this pointer directly (gdb disassembly of the faulting PC;
 * r3 at fault time was our computed physical address, confirming it really
 * was being read, not just stored). A physical DRAM address is never
 * mapped into this process's address space, so any direct CPU load faults
 * immediately. This is unlike the Y-plane pointer, which
 * ak_venc_encode_frame's own decompile shows genuinely DOES get translated
 * virtual->physical internally via ak_mem_dma_vaddr2paddr before use - that
 * part is correct as-is and needs no caller-side translation. An earlier
 * theory (now disproven) held the opposite - that UV needed physical
 * translation too - based on a misdiagnosed crash that was actually caused
 * by an unrelated bug (the Y pointer being garbage due to AnykaViFrame's
 * struct layout being wrong, fixed the same round; see anyka_capture.c). */
int ak_venc_encode_frame(
    unsigned int handle_id, void *yuv_vaddr, int param3, void *uv_vaddr,
    AnykaVencStream *out);
int ak_venc_release_stream(unsigned int handle_id, AnykaVencStream *stream);
int ak_venc_request_idr(unsigned int handle_id);
int ak_venc_close(unsigned int handle_id);
const char *ak_venc_get_version(void);

/* ---------------------------------------------------------------------- *
 * Audio input/encode (libplat_ai.so, libmpi_aenc.so) - reverse-engineered
 * 2026-08-06 to the same standard as VI/VENC (real decompiled validation
 * logic, not the looser reference-header pass noted in SDK_API_NOTES.md).
 * ---------------------------------------------------------------------- */

/* Params for ak_ai_open - byte-accurate, confirmed from
 * check_ai_open_param's own decompile (libplat_ai.so 0x12dc0), which is
 * called internally by ak_ai_open before touching hardware:
 *   sample_rate: one of 8000/11025/12000/16000/22050/24000/32000/44100/48000
 *   sample_bits: MUST be 16 (any other value rejected outright)
 *   channels: 1 (mono) or 2 (stereo) - mono ONLY valid when dev_id==0
 *             ("only adc support mono" - other devices reject mono)
 *   dev_id: 0-3 (this SoC exposes up to 4 audio input devices/channels) */
typedef struct {
    uint32_t sample_rate;
    uint32_t sample_bits;
    uint32_t channels;
    uint32_t dev_id;
} AnykaAiParam;

/* Params for ak_aenc_open - same 4-field shape as AnykaAiParam but the
 * last field is a codec selector, not a device id. Confirmed from
 * ak_aenc_open's own decompile (libmpi_aenc.so 0x12584) AND its internal
 * codec dispatch table (FUN_00011ad4, called from ak_aenc_open): codec_type
 * 2=MP3, 3=AMR (mono+8000Hz only - matches AMR narrowband exactly),
 * 4=AAC, 0x11/0x12=G.711 (both accept 8000 or 16000 Hz - which of the two
 * is A-law vs u-law is NOT yet determined from the decompile alone, both
 * dispatch through the same _SD_G711_Encode_login(0) call with no visible
 * differentiating argument at this call site - determine empirically on
 * real hardware if it matters for interop). sample_bits must be 16 (same
 * check as AnykaAiParam). Valid codec_type range is 1-22 in general, but
 * only 2/3/4/0x11/0x12 have been traced to real codec backends - the rest
 * exist in the validation range check but weren't chased further. */
typedef struct {
    uint32_t sample_rate;
    uint32_t sample_bits;
    uint32_t channels;
    uint32_t codec_type;
} AnykaAencParam;
#define ANYKA_AENC_CODEC_MP3    2
#define ANYKA_AENC_CODEC_AMR    3
#define ANYKA_AENC_CODEC_AAC    4
#define ANYKA_AENC_CODEC_G711_A 0x11 /* A-law vs u-law unconfirmed - see above */
#define ANYKA_AENC_CODEC_G711_B 0x12

/* Shared frame struct - used for ak_ai_get_frame's output AND both the
 * input to ak_aenc_send_frame and the output of ak_aenc_get_stream (all
 * three confirmed to fill/read this exact same 5-word shape via their own
 * decompiles: data pointer, byte length, then a field pair that behaves
 * like a 64-bit timestamp, then a trailing sequence/frame-type word).
 * Caller must zero *frame (specifically the `data` field) before each
 * call - ak_ai_get_frame explicitly rejects a non-NULL `data` field as
 * "frame already has data" at entry, same defensive pattern as the video
 * path's AnykaVencStream. */
typedef struct {
    void *data;
    uint32_t len;
    uint32_t ts_lo;
    uint32_t ts_hi;
    uint32_t seq;
} AnykaAudioFrame;

int ak_ai_open(AnykaAiParam *param, int *handle_id_out);
int ak_ai_start_capture(unsigned int handle_id);
int ak_ai_stop_capture(unsigned int handle_id);
/* block_retry: 0 = try once and return immediately if no data ready; 1 =
 * retry internally up to 32 times with a 10ms sleep between (~320ms max
 * wait) - NOT a real millisecond timeout value despite the reference
 * header's naming, confirmed from ak_ai_get_frame's own decompile
 * (libplat_ai.so 0x147a0). */
int ak_ai_get_frame(unsigned int handle_id, AnykaAudioFrame *frame_out, int block_retry);
int ak_ai_release_frame(unsigned int handle_id, AnykaAudioFrame *frame);
int ak_ai_close(unsigned int handle_id);

int ak_aenc_open(AnykaAencParam *param, int *handle_id_out);

/* block_flag same 0/1 meaning as ak_ai_get_frame's block_retry (confirmed
 * both ak_aenc_send_frame and ak_aenc_get_stream reject block_flag > 1 -
 * libmpi_aenc.so 0x130ac/0x13708). pcm_in for
 * send_frame can be passed straight through from ak_ai_get_frame's output -
 * same struct shape, no repacking needed. */
int ak_aenc_send_frame(unsigned int handle_id, AnykaAudioFrame *pcm_in, unsigned int block_flag);
int ak_aenc_get_stream(unsigned int handle_id, AnykaAudioFrame *stream_out, unsigned int block_flag);
int ak_aenc_release_stream(unsigned int handle_id, AnykaAudioFrame *stream);
int ak_aenc_close(unsigned int handle_id);

/* ---------------------------------------------------------------------- *
 * DMA memory pool (libplat_mem.so) - VI/VENC buffers must come from here,
 * not malloc(), since ak_venc_encode_frame resolves the input pointer to a
 * physical address via ak_mem_dma_vaddr2paddr internally.
 * ---------------------------------------------------------------------- */
void *ak_mem_dma_alloc_(int pool, unsigned int size, const char *tag, unsigned int ts);
void ak_mem_dma_free(void *ptr);
int ak_mem_dma_vaddr2paddr(void *vaddr, unsigned int *paddr_out);

/* REQUIRED before any DMA allocation (ak_mem_dma_alloc_, and anything that
 * calls it internally like ak_vi_set_dev_attr's isp_3D_NR_create path) -
 * confirmed 2026-08-05 by decompiling libplat_mem.so: this is the only
 * place mem_dma_list's circular self-pointers get set up
 * (mem_dma_list.next = mem_dma_list.prev = &mem_dma_list). Skipping it
 * leaves that list zeroed, so the first real DMA alloc walks a null
 * pointer while splicing itself into the list - this is what crashed
 * anyka-rtsp-poc twice (ion_alloc <- isp_3D_NR_create <- ak_vi_set_dev_attr),
 * not anything ISP/sensor-state related as first assumed. Nothing in
 * libplat_mem.so calls this automatically (its library constructor only
 * does the standard __register_frame_info EH-frame setup) - the real
 * anyka_ipc must call this itself very early in its own startup, well
 * before any VI/ISP setup. trace_flag/dma_trace_flag are debug-logging
 * toggles (each must be 0 or 1); pass 0,0 for no extra tracing. */
int ak_mem_init(unsigned int trace_flag, unsigned int dma_trace_flag);

/* ---------------------------------------------------------------------- *
 * On-Screen Display / text overlay (libapp_osd_ex.so high-level API,
 * delegates internally to libmpi_osd.so). Reverse-engineered 2026-08-06
 * from anyka_ipc's own osd_thread (spawned by ak_app_osd_init) - see
 * ../docs/osd_overlay.md for the full writeup, including which parts are
 * confirmed vs. best-effort (draw_str's string encoding in particular -
 * anyka_ipc's own decompiled code calls its buffer a "wide string" but
 * the exact encoding wasn't independently confirmed byte-for-byte).
 *
 * Key behavior confirmed via decompile: once ak_osd_ex_draw_str is
 * called, the ISP/VI hardware burns the resulting canvas into every
 * subsequently captured frame CONTINUOUSLY with no further per-frame
 * work - callers only need to call draw_str again when the displayed
 * content actually changes (e.g. once per second for a clock), not once
 * per video frame.
 * ---------------------------------------------------------------------- */

/* Sets the font bitmap file + point size used by ak_osd_ex_draw_str.
 * Must be called once before any other ak_osd_ex_* call. Real on-device
 * font file confirmed present at /usr/local/ak_font_16.bin. */
int ak_osd_ex_set_font_file(unsigned int font_size, const char *font_path);

/* Queries the max OSD canvas size for a VI channel. Confirmed from
 * decompile: internally hard-clamped to 1024px wide for even/main
 * channels or 640px for odd/sub channels, regardless of actual video
 * resolution - not a simple passthrough of the channel's real size. */
int ak_osd_ex_get_max_rect(unsigned int channel, unsigned int *width_out, unsigned int *height_out);

/* Initializes the OSD subsystem globally (zero arguments) - MUST be
 * called before ak_osd_ex_set_rect (and, transitively, before
 * ak_osd_ex_draw_str). Confirmed 2026-08-06 via decompile of
 * ak_osd_create_canvas (libmpi_osd.so): its very first check is a global
 * init flag written ONLY by ak_osd_init (libmpi_osd.so), which is called
 * ONLY by this function (libapp_osd_ex.so) - there is no lazy/automatic
 * init anywhere else. Without calling this first, EVERY ak_osd_ex_set_rect
 * call fails with status 0x11000000 ("OSD is not init") regardless of
 * what arguments it's given - this was the real cause of an initial
 * real-hardware failure in this project, not an argument-count/order
 * problem as first suspected. ak_osd_ex_set_font_file does NOT depend on
 * this (only checks file accessibility), so call ordering between the
 * two doesn't matter, but this must precede any set_rect call. */
int ak_osd_ex_init(void);

/* Creates/positions OSD region `rect_id` (0-2 per channel - up to 3
 * simultaneous regions) at screen-space (x,y) with the given (width,
 * height) - top-left origin. Must be called before ak_osd_ex_draw_str
 * for that (channel,rect_id) pair, and after ak_osd_ex_init (see above).
 * anyka_ipc's own clock overlay uses rect_id=1, not 0 - mirrored by this
 * project for consistency, in case rect_id 0 has different default/
 * reserved behavior (not independently confirmed either way).
 *
 * Exact 6-parameter signature confirmed 2026-08-06 via full decompile
 * (libapp_osd_ex.so 0x1195c) - an earlier guess had added extra
 * color/alpha parameters, which turned out to be wrong: this function
 * takes exactly these 6 args and internally hardcodes color=0/alpha=0
 * in the 8-word struct it builds for ak_osd_create_canvas, regardless of
 * caller input - there is no way to set color/alpha through this call at
 * all. Also note: THIS function's own parameter order is
 * width-then-height, but it writes them into the downstream struct as
 * height-then-width - confirmed from disassembly, not guessed. Return
 * value is ak_osd_create_canvas's status code, forwarded transparently
 * (0 = success). */
int ak_osd_ex_set_rect(unsigned int channel, unsigned int rect_id, unsigned int x, unsigned int y,
                        unsigned int width, unsigned int height);

/* Renders `str` into the region at offset (x,y) WITHIN that region (not
 * screen-space - screen position comes from ak_osd_ex_set_rect above).
 * `str`/`len_chars` - anyka_ipc's own decompiled code refers to this
 * buffer as a "wide string"; treated here as UTF-16LE (2 bytes/char),
 * which is a correct encoding for the plain-ASCII subset (digits,
 * ':','-',' ') this project actually draws, whether or not the real
 * firmware's wider Unicode/multi-byte-locale handling matches exactly -
 * unconfirmed beyond the ASCII case. Internally ends with
 * ak_osd_set_region_to_vi (libmpi_osd.so) - the only "push to hardware"
 * step needed, already included in this call. */
int ak_osd_ex_draw_str(unsigned int channel, unsigned int rect_id, unsigned int x, unsigned int y,
                        const void *str, unsigned int len_chars);

/* ---------------------------------------------------------------------- *
 * Common plumbing used across all Anyka SDK libraries.
 * ---------------------------------------------------------------------- */
int ak_print(int module, int level, const char *fmt, ...);
unsigned int ak_get_os_timestamp(void);

#ifdef __cplusplus
}
#endif

#endif /* ANYKA_SDK_H */
