/* vdprintf (used by RobustFdWriter_vwritef below) is POSIX.1-2008, not
 * plain C - needs this defined before any header pulls in <stdio.h>. */
#define _GNU_SOURCE

#include "anyka_audio.h"
#include "media_broadcast.h"
#include "rtsp_session.h"

#include <smolrtsp.h>

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <poll.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define VIDEO_PAYLOAD_TYPE 96 /* dynamic RTP payload type */
#define VIDEO_SAMPLE_RATE 90000 /* RTP clock rate for video, RFC standard */

/* Confirmed 2026-08-06 by capturing raw RTP payload bytes on real hardware
 * and decoding the same bytes both as mu-law and A-law: A-law decode gave
 * a ~10x smoother waveform (mean sample-to-sample delta 9.3 vs 98.7 for
 * mu-law - mu-law-decoded A-law data is characteristically harsh/noisy).
 * codec_type 0x11 (ANYKA_AENC_CODEC_G711_A, anyka_audio.c) is A-law, so
 * this uses RTP's well-known static payload type 8 (PCMA/8000) rather
 * than a dynamic one. */
#define AUDIO_PAYLOAD_TYPE 8
#define AUDIO_SAMPLE_RATE 8000 /* matches anyka_audio.c's ANYKA_AUDIO_SAMPLE_RATE */

#define RECV_BUF_SIZE 8192

typedef struct {
    int client_fd;
    uint64_t session_id;
    bool have_session_id;
    bool streaming;
    SmolRTSP_RtpTransport *rtp;
    SmolRTSP_NalTransport *nal;
    /* Audio track - independent of rtp/nal above (own SSRC/sequence via
     * its own SmolRTSP_RtpTransport instance). NULL if the client never
     * SETUP'd the audio track (e.g. an RTSP client that doesn't parse our
     * SDP's second media section, or one that only wants video) - the main
     * loop skips sending audio in that case, video keeps working either
     * way. G.711 needs no NAL-style framing, so this talks straight to
     * SmolRTSP_RtpTransport_send_packet, no wrapper transport needed. */
    SmolRTSP_RtpTransport *audio_rtp;
    /* Set on the first successful PLAY (see RtspSession_play) - this
     * client's own queue in media_broadcast.c's fan-out, populated by the
     * single shared producer thread. NULL until then. */
    MediaSink *sink;
} RtspSession;

/* Plain helper (not part of the interface99 vtable machinery) so
 * rtsp_handle_client can call it directly without relying on how
 * interface99's Controller-extends-Droppable dynamic dispatch behaves for
 * a locally-defined type - avoids a class of macro-expansion mistakes we
 * can't easily verify without a live rebuild/test cycle on hardware. */
static void rtsp_session_cleanup(RtspSession *self) {
    if (self->nal) {
        VTABLE(SmolRTSP_NalTransport, SmolRTSP_Droppable).drop(self->nal);
        self->nal = NULL;
        self->rtp = NULL; /* owned by the NAL transport, do not double-drop */
    } else if (self->rtp) {
        VTABLE(SmolRTSP_RtpTransport, SmolRTSP_Droppable).drop(self->rtp);
        self->rtp = NULL;
    }
    if (self->audio_rtp) {
        VTABLE(SmolRTSP_RtpTransport, SmolRTSP_Droppable).drop(self->audio_rtp);
        self->audio_rtp = NULL;
    }
    if (self->sink) {
        media_sink_unregister(self->sink);
        self->sink = NULL;
    }
}

static void RtspSession_drop(VSelf) {
    VSELF(RtspSession);
    rtsp_session_cleanup(self);
}

impl(SmolRTSP_Droppable, RtspSession);

static void RtspSession_options(
    VSelf, SmolRTSP_Context *ctx, const SmolRTSP_Request *req) {
    VSELF(RtspSession);
    (void)self;
    (void)req;
    smolrtsp_header(ctx, SMOLRTSP_HEADER_PUBLIC, "DESCRIBE, SETUP, PLAY, TEARDOWN");
    smolrtsp_respond_ok(ctx);
}

