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
 *  - One client at a time, blocking accept loop.
 *  - Video only, H.264, TCP-interleaved transport only.
 */
#include "anyka_audio.h"
#include "anyka_capture.h"
#include "rtsp_session.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#define DEFAULT_PORT 8554
#define DEFAULT_WIDTH 1280
#define DEFAULT_HEIGHT 720
#define DEFAULT_FPS 15
#define DEFAULT_BITRATE 10000000

static volatile sig_atomic_t g_shutdown = 0;

static void on_sigint(int sig) {
    (void)sig;
    g_shutdown = 1;
}

int main(int argc, char **argv) {
    AnykaCaptureConfig cfg = {
        .width = DEFAULT_WIDTH,
        .height = DEFAULT_HEIGHT,
        .fps = DEFAULT_FPS,
        .bitrate_bps = DEFAULT_BITRATE,
    };
    int port = DEFAULT_PORT;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            port = atoi(argv[++i]);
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
                    "Usage: %s [--port N] [--width N] [--height N] [--fps N] [--bitrate N]\n",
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

    /* Audio capture+encode pipeline (2026-08-06) - now consumed directly
     * by rtsp_session.c's per-connection loop as a second RTP media track
     * (anyka_audio_get_frame with block_retry=0, non-blocking, so it never
     * stalls video delivery). Deliberately NOT starting
     * anyka_audio_start_test_thread() here anymore - it and the RTSP loop
     * would both dequeue from the same ak_ai_/ak_aenc_ handles
     * concurrently, corrupting/splitting the stream between two
     * consumers. That function is kept in anyka_audio.c for standalone
     * debugging (e.g. temporarily swapping it back in if the RTSP audio
     * path itself is suspected of the problem), just not wired to run by
     * default anymore. Non-fatal if init fails (video keeps working). */
    if (anyka_audio_init() != 0) {
        fprintf(stderr, "anyka-rtsp-poc: audio init failed, continuing video-only\n");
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

    if (listen(listen_fd, 1) != 0) {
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

        /* Single client at a time by construction (see README.md) - this
         * blocks here until the client disconnects or tears down. */
        rtsp_handle_client(client_fd, &cfg);

        close(client_fd);
        fprintf(stderr, "anyka-rtsp-poc: client disconnected\n");
    }

    fprintf(stderr, "anyka-rtsp-poc: shutting down\n");
    close(listen_fd);
    anyka_capture_deinit();
    return 0;
}
