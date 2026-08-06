#include "anyka_audio.h"
#include "anyka_sdk.h"

#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

/* dev_id 0 is the only one confirmed to support mono capture (per
 * check_ai_open_param's decompile - see anyka_sdk.h). 8000Hz/16-bit/mono
 * matches G.711's classic constraints (codec_type 0x11/0x12 in
 * ak_aenc_open only accept 8000 or 16000 Hz) and is also the only sample
 * rate RTP's well-known static payload types (0=PCMU, 8=PCMA) support -
 * using it keeps interop simple, no dynamic payload type negotiation
 * needed once this is wired into RTSP. */
#define ANYKA_AI_DEV 0
#define ANYKA_AUDIO_SAMPLE_RATE 8000
#define ANYKA_AUDIO_SAMPLE_BITS 16
#define ANYKA_AUDIO_CHANNELS 1

static pthread_mutex_t g_audio_mutex = PTHREAD_MUTEX_INITIALIZER;

static int g_ai_open = 0;
static int g_ai_handle = -1;
static int g_ai_capturing = 0;
static int g_aenc_handle = -1;

static AnykaAudioFrame g_cur_pcm_frame;
static int g_have_pcm_frame = 0;
static AnykaAudioFrame g_cur_enc_frame;
static int g_have_enc_frame = 0;

static int g_test_thread_active = 0;

int anyka_audio_init(void) {
    memset(&g_cur_pcm_frame, 0, sizeof(g_cur_pcm_frame));
    memset(&g_cur_enc_frame, 0, sizeof(g_cur_enc_frame));

    AnykaAiParam ai_param;
    memset(&ai_param, 0, sizeof(ai_param));
    ai_param.sample_rate = ANYKA_AUDIO_SAMPLE_RATE;
    ai_param.sample_bits = ANYKA_AUDIO_SAMPLE_BITS;
    ai_param.channels = ANYKA_AUDIO_CHANNELS;
    ai_param.dev_id = ANYKA_AI_DEV;

    if (ak_ai_open(&ai_param, &g_ai_handle) != 0) {
        fprintf(stderr, "anyka_audio: ak_ai_open failed\n");
        return -1;
    }
    g_ai_open = 1;

    if (ak_ai_start_capture((unsigned int)g_ai_handle) != 0) {
        fprintf(stderr, "anyka_audio: ak_ai_start_capture failed\n");
        goto fail;
    }
    g_ai_capturing = 1;

    AnykaAencParam aenc_param;
    memset(&aenc_param, 0, sizeof(aenc_param));
    aenc_param.sample_rate = ANYKA_AUDIO_SAMPLE_RATE;
    aenc_param.sample_bits = ANYKA_AUDIO_SAMPLE_BITS;
    aenc_param.channels = ANYKA_AUDIO_CHANNELS;
    /* UNVERIFIED which of these two is A-law vs u-law - see anyka_sdk.h.
     * Picked G711_A first; if the encoded audio sounds wrong/distorted on
     * a real player, try ANYKA_AENC_CODEC_G711_B instead (one-line swap). */
    aenc_param.codec_type = ANYKA_AENC_CODEC_G711_A;

    if (ak_aenc_open(&aenc_param, &g_aenc_handle) != 0) {
        fprintf(stderr, "anyka_audio: ak_aenc_open failed\n");
        goto fail;
    }

    fprintf(stderr, "anyka_audio: initialized %dHz %dch %dbit, ai_handle=%d aenc_handle=%d\n",
            ANYKA_AUDIO_SAMPLE_RATE, ANYKA_AUDIO_CHANNELS, ANYKA_AUDIO_SAMPLE_BITS,
            g_ai_handle, g_aenc_handle);
    return 0;

fail:
    if (g_ai_capturing) {
        ak_ai_stop_capture((unsigned int)g_ai_handle);
        g_ai_capturing = 0;
    }
    if (g_ai_open) {
        ak_ai_close((unsigned int)g_ai_handle);
        g_ai_open = 0;
    }
    return -1;
}