static void RtspSession_describe(
    VSelf, SmolRTSP_Context *ctx, const SmolRTSP_Request *req) {
    VSELF(RtspSession);
    (void)self;
    (void)req;

    char sdp_buf[1024] = {0};
    SmolRTSP_Writer sdp = smolrtsp_string_writer(sdp_buf);
    ssize_t ret = 0;

    /* clang-format off */
    SMOLRTSP_SDP_DESCRIBE(
        ret, sdp,
        (SMOLRTSP_SDP_VERSION, "0"),
        (SMOLRTSP_SDP_ORIGIN, "anyka-rtsp-poc 0 0 IN IP4 0.0.0.0"),
        (SMOLRTSP_SDP_SESSION_NAME, "Anyka camera POC"),
        (SMOLRTSP_SDP_CONNECTION, "IN IP4 0.0.0.0"),
        (SMOLRTSP_SDP_TIME, "0 0"),
        (SMOLRTSP_SDP_MEDIA, "video 0 RTP/AVP %d", VIDEO_PAYLOAD_TYPE),
        (SMOLRTSP_SDP_ATTR, "control:video"),
        (SMOLRTSP_SDP_ATTR, "rtpmap:%d H264/%d", VIDEO_PAYLOAD_TYPE, VIDEO_SAMPLE_RATE),
        (SMOLRTSP_SDP_ATTR, "fmtp:%d packetization-mode=1", VIDEO_PAYLOAD_TYPE),
        (SMOLRTSP_SDP_MEDIA, "audio 0 RTP/AVP %d", AUDIO_PAYLOAD_TYPE),
        (SMOLRTSP_SDP_ATTR, "control:audio"),
        (SMOLRTSP_SDP_ATTR, "rtpmap:%d PCMA/%d/1", AUDIO_PAYLOAD_TYPE, AUDIO_SAMPLE_RATE));
    /* clang-format on */

    if (ret <= 0) {
        smolrtsp_respond_internal_error(ctx);
        return;
    }

    smolrtsp_header(ctx, SMOLRTSP_HEADER_CONTENT_TYPE, "application/sdp");
    smolrtsp_body(ctx, CharSlice99_from_str(sdp_buf));
    smolrtsp_respond_ok(ctx);
}

/* Matches the "control:video"/"control:audio" SDP attributes above - the
 * client appends that control value to the DESCRIBE request URI to form
 * each track's SETUP URI, so checking the suffix is enough to route
 * correctly without needing a full URL parse. */
static bool uri_ends_with(CharSlice99 uri, const char *suffix) {
    size_t suffix_len = strlen(suffix);
    if (uri.len < suffix_len) {
        return false;
    }
    return memcmp(uri.ptr + (uri.len - suffix_len), suffix, suffix_len) == 0;
}

