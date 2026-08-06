#include "media_broadcast.h"
#include "anyka_audio.h"
#include "anyka_capture.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MAX_MEDIA_SINKS 4 /* cap concurrent streaming clients, per user request */
#define VIDEO_QUEUE_CAP 4 /* video frames are tens of KB - keep this small */
#define AUDIO_QUEUE_CAP 16 /* audio frames are ~256B - can afford more headroom */

typedef struct {
    uint8_t *data;
    size_t size;
    int is_keyframe;
} QueuedVideoFrame;

typedef struct {
    uint8_t *data;
    size_t size;
} QueuedAudioFrame;

struct MediaSink {
    pthread_mutex_t lock;
    bool wants_video;
    bool wants_audio;

    QueuedVideoFrame video_q[VIDEO_QUEUE_CAP];
    int video_head;
    int video_count;

    QueuedAudioFrame audio_q[AUDIO_QUEUE_CAP];
    int audio_head;
    int audio_count;
};

/* Registry: a fixed-size slot array protected by g_registry_lock. The
 * producer thread holds this lock for one full broadcast pass (copying one
 * video and/or audio frame into every registered sink) - that's bounded,
 * cheap work (a handful of memcpy+mutex ops), so registration/unregistration
 * never waits long, and it means a sink can never be concurrently freed
 * while the producer is mid-copy into it (register/unregister and the
 * broadcast loop all serialize on the same lock). */
static MediaSink *g_sinks[MAX_MEDIA_SINKS];
static pthread_mutex_t g_registry_lock = PTHREAD_MUTEX_INITIALIZER;

static int g_broadcast_active = 0;

MediaSink *media_sink_register(bool wants_video, bool wants_audio) {
    MediaSink *sink = calloc(1, sizeof(MediaSink));
    if (!sink) {
        return NULL;
    }
    pthread_mutex_init(&sink->lock, NULL);
    sink->wants_video = wants_video;
    sink->wants_audio = wants_audio;

    pthread_mutex_lock(&g_registry_lock);
    for (int i = 0; i < MAX_MEDIA_SINKS; i++) {
        if (g_sinks[i] == NULL) {
            g_sinks[i] = sink;
            pthread_mutex_unlock(&g_registry_lock);
            return sink;
        }
    }
    pthread_mutex_unlock(&g_registry_lock);

    fprintf(stderr, "media_broadcast: registry full (max %d clients), rejecting new sink\n",
            MAX_MEDIA_SINKS);
    pthread_mutex_destroy(&sink->lock);
    free(sink);
    return NULL;
}

void media_sink_unregister(MediaSink *sink) {
    if (!sink) {
        return;
    }

    pthread_mutex_lock(&g_registry_lock);
    for (int i = 0; i < MAX_MEDIA_SINKS; i++) {
        if (g_sinks[i] == sink) {
            g_sinks[i] = NULL;
            break;
        }
    }
    pthread_mutex_unlock(&g_registry_lock);
    /* Past this point the producer thread will never touch `sink` again
     * (it only reaches sinks by walking g_sinks under g_registry_lock). */

    while (sink->video_count > 0) {
        free(sink->video_q[sink->video_head].data);
        sink->video_head = (sink->video_head + 1) % VIDEO_QUEUE_CAP;
        sink->video_count--;
    }
    while (sink->audio_count > 0) {
        free(sink->audio_q[sink->audio_head].data);
        sink->audio_head = (sink->audio_head + 1) % AUDIO_QUEUE_CAP;
        sink->audio_count--;
    }
    pthread_mutex_destroy(&sink->lock);
    free(sink);
}

int media_sink_pop_video(MediaSink *sink, uint8_t **data, size_t *size, int *is_keyframe) {
    pthread_mutex_lock(&sink->lock);
    if (sink->video_count == 0) {
        pthread_mutex_unlock(&sink->lock);
        return 1;
    }
    QueuedVideoFrame f = sink->video_q[sink->video_head];
    sink->video_head = (sink->video_head + 1) % VIDEO_QUEUE_CAP;
    sink->video_count--;
    pthread_mutex_unlock(&sink->lock);

    *data = f.data;
    *size = f.size;
    if (is_keyframe) {
        *is_keyframe = f.is_keyframe;
    }
    return 0;
}

