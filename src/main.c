/*
 * anyka-rtsp-poc: a standalone RTSP server for the Tuya/Anyka AK3918EV331
 * camera, using the real on-device Anyka SDK libraries for capture + the
 * hardware H.264 encoder, and SmolRTSP for the RTSP/RTP protocol layer.
 *
 * DELIBERATE POC SCOPE (see README.md):
 *  - Designed to run ALONGSIDE the existing (patched) anyka_ipc (different
 *    port, default 8554) without touching it - but per explicit user
 *    direction (2026-08-06) this project is now the sole application
 *    actually run on this specific device; anyka_ipc is deliberately not
 *    started. The hardware watchdog (normally fed by anyka_ipc's own
 *    wdt_thread) is therefore not being fed by anything - confirmed
 *    non-fatal on this device (memory `phase-6-network-investigation.md`:
 *    the HW watchdog was found NOT enabled by default), but revisit this
 *    if that config ever changes.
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
#include "anyka_config.h"
#include "anyka_osd.h"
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

/* Only allows characters that make sense in a hostname/IP (alnum, '.',
 * '-', ':' for a literal IPv6 address) - `ntp_server` ultimately comes
 * from a config file on the SD card, which is locally/physically
 * controlled rather than network-facing input, but this is still built
 * into a shell command below (system()), so reject anything that isn't
 * plainly a hostname/address rather than trust it blindly. */
static int looks_like_safe_host(const char *s) {
    if (*s == '\0') {
        return 0;
    }
    for (const char *p = s; *p; p++) {
        if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') ||
              *p == '.' || *p == '-' || *p == ':')) {
            return 0;
        }
    }
    return 1;
}

/* Camera has no RTC battery - clock resets to 1980-01-01 every boot
 * (matters for OSD timestamps, RTSP/log timestamps, and ONVIF
 * GetSystemDateAndTime). Shells out to the on-device busybox ntpd's
 * one-shot query-and-set mode (`-q -p <server>`, confirmed present at
 * /usr/sbin/ntpd) rather than implementing an NTP client ourselves -
 * simpler and this project already shells out for GPIO control
 * (anyka_capture.c), same established pattern. Non-fatal if it fails or
 * NTP_SERVER isn't configured - video/audio/etc. all work regardless,
 * only the displayed/logged timestamps would be wrong. */
static void sync_clock_from_ntp(const char *ntp_server) {
    if (ntp_server[0] == '\0') {
        fprintf(stderr, "anyka-rtsp-poc: no NTP_SERVER configured, clock not synced "
                        "(see device_config.env)\n");
        return;
    }
    if (!looks_like_safe_host(ntp_server)) {
        fprintf(stderr, "anyka-rtsp-poc: NTP_SERVER '%s' contains unexpected characters, "
                        "refusing to use it\n",
                ntp_server);
        return;
    }
    char cmd[192];
    snprintf(cmd, sizeof(cmd), "ntpd -q -n -p %s >/tmp/ntpd_sync.log 2>&1", ntp_server);
    fprintf(stderr, "anyka-rtsp-poc: syncing clock from NTP server %s...\n", ntp_server);
    int ret = system(cmd);
    if (ret != 0) {
        fprintf(stderr, "anyka-rtsp-poc: ntpd sync failed (exit %d), continuing with "
                        "whatever clock the device already has - see /tmp/ntpd_sync.log\n",
                ret);
    } else {
        fprintf(stderr, "anyka-rtsp-poc: clock synced\n");
    }
}

/* Re-syncs periodically, not just once at startup - per explicit user
 * request: cheap embedded RTC-less clocks (or even the local software
 * clock drifting without any hardware RTC backing it at all, this
 * device's actual situation) can be quite unstable over hours of
 * uptime, unlike a normal PC's clock. An hour is frequent enough to
 * keep drift visually/practically irrelevant for OSD timestamps and
 * ONVIF GetSystemDateAndTime without needlessly hammering the NTP
 * server. */
#define NTP_RESYNC_INTERVAL_SEC 3600

static char g_ntp_server[ANYKA_CONFIG_FIELD_SIZE];

static void *ntp_sync_thread(void *arg) {
    (void)arg;
    for (;;) {
        sync_clock_from_ntp(g_ntp_server);
        struct timespec ts = {NTP_RESYNC_INTERVAL_SEC, 0};
        nanosleep(&ts, NULL);
    }
    return NULL; /* unreachable */
}

static void start_ntp_sync(const char *ntp_server) {
    if (ntp_server[0] == '\0') {
        fprintf(stderr, "anyka-rtsp-poc: no NTP_SERVER configured, clock not synced "
                        "(see device_config.env)\n");
        return;
    }
    snprintf(g_ntp_server, sizeof(g_ntp_server), "%s", ntp_server);
    pthread_t tid;
    if (pthread_create(&tid, NULL, ntp_sync_thread, NULL) != 0) {
        fprintf(stderr, "anyka-rtsp-poc: failed to create NTP sync thread\n");
        return;
    }
    pthread_detach(tid);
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

    /* Config file on the SD card (see anyka_config.h) - NTP server and
     * ONVIF credentials. Loaded before anything else needs it; missing
     * file is not an error, just means those features stay disabled. */
    AnykaDeviceConfig device_cfg;
    anyka_config_load(&device_cfg);
    start_ntp_sync(device_cfg.ntp_server);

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

    /* OSD timestamp overlay (2026-08-06) - needs the VI channel already
     * configured (ak_osd_ex_get_max_rect depends on ak_vi_get_chn_attr),
     * so must come after anyka_capture_init. Non-fatal if it fails -
     * video keeps working either way, just without the overlay. */
    if (anyka_osd_init() == 0) {
        anyka_osd_start_clock();
    } else {
        fprintf(stderr, "anyka-rtsp-poc: OSD init failed, continuing without overlay\n");
    }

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
    if (onvif_server_start(onvif_port, port, device_cfg.onvif_user, device_cfg.onvif_password) !=
        0) {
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
    anyka_osd_deinit();
    anyka_ptz_deinit();
    anyka_capture_deinit();
    return 0;
}