static void RtspSession_setup(
    VSelf, SmolRTSP_Context *ctx, const SmolRTSP_Request *req) {
    VSELF(RtspSession);

    CharSlice99 transport_val;
    if (!SmolRTSP_HeaderMap_find(
            &req->header_map, SMOLRTSP_HEADER_TRANSPORT, &transport_val)) {
        smolrtsp_respond(ctx, SMOLRTSP_STATUS_BAD_REQUEST, "`Transport' not present");
        return;
    }

    SmolRTSP_TransportConfig config;
    if (smolrtsp_parse_transport(&config, transport_val) == -1) {
        smolrtsp_respond(ctx, SMOLRTSP_STATUS_BAD_REQUEST, "Malformed `Transport'");
        return;
    }

    if (config.lower != SmolRTSP_LowerTransport_TCP) {
        smolrtsp_respond(
            ctx, SMOLRTSP_STATUS_UNSUPPORTED_TRANSPORT,
            "This POC only supports RTP/AVP/TCP interleaved");
        return;
    }

    SmolRTSP_Transport transport;
    ifLet(config.interleaved, SmolRTSP_ChannelPair_Some, interleaved) {
        transport = smolrtsp_transport_tcp(
            SmolRTSP_Context_get_writer(ctx), interleaved->rtp_channel, 0);
        smolrtsp_header(
            ctx, SMOLRTSP_HEADER_TRANSPORT,
            "RTP/AVP/TCP;unicast;interleaved=%" PRIu8 "-%" PRIu8,
            interleaved->rtp_channel, interleaved->rtcp_channel);
    }
    else {
        smolrtsp_respond(ctx, SMOLRTSP_STATUS_BAD_REQUEST, "`interleaved' not found");
        return;
    }

    if (uri_ends_with(req->start_line.uri, "audio")) {
        self->audio_rtp =
            SmolRTSP_RtpTransport_new(transport, AUDIO_PAYLOAD_TYPE, AUDIO_SAMPLE_RATE);
    } else {
        self->rtp = SmolRTSP_RtpTransport_new(transport, VIDEO_PAYLOAD_TYPE, VIDEO_SAMPLE_RATE);
        self->nal = SmolRTSP_NalTransport_new(self->rtp);
    }

    if (!self->have_session_id) {
        self->session_id = (uint64_t)rand();
        self->have_session_id = true;
    }

    smolrtsp_header(ctx, SMOLRTSP_HEADER_SESSION, "%" PRIu64, self->session_id);
    smolrtsp_respond_ok(ctx);
}

static void RtspSession_play(
    VSelf, SmolRTSP_Context *ctx, const SmolRTSP_Request *req) {
    VSELF(RtspSession);
    (void)req;

    if (!self->have_session_id || self->nal == NULL) {
        smolrtsp_respond(ctx, SMOLRTSP_STATUS_BAD_REQUEST, "SETUP not completed");
        return;
    }

    if (!self->sink) {
        self->sink = media_sink_register(self->nal != NULL, self->audio_rtp != NULL);
        if (!self->sink) {
            smolrtsp_respond(
                ctx, SMOLRTSP_STATUS_SERVICE_UNAVAILABLE,
                "Too many concurrent clients");
            return;
        }
    }

    self->streaming = true;
    anyka_capture_request_idr();

    smolrtsp_header(ctx, SMOLRTSP_HEADER_RANGE, "npt=now-");
    smolrtsp_respond_ok(ctx);
}

static void RtspSession_teardown(
    VSelf, SmolRTSP_Context *ctx, const SmolRTSP_Request *req) {
    VSELF(RtspSession);
    (void)req;

    self->streaming = false;
    smolrtsp_respond_ok(ctx);
}

static void RtspSession_unknown(
    VSelf, SmolRTSP_Context *ctx, const SmolRTSP_Request *req) {
    VSELF(RtspSession);
    (void)self;
    (void)req;
    smolrtsp_respond(ctx, SMOLRTSP_STATUS_METHOD_NOT_ALLOWED, "Unknown method");
}

static SmolRTSP_ControlFlow RtspSession_before(
    VSelf, SmolRTSP_Context *ctx, const SmolRTSP_Request *req) {
    VSELF(RtspSession);
    (void)self;
    (void)ctx;
    fprintf(
        stderr, "rtsp: %.*s %.*s CSeq=%" PRIu32 "\n",
        (int)req->start_line.method.len, req->start_line.method.ptr,
        (int)req->start_line.uri.len, req->start_line.uri.ptr, req->cseq);
    return SmolRTSP_ControlFlow_Continue;
}

static void RtspSession_after(
    VSelf, ssize_t ret, SmolRTSP_Context *ctx, const SmolRTSP_Request *req) {
    VSELF(RtspSession);
    (void)self;
    (void)ctx;
    (void)req;
    if (ret < 0) {
        perror("rtsp: failed to respond");
    }
}

impl(SmolRTSP_Controller, RtspSession);

/*
 * Splits one Annex-B encoded frame (possibly containing several NAL units
 * back to back, e.g. SPS+PPS+IDR-slice for a keyframe) and sends each one,
 * marking only the last as the end of the access unit.
 */
