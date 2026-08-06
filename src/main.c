/*
 * anyka-rtsp-poc: a standalone RTSP server for the Tuya/Anyka AK3918EV331
 * camera, using the real on-device Anyka SDK libraries for capture + the
 * hardware H.264 encoder, and SmolRTSP for the RTSP/RTP protocol layer.
 *
 * DELIBERATE POC SCOPE (see README.md):
 *  - Runs ALONGSIDE the existing (patched) anyka_ipc, on a different port
 *    (default 8554) - does not touch anyka_ipc, does not feed the hardware
 *    watchdog itself (anyka_ipc's own wdt_thread keeps doing that). This
 *    means a crash here can't brick anything or trigger the 15s hw reset.
 *  - Multiple simultaneous clients (2026-08-06): each accepted connection
 *    runs in its own detached thread (client_thread_main below); a single
 *    shared producer thread (media_broadcast.c) pulls frames from the SDK
 *    once and fans out copies to each client's own queue, since the SDK
 *    wrappers themselves are single-current-frame singletons, not safe to
 *    call from multiple threads directly.
 *  - TCP-interleaved transport only (no UDP).
 */
#include "anyka_audio.h"
#include "anyka_capture.h"
#include "anyka_ptz.h"
#include "media_broadcast.h"
#include "onvif_server.h"
#include "rtsp_session.h"
#include "ws_discovery.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#define DEFAULT_PORT 8554
#define DEFAULT_ONVIF_PORT 8080
#define DEFAULT_WIDTH 1280
#define DEFAULT_HEIGHT 720
#define DEFAULT_FPS 15
#define DEFAULT_BITRATE 10000000

static volatile sig_atomic_t g_shutdown = 0;

static void on_sigint(int sig) {
    (void)sig;
    g_shutdown = 1;
}

typedef struct {
    int client_fd;
    AnykaCaptureConfig cfg;
} ClientThreadArg;

static void *client_thread_main(void *arg_ptr) {
    ClientThreadArg *arg = arg_ptr;
    rtsp_handle_client(arg->client_fd, &arg->cfg);
    close(arg->client_fd);
    fprintf(stderr, "anyka-rtsp-poc: client disconnected\n");
    free(arg);
    return NULL;
}