int media_sink_pop_audio(MediaSink *sink, uint8_t **data, size_t *size) {
    pthread_mutex_lock(&sink->lock);
    if (sink->audio_count == 0) {
        pthread_mutex_unlock(&sink->lock);
        return 1;
    }
    QueuedAudioFrame f = sink->audio_q[sink->audio_head];
    sink->audio_head = (sink->audio_head + 1) % AUDIO_QUEUE_CAP;
    sink->audio_count--;
    pthread_mutex_unlock(&sink->lock);

    *data = f.data;
    *size = f.size;
    return 0;
}

static void broadcast_video(const uint8_t *data, size_t size, int is_keyframe) {
    pthread_mutex_lock(&g_registry_lock);
    for (int i = 0; i < MAX_MEDIA_SINKS; i++) {
        MediaSink *s = g_sinks[i];
        if (!s || !s->wants_video) {
            continue;
        }
        uint8_t *copy = malloc(size);
        if (!copy) {
            continue;
        }
        memcpy(copy, data, size);

        pthread_mutex_lock(&s->lock);
        if (s->video_count == VIDEO_QUEUE_CAP) {
            /* Drop the oldest queued frame to make room - a slow client
             * falling behind gets fresher (if less complete) video rather
             * than unbounded memory growth or blocking the producer. */
            free(s->video_q[s->video_head].data);
            s->video_head = (s->video_head + 1) % VIDEO_QUEUE_CAP;
            s->video_count--;
        }
        int idx = (s->video_head + s->video_count) % VIDEO_QUEUE_CAP;
        s->video_q[idx].data = copy;
        s->video_q[idx].size = size;
        s->video_q[idx].is_keyframe = is_keyframe;
        s->video_count++;
        pthread_mutex_unlock(&s->lock);
    }
    pthread_mutex_unlock(&g_registry_lock);
}

static void broadcast_audio(const uint8_t *data, size_t size) {
    pthread_mutex_lock(&g_registry_lock);
    for (int i = 0; i < MAX_MEDIA_SINKS; i++) {
        MediaSink *s = g_sinks[i];
        if (!s || !s->wants_audio) {
            continue;
        }
        uint8_t *copy = malloc(size);
        if (!copy) {
            continue;
        }
        memcpy(copy, data, size);

        pthread_mutex_lock(&s->lock);
        if (s->audio_count == AUDIO_QUEUE_CAP) {
            free(s->audio_q[s->audio_head].data);
            s->audio_head = (s->audio_head + 1) % AUDIO_QUEUE_CAP;
            s->audio_count--;
        }
        int idx = (s->audio_head + s->audio_count) % AUDIO_QUEUE_CAP;
        s->audio_q[idx].data = copy;
        s->audio_q[idx].size = size;
        s->audio_count++;
        pthread_mutex_unlock(&s->lock);
    }
    pthread_mutex_unlock(&g_registry_lock);
}

/* Same pull pattern the old single-client per-connection loop used
 * (anyka_capture_get_frame paced by the sensor/encoder's own real frame
 * rate, anyka_audio_get_frame polled non-blockingly right after) - just
 * broadcasting the result to N sinks instead of writing it to one socket. */
static void *broadcast_thread(void *arg) {
    (void)arg;
    fprintf(stderr, "media_broadcast: producer thread started\n");
    while (g_broadcast_active) {
        uint8_t *vdata;
        size_t vsize;
        int vkey;
        int vret = anyka_capture_get_frame(&vdata, &vsize, &vkey);
        if (vret == 0) {
            broadcast_video(vdata, vsize, vkey);
            anyka_capture_release_frame();
        } else if (vret < 0) {
            fprintf(stderr, "media_broadcast: capture error, producer stopping\n");
            break;
        }

        uint8_t *adata;
        size_t asize;
        int aret = anyka_audio_get_frame(&adata, &asize, 0); /* non-blocking */
        if (aret == 0) {
            broadcast_audio(adata, asize);
            anyka_audio_release_frame();
        }

        if (vret != 0 && aret != 0) {
            /* Neither stream produced anything this pass - avoid busy-spinning. */
            struct timespec ts = {0, 10 * 1000 * 1000}; /* 10ms */
            nanosleep(&ts, NULL);
        }
    }
    fprintf(stderr, "media_broadcast: producer thread exiting\n");
    return NULL;
}

int media_broadcast_start(void) {
    if (g_broadcast_active) {
        return 0;
    }
    g_broadcast_active = 1;
    pthread_t tid;
    if (pthread_create(&tid, NULL, broadcast_thread, NULL) != 0) {
        fprintf(stderr, "media_broadcast: failed to create producer thread\n");
        g_broadcast_active = 0;
        return -1;
    }
    pthread_detach(tid);
    return 0;
}