static void send_encoded_frame(RtspSession *session, const uint8_t *data, size_t size) {
    U8Slice99 remaining = U8Slice99_new((uint8_t *)data, size);
    const uint8_t *nalu_start = NULL;

    SmolRTSP_NalStartCodeTester tester = smolrtsp_determine_start_code(remaining);
    if (tester == NULL) {
        fprintf(stderr, "rtsp: encoded frame has no Annex-B start code, dropping\n");
        return;
    }

    /* Collect NAL unit [start, end) boundaries first so we know which one is
     * last (that's the one that gets is_au_end=true). */
    const uint8_t *starts[32];
    const uint8_t *ends[32];
    size_t count = 0;

    while (!U8Slice99_is_empty(remaining)) {
        size_t sc_len = tester(remaining);
        if (sc_len == 0) {
            remaining = U8Slice99_advance(remaining, 1);
            continue;
        }
        if (nalu_start != NULL && count < 32) {
            starts[count] = nalu_start;
            ends[count] = remaining.ptr;
            count++;
        }
        remaining = U8Slice99_advance(remaining, sc_len);
        nalu_start = remaining.ptr;
    }
    if (nalu_start != NULL && count < 32) {
        starts[count] = nalu_start;
        ends[count] = data + size;
        count++;
    }

    /* SmolRTSP_RtpTimestamp_SysClockUs takes the actual current time in
     * microseconds (per its own doc comment in rtp_transport.h) - NOT a
     * flag meaning "use the system clock automatically". Passing a literal
     * 0 (as this previously did) means every single frame, for the entire
     * connection, gets the exact same RTP timestamp - `compute_timestamp`
     * reduces to a flat 0 regardless of clock_rate. Every RTP packet in
     * the whole stream then looks like it belongs to the same instant,
     * which is a very plausible reason VLC would give up after one frame
     * (2026-08-05, found via source/header reading after a report that a
     * confirmed-fixed write path still only delivered a single frame
     * before the *client* sent TEARDOWN - pointed at RTP-level state
     * rather than a transport-level bug). Fixed to use real elapsed time
     * via CLOCK_MONOTONIC (avoids issues if this device's wall clock ever
     * gets NTP-adjusted mid-stream; RTP timestamps only need to advance
     * consistently, not be wall-clock-accurate). */
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    const uint64_t now_us =
        (uint64_t)now.tv_sec * 1000000ULL + (uint64_t)(now.tv_nsec / 1000);
    const SmolRTSP_RtpTimestamp ts = SmolRTSP_RtpTimestamp_SysClockUs(now_us);
    for (size_t i = 0; i < count; i++) {
        SmolRTSP_NalUnit nalu = {
            .header = SmolRTSP_NalHeader_H264(SmolRTSP_H264NalHeader_parse(starts[i][0])),
            .payload = U8Slice99_from_ptrdiff((uint8_t *)starts[i] + 1, (uint8_t *)ends[i]),
        };
        bool is_last = (i == count - 1);
        if (SmolRTSP_NalTransport_send_packet(session->nal, ts, is_last, nalu) == -1) {
            perror("rtsp: failed to send RTP/NAL packet");
        }
    }
}

/*
 * G.711 has no bitstream framing (unlike H.264's NAL units) - each encoded
 * chunk is just raw payload bytes, sent as a single RTP packet directly via
 * SmolRTSP_RtpTransport_send_packet (no NalTransport wrapper needed/used
 * for audio, see RtspSession.audio_rtp's comment). Marker bit set on every
 * packet - RFC 3551 doesn't define a marker semantics for audio the way
 * H.264 uses it for access-unit boundaries, and each packet already is a
 * complete, independent unit.
 */