int anyka_audio_get_frame(uint8_t **data, size_t *size, int block_retry) {
    if (g_have_pcm_frame || g_have_enc_frame) {
        fprintf(stderr, "anyka_audio: get_frame called before releasing the previous one\n");
        return -1;
    }

    pthread_mutex_lock(&g_audio_mutex);

    memset(&g_cur_pcm_frame, 0, sizeof(g_cur_pcm_frame));
    int ret = ak_ai_get_frame((unsigned int)g_ai_handle, &g_cur_pcm_frame, block_retry);
    if (ret != 0) {
        pthread_mutex_unlock(&g_audio_mutex);
        static int fail_count = 0;
        fail_count++;
        if (fail_count <= 5 || fail_count % 100 == 0) {
            fprintf(stderr, "anyka_audio: ak_ai_get_frame returned 0x%x (fail #%d)\n",
                    ret, fail_count);
        }
        return 1;
    }
    g_have_pcm_frame = 1;

    ret = ak_aenc_send_frame(
        (unsigned int)g_aenc_handle, &g_cur_pcm_frame, (unsigned int)(block_retry ? 1 : 0));
    if (ret != 0) {
        fprintf(stderr, "anyka_audio: ak_aenc_send_frame failed: 0x%x\n", ret);
        ak_ai_release_frame((unsigned int)g_ai_handle, &g_cur_pcm_frame);
        g_have_pcm_frame = 0;
        pthread_mutex_unlock(&g_audio_mutex);
        return 1;
    }
    ak_ai_release_frame((unsigned int)g_ai_handle, &g_cur_pcm_frame);
    g_have_pcm_frame = 0;

    memset(&g_cur_enc_frame, 0, sizeof(g_cur_enc_frame));
    ret = ak_aenc_get_stream(
        (unsigned int)g_aenc_handle, &g_cur_enc_frame, (unsigned int)(block_retry ? 1 : 0));
    pthread_mutex_unlock(&g_audio_mutex);

    if (ret != 0 || g_cur_enc_frame.data == NULL || g_cur_enc_frame.len == 0) {
        static int fail_count = 0;
        fail_count++;
        if (fail_count <= 5 || fail_count % 100 == 0) {
            fprintf(stderr, "anyka_audio: ak_aenc_get_stream ret=0x%x data=%p len=%u (fail #%d)\n",
                    ret, g_cur_enc_frame.data, g_cur_enc_frame.len, fail_count);
        }
        return 1;
    }
    g_have_enc_frame = 1;

    *data = (uint8_t *)g_cur_enc_frame.data;
    *size = g_cur_enc_frame.len;
    return 0;
}

void anyka_audio_release_frame(void) {
    pthread_mutex_lock(&g_audio_mutex);
    if (g_have_enc_frame) {
        ak_aenc_release_stream((unsigned int)g_aenc_handle, &g_cur_enc_frame);
        g_have_enc_frame = 0;
    }
    if (g_have_pcm_frame) {
        ak_ai_release_frame((unsigned int)g_ai_handle, &g_cur_pcm_frame);
        g_have_pcm_frame = 0;
    }
    pthread_mutex_unlock(&g_audio_mutex);
}

void anyka_audio_deinit(void) {
    g_test_thread_active = 0;
    anyka_audio_release_frame();
    if (g_aenc_handle >= 0) {
        ak_aenc_close((unsigned int)g_aenc_handle);
        g_aenc_handle = -1;
    }
    if (g_ai_capturing) {
        ak_ai_stop_capture((unsigned int)g_ai_handle);
        g_ai_capturing = 0;
    }
    if (g_ai_open) {
        ak_ai_close((unsigned int)g_ai_handle);
        g_ai_open = 0;
    }
}

static void *audio_test_thread(void *arg) {
    (void)arg;
    fprintf(stderr, "anyka_audio: test thread started\n");
    int frame_count = 0;
    size_t total_bytes = 0;
    while (g_test_thread_active) {
        uint8_t *data;
        size_t size;
        int ret = anyka_audio_get_frame(&data, &size, 1);
        if (ret == 0) {
            frame_count++;
            total_bytes += size;
            if (frame_count <= 5 || frame_count % 100 == 0) {
                fprintf(stderr, "  [audio] frame #%d, size=%zu, total_bytes=%zu\n",
                        frame_count, size, total_bytes);
            }
            anyka_audio_release_frame();
        } else if (ret < 0) {
            fprintf(stderr, "anyka_audio: test thread got a hard error, stopping\n");
            break;
        }
        /* ret==1 (no frame ready): ak_ai_get_frame's own internal retry
         * already waited up to ~320ms (block_retry=1), no extra sleep
         * needed here. */
    }
    fprintf(stderr, "anyka_audio: test thread exiting, captured %d frames, %zu bytes total\n",
            frame_count, total_bytes);
    return NULL;
}

int anyka_audio_start_test_thread(void) {
    if (g_test_thread_active) {
        return 0;
    }
    g_test_thread_active = 1;
    pthread_t tid;
    if (pthread_create(&tid, NULL, audio_test_thread, NULL) != 0) {
        fprintf(stderr, "anyka_audio: failed to create test thread\n");
        g_test_thread_active = 0;
        return -1;
    }
    pthread_detach(tid);
    return 0;
}