int main(int argc, char **argv) {
    AnykaCaptureConfig cfg = {
        .width = DEFAULT_WIDTH,
        .height = DEFAULT_HEIGHT,
        .fps = DEFAULT_FPS,
        .bitrate_bps = DEFAULT_BITRATE,
    };
    int port = DEFAULT_PORT;
    int onvif_port = DEFAULT_ONVIF_PORT;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            port = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--onvif-port") == 0 && i + 1 < argc) {
            onvif_port = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--width") == 0 && i + 1 < argc) {
            cfg.width = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--height") == 0 && i + 1 < argc) {
            cfg.height = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--fps") == 0 && i + 1 < argc) {
            cfg.fps = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--bitrate") == 0 && i + 1 < argc) {
            cfg.bitrate_bps = atoi(argv[++i]);
        } else {
            fprintf(stderr,
                    "Usage: %s [--port N] [--onvif-port N] [--width N] [--height N] "
                    "[--fps N] [--bitrate N]\n",
                    argv[0]);
            return 1;
        }
    }

    signal(SIGINT, on_sigint);
    signal(SIGTERM, on_sigint);
    signal(SIGPIPE, SIG_IGN); /* a client disconnecting mid-write must not kill us */

    struct timeval now;
    gettimeofday(&now, NULL);
    srand((unsigned int)(now.tv_sec ^ now.tv_usec)); /* required by SmolRTSP_RtpTransport_new */

    fprintf(stderr, "anyka-rtsp-poc: initializing capture (%dx%d @ %dfps, %d bps)\n",
            cfg.width, cfg.height, cfg.fps, cfg.bitrate_bps);
    if (anyka_capture_init(&cfg) != 0) {
        fprintf(stderr, "anyka-rtsp-poc: capture init failed, aborting\n");
        return 1;
    }

    /* Non-fatal if it fails to start - the camera just stays in whatever
     * mode anyka_capture_init left it in (day, IR-cut in, IR LED off). */
    anyka_capture_start_auto_daynight();

    /* Audio capture+encode pipeline (2026-08-06) - consumed by
     * media_broadcast.c's single producer thread (below), not directly by
     * client threads (see that file's header comment for why: the SDK
     * wrappers are single-current-frame singletons, not safe for
     * concurrent callers). Deliberately NOT starting
     * anyka_audio_start_test_thread() here - it would race the broadcast
     * producer thread for the same ak_ai_/ak_aenc_ handles. That function
     * is kept in anyka_audio.c for standalone debugging, just not wired to
     * run by default. Non-fatal if init fails (video keeps working). */
    if (anyka_audio_init() != 0) {
        fprintf(stderr, "anyka-rtsp-poc: audio init failed, continuing video-only\n");
    }

    if (media_broadcast_start() != 0) {
        fprintf(stderr, "anyka-rtsp-poc: media broadcast thread failed to start, aborting\n");
        anyka_capture_deinit();
        return 1;
    }

    /* PTZ (2026-08-06) - opens /dev/motor0/1 only, does not send the INIT
     * ioctl itself (see anyka_ptz.c). Non-fatal if it fails (e.g. the
     * devices are busy/exclusively held elsewhere) - PTZ just won't work,
     * video/audio are unaffected. */
    if (anyka_ptz_init() != 0) {
        fprintf(stderr, "anyka-rtsp-poc: PTZ init failed, continuing without PTZ\n");
    }

    /* Minimal ONVIF layer (2026-08-06) - WS-Discovery so NVRs can find this
     * camera, plus a small SOAP service (device info, media/stream URI,
     * PTZ) on onvif_port. See onvif_server.c's header comment for exactly
     * what's implemented - this is intentionally not spec-complete.
     * Non-fatal if either fails to start (falls back to RTSP-only, same
     * as today). */
    ws_discovery_start(onvif_port);
    if (onvif_server_start(onvif_port, port) != 0) {
        fprintf(stderr, "anyka-rtsp-poc: ONVIF server failed to start, continuing without it\n");
    }

    int listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd < 0) {
        perror("socket");
        anyka_capture_deinit();
        return 1;
    }

    int reuse = 1;
    setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons((uint16_t)port);

    if (bind(listen_fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        perror("bind");
        close(listen_fd);
        anyka_capture_deinit();
        return 1;
    }

    if (listen(listen_fd, 4) != 0) {
        perror("listen");
        close(listen_fd);
        anyka_capture_deinit();
        return 1;
    }

    fprintf(stderr, "anyka-rtsp-poc: listening on rtsp://0.0.0.0:%d/video\n", port);

    while (!g_shutdown) {
        struct sockaddr_in client_addr;
        socklen_t client_len = sizeof(client_addr);
        int client_fd = accept(listen_fd, (struct sockaddr *)&client_addr, &client_len);
        if (client_fd < 0) {
            if (g_shutdown) {
                break;
            }
            perror("accept");
            continue;
        }

        int nodelay = 1;
        setsockopt(client_fd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));

        fprintf(stderr, "anyka-rtsp-poc: client connected from %s:%d\n",
                inet_ntoa(client_addr.sin_addr), ntohs(client_addr.sin_port));

        ClientThreadArg *arg = malloc(sizeof(*arg));
        if (!arg) {
            fprintf(stderr, "anyka-rtsp-poc: out of memory, dropping client\n");
            close(client_fd);
            continue;
        }
        arg->client_fd = client_fd;
        arg->cfg = cfg;

        pthread_t tid;
        if (pthread_create(&tid, NULL, client_thread_main, arg) != 0) {
            perror("anyka-rtsp-poc: pthread_create");
            close(client_fd);
            free(arg);
            continue;
        }
        pthread_detach(tid);
    }

    fprintf(stderr, "anyka-rtsp-poc: shutting down\n");
    close(listen_fd);
    anyka_ptz_deinit();
    anyka_capture_deinit();
    return 0;
}