static void send_encoded_audio_frame(RtspSession *session, const uint8_t *data, size_t size) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    const uint64_t now_us =
        (uint64_t)now.tv_sec * 1000000ULL + (uint64_t)(now.tv_nsec / 1000);
    const SmolRTSP_RtpTimestamp ts = SmolRTSP_RtpTimestamp_SysClockUs(now_us);

    U8Slice99 payload = U8Slice99_new((uint8_t *)data, size);
    if (SmolRTSP_RtpTransport_send_packet(
            session->audio_rtp, ts, true, U8Slice99_new(NULL, 0), payload) == -1) {
        perror("rtsp: failed to send RTP/audio packet");
    }
}

/*
 * smolrtsp's own `smolrtsp_fd_writer` (src/writer/fd.c) does a single plain
 * `write()` call and returns whatever it returns; `SmolRTSP_TcpTransport_transmit`
 * (src/transport/tcp.c) then treats anything other than "wrote exactly the
 * whole interleaved frame" as a hard, permanent -1 failure. `client_fd` is
 * put in O_NONBLOCK below (so the RTSP *request* side of the loop can poll()
 * without blocking), which means a `write()` of a large fragmented H.264
 * frame's RTP packets can legitimately return a short count (TCP send buffer
 * partially full) or -1/EAGAIN (completely full) as ordinary, expected
 * behavior - neither is a real error, but smolrtsp's single-shot write
 * treats both as fatal, permanently corrupting the interleaved stream framing
 * (a short write leaves a partial frame on the wire with no way to resync)
 * after which every subsequent write silently keeps "succeeding" from
 * smolrtsp's perspective while the client's parser is desynced - explaining
 * the "one frame only, silently stuck" symptom (2026-08-05, confirmed via
 * source reading after `perror("rtsp: failed to send RTP/NAL packet")`
 * printed a nonsensical "No such file or directory" - a giveaway that the
 * errno being reported was stale/unrelated, not from a real socket error).
 *
 * Fix: a small custom SmolRTSP_Writer that loops until the full buffer is
 * actually written, treating a short write as "keep going" and EAGAIN as
 * "wait for POLLOUT and retry", only returning a real failure on a genuine
 * hard error. Implemented here (not by patching vendored smolrtsp) because
 * CMake FetchContent re-fetches smolrtsp into build/_deps from a pinned
 * commit on every `rm -rf build`, which would silently discard any edit
 * made there.
 */
typedef int RobustFdWriter;

static ssize_t RobustFdWriter_write(VSelf, CharSlice99 data) {
    VSELF(RobustFdWriter);
    assert(self);

    size_t total = 0;
    while (total < data.len) {
        ssize_t n = write(*self, data.ptr + total, data.len - total);
        if (n > 0) {
            total += (size_t)n;
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            struct pollfd pfd = {.fd = *self, .events = POLLOUT};
            if (poll(&pfd, 1, -1) < 0 && errno != EINTR) {
                return -1;
            }
            continue;
        }
        if (n < 0 && errno == EINTR) {
            continue;
        }
        /* n == 0 (shouldn't happen for a socket) or a genuine hard error. */
        return -1;
    }
    return (ssize_t)total;
}

static void RobustFdWriter_lock(VSelf) {
    VSELF(RobustFdWriter);
    (void)self;
}

static void RobustFdWriter_unlock(VSelf) {
    VSELF(RobustFdWriter);
    (void)self;
}

static size_t RobustFdWriter_filled(VSelf) {
    VSELF(RobustFdWriter);
    (void)self;
    return 0;
}

static int RobustFdWriter_vwritef(VSelf, const char *restrict fmt, va_list ap) {
    VSELF(RobustFdWriter);
    assert(self);
    assert(fmt);
    return vdprintf(*self, fmt, ap);
}

static int RobustFdWriter_writef(VSelf, const char *restrict fmt, ...) {
    VSELF(RobustFdWriter);
    assert(self);
    assert(fmt);

    va_list ap;
    va_start(ap, fmt);
    const int ret = RobustFdWriter_vwritef(self, fmt, ap);
    va_end(ap);
    return ret;
}

impl(SmolRTSP_Writer, RobustFdWriter);

void rtsp_handle_client(int client_fd, const AnykaCaptureConfig *capture_cfg) {
    RtspSession session = {
        .client_fd = client_fd,
        .session_id = 0,
        .have_session_id = false,
        .streaming = false,
        .rtp = NULL,
        .nal = NULL,
        .audio_rtp = NULL,
        .sink = NULL,
    };

    int flags = fcntl(client_fd, F_GETFL, 0);
    fcntl(client_fd, F_SETFL, flags | O_NONBLOCK);

    SmolRTSP_Writer writer = DYN(RobustFdWriter, SmolRTSP_Writer, &session.client_fd);
    SmolRTSP_Controller controller = DYN(RtspSession, SmolRTSP_Controller, &session);

    /* Was `static char buf[RECV_BUF_SIZE]` - fine for one process-wide
     * client at a time (the original POC scope), but multiple client
     * threads (2026-08-06, multi-client support) now run this function
     * concurrently, so a shared static buffer would let them corrupt each
     * other's in-flight request data. Stack-allocated per call/thread
     * instead - RECV_BUF_SIZE (8192B) is small enough that this is fine. */
    char buf[RECV_BUF_SIZE];
    size_t len = 0;

    for (;;) {
        int poll_timeout_ms = session.streaming ? (1000 / capture_cfg->fps) : -1;
        struct pollfd pfd = {.fd = client_fd, .events = POLLIN};
        int pret = poll(&pfd, 1, poll_timeout_ms);

        if (pret > 0 && (pfd.revents & (POLLIN | POLLHUP | POLLERR))) {
            if (len == RECV_BUF_SIZE) {
                fprintf(stderr, "rtsp: request too large, closing\n");
                break;
            }
            ssize_t n = recv(client_fd, buf + len, RECV_BUF_SIZE - len, 0);
            if (n == 0) {
                fprintf(stderr, "rtsp: client closed the connection\n");
                break;
            }
            if (n < 0) {
                if (errno != EAGAIN && errno != EWOULDBLOCK) {
                    perror("rtsp: recv failed");
                    break;
                }
            } else {
                len += (size_t)n;
            }
        }

        for (;;) {
            SmolRTSP_Request req = SmolRTSP_Request_uninit();
            SmolRTSP_ParseResult result =
                SmolRTSP_Request_parse(&req, CharSlice99_new(buf, len));

            bool consumed_any = false;
            if (SmolRTSP_ParseResult_is_complete(result)) {
                /* Successful AND complete - extract the Success/Complete
                 * payload (the consumed-byte offset) via ifLet, the same
                 * pattern-matching macro smolrtsp's own example uses for
                 * its Option-like sum types (see setup_tcp in
                 * examples/server.c for the reference usage). */
                ifLet(result, SmolRTSP_ParseResult_Success, status) {
                    ifLet(*status, SmolRTSP_ParseStatus_Complete, offset) {
                        smolrtsp_dispatch(writer, controller, &req);
                        memmove(buf, buf + *offset, len - *offset);
                        len -= *offset;
                        consumed_any = true;
                    }
                }
            } else if (SmolRTSP_ParseResult_is_failure(result)) {
                fprintf(stderr, "rtsp: failed to parse request, dropping buffered data\n");
                len = 0; /* drop the bad buffer, keep the connection alive */
            }
            /* else: successful but partial - need more bytes from the socket */
            if (!consumed_any) {
                break;
            }
        }

        if (session.streaming && session.sink) {
            uint8_t *data;
            size_t size;
            int is_keyframe;
            if (media_sink_pop_video(session.sink, &data, &size, &is_keyframe) == 0) {
                send_encoded_frame(&session, data, size);
                free(data);
            }

            if (session.audio_rtp != NULL) {
                uint8_t *audio_data;
                size_t audio_size;
                if (media_sink_pop_audio(session.sink, &audio_data, &audio_size) == 0) {
                    send_encoded_audio_frame(&session, audio_data, audio_size);
                    free(audio_data);
                }
            }
        }
    }

    rtsp_session_cleanup(&session);
}
