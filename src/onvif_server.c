#include "onvif_server.h"
#include "anyka_ptz.h"
#include "onvif_util.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define REQUEST_BUF_SIZE 16384
#define RESPONSE_BUF_SIZE 8192
#define RECV_TIMEOUT_SEC 5 /* a stuck/slow client can't hang this thread forever */

static int g_http_port;
static int g_rtsp_port;
static char g_local_ip[16] = "0.0.0.0";

/* Case-insensitive substring search - HTTP header names/values and SOAP
 * operation names appear with inconsistent casing across real clients. */
static const char *stristr(const char *haystack, size_t haystack_len, const char *needle) {
    size_t needle_len = strlen(needle);
    if (needle_len == 0 || haystack_len < needle_len) {
        return NULL;
    }
    for (size_t i = 0; i + needle_len <= haystack_len; i++) {
        size_t j = 0;
        for (; j < needle_len; j++) {
            char a = haystack[i + j];
            char b = needle[j];
            if (a >= 'A' && a <= 'Z') a += 'a' - 'A';
            if (b >= 'A' && b <= 'Z') b += 'a' - 'A';
            if (a != b) break;
        }
        if (j == needle_len) {
            return haystack + i;
        }
    }
    return NULL;
}

static void utc_now_iso8601(char *out, size_t out_size) {
    time_t t = time(NULL);
    struct tm tm_utc;
    gmtime_r(&t, &tm_utc);
    strftime(out, out_size, "%Y-%m-%dT%H:%M:%SZ", &tm_utc);
}

/* ---------------------------------------------------------------------- *
 * SOAP response builders - one per supported operation. Deliberately
 * minimal XML (only the fields a basic client actually needs), not full
 * schema-valid ONVIF responses. All return the number of bytes written.
 * ---------------------------------------------------------------------- */

static int soap_fault(char *out, size_t out_size, const char *reason) {
    return snprintf(
        out, out_size,
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
        "<soap:Envelope xmlns:soap=\"http://www.w3.org/2003/05/soap-envelope\">"
        "<soap:Body><soap:Fault>"
        "<soap:Code><soap:Value>soap:Receiver</soap:Value></soap:Code>"
        "<soap:Reason><soap:Text xml:lang=\"en\">%s</soap:Text></soap:Reason>"
        "</soap:Fault></soap:Body></soap:Envelope>",
        reason);
}

static int handle_get_device_information(char *out, size_t out_size) {
    return snprintf(
        out, out_size,
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
        "<soap:Envelope xmlns:soap=\"http://www.w3.org/2003/05/soap-envelope\" "
        "xmlns:tds=\"http://www.onvif.org/ver10/device/wsdl\">"
        "<soap:Body><tds:GetDeviceInformationResponse>"
        "<tds:Manufacturer>Anyka</tds:Manufacturer>"
        "<tds:Model>AK3918EV331</tds:Model>"
        "<tds:FirmwareVersion>anyka-rtsp-poc</tds:FirmwareVersion>"
        "<tds:SerialNumber>anyka-rtsp-poc</tds:SerialNumber>"
        "<tds:HardwareId>AK3918EV331</tds:HardwareId>"
        "</tds:GetDeviceInformationResponse></soap:Body></soap:Envelope>");
}

static int handle_get_system_date_and_time(char *out, size_t out_size) {
    time_t t = time(NULL);
    struct tm tm_utc;
    gmtime_r(&t, &tm_utc);
    return snprintf(
        out, out_size,
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
        "<soap:Envelope xmlns:soap=\"http://www.w3.org/2003/05/soap-envelope\" "
        "xmlns:tds=\"http://www.onvif.org/ver10/device/wsdl\" "
        "xmlns:tt=\"http://www.onvif.org/ver10/schema\">"
        "<soap:Body><tds:GetSystemDateAndTimeResponse><tds:SystemDateAndTime>"
        "<tt:DateTimeType>NTP</tt:DateTimeType>"
        "<tt:DaylightSavings>false</tt:DaylightSavings>"
        "<tt:UTCDateTime>"
        "<tt:Time><tt:Hour>%d</tt:Hour><tt:Minute>%d</tt:Minute><tt:Second>%d</tt:Second></tt:Time>"
        "<tt:Date><tt:Year>%d</tt:Year><tt:Month>%d</tt:Month><tt:Day>%d</tt:Day></tt:Date>"
        "</tt:UTCDateTime>"
        "</tds:SystemDateAndTime></tds:GetSystemDateAndTimeResponse></soap:Body></soap:Envelope>",
        tm_utc.tm_hour, tm_utc.tm_min, tm_utc.tm_sec, tm_utc.tm_year + 1900, tm_utc.tm_mon + 1,
        tm_utc.tm_mday);
}

static int handle_get_capabilities(char *out, size_t out_size) {
    return snprintf(
        out, out_size,
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
        "<soap:Envelope xmlns:soap=\"http://www.w3.org/2003/05/soap-envelope\" "
        "xmlns:tds=\"http://www.onvif.org/ver10/device/wsdl\" "
        "xmlns:tt=\"http://www.onvif.org/ver10/schema\">"
        "<soap:Body><tds:GetCapabilitiesResponse><tds:Capabilities>"
        "<tt:Device><tt:XAddr>http://%s:%d/onvif/device_service</tt:XAddr></tt:Device>"
        "<tt:Media><tt:XAddr>http://%s:%d/onvif/media_service</tt:XAddr></tt:Media>"
        "<tt:PTZ><tt:XAddr>http://%s:%d/onvif/ptz_service</tt:XAddr></tt:PTZ>"
        "</tds:Capabilities></tds:GetCapabilitiesResponse></soap:Body></soap:Envelope>",
        g_local_ip, g_http_port, g_local_ip, g_http_port, g_local_ip, g_http_port);
}

static int handle_get_profiles(char *out, size_t out_size) {
    return snprintf(
        out, out_size,
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
        "<soap:Envelope xmlns:soap=\"http://www.w3.org/2003/05/soap-envelope\" "
        "xmlns:trt=\"http://www.onvif.org/ver10/media/wsdl\" "
        "xmlns:tt=\"http://www.onvif.org/ver10/schema\">"
        "<soap:Body><trt:GetProfilesResponse>"
        "<trt:Profiles token=\"profile_1\" fixed=\"true\">"
        "<tt:Name>MainProfile</tt:Name>"
        "<tt:VideoSourceConfiguration token=\"vsc_1\">"
        "<tt:Name>VideoSourceConfig</tt:Name><tt:UseCount>1</tt:UseCount>"
        "<tt:SourceToken>vs_1</tt:SourceToken>"
        "<tt:Bounds x=\"0\" y=\"0\" width=\"1280\" height=\"720\"/>"
        "</tt:VideoSourceConfiguration>"
        "<tt:VideoEncoderConfiguration token=\"vec_1\">"
        "<tt:Name>VideoEncoderConfig</tt:Name><tt:UseCount>1</tt:UseCount>"
        "<tt:Encoding>H264</tt:Encoding>"
        "<tt:Resolution><tt:Width>1280</tt:Width><tt:Height>720</tt:Height></tt:Resolution>"
        "<tt:RateControl><tt:FrameRateLimit>15</tt:FrameRateLimit>"
        "<tt:EncodingInterval>1</tt:EncodingInterval>"
        "<tt:BitrateLimit>10000</tt:BitrateLimit></tt:RateControl>"
        "</tt:VideoEncoderConfiguration>"
        "<tt:PTZConfiguration token=\"ptz_1\">"
        "<tt:Name>PTZConfig</tt:Name><tt:UseCount>1</tt:UseCount>"
        "<tt:NodeToken>ptz_node_1</tt:NodeToken>"
        "</tt:PTZConfiguration>"
        "</trt:Profiles>"
        "</trt:GetProfilesResponse></soap:Body></soap:Envelope>");
}

static int handle_get_stream_uri(char *out, size_t out_size) {
    return snprintf(
        out, out_size,
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
        "<soap:Envelope xmlns:soap=\"http://www.w3.org/2003/05/soap-envelope\" "
        "xmlns:trt=\"http://www.onvif.org/ver10/media/wsdl\" "
        "xmlns:tt=\"http://www.onvif.org/ver10/schema\">"
        "<soap:Body><trt:GetStreamUriResponse><trt:MediaUri>"
        "<tt:Uri>rtsp://%s:%d/video</tt:Uri>"
        "<tt:InvalidAfterConnect>false</tt:InvalidAfterConnect>"
        "<tt:InvalidAfterReboot>false</tt:InvalidAfterReboot>"
        "<tt:Timeout>PT30S</tt:Timeout>"
        "</trt:MediaUri></trt:GetStreamUriResponse></soap:Body></soap:Envelope>",
        g_local_ip, g_rtsp_port);
}

static int handle_ptz_get_configurations(char *out, size_t out_size) {
    return snprintf(
        out, out_size,
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
        "<soap:Envelope xmlns:soap=\"http://www.w3.org/2003/05/soap-envelope\" "
        "xmlns:tptz=\"http://www.onvif.org/ver20/ptz/wsdl\" "
        "xmlns:tt=\"http://www.onvif.org/ver10/schema\">"
        "<soap:Body><tptz:GetConfigurationsResponse>"
        "<tptz:PTZConfiguration token=\"ptz_1\">"
        "<tt:Name>PTZConfig</tt:Name><tt:UseCount>1</tt:UseCount>"
        "<tt:NodeToken>ptz_node_1</tt:NodeToken>"
        "</tptz:PTZConfiguration>"
        "</tptz:GetConfigurationsResponse></soap:Body></soap:Envelope>");
}

/* Real ONVIF ContinuousMove takes a Velocity{PanTilt{x,y}} and is meant to
 * keep moving until a Stop call or the operation's own Timeout elapses.
 * This project's anyka_ptz.c deliberately does NOT support open-ended
 * continuous motion (see its header comment - every move is a small,
 * bounded, immediately-self-contained nudge) because these servos have no
 * physical safety stops and no confirmed software/kernel range clamp
 * exists. So this handler maps ContinuousMove to a SINGLE small bounded
 * nudge in the sign direction of the requested pan/tilt velocity, not a
 * sustained motion - a deliberate, documented deviation from the ONVIF
 * spec in favor of not being able to drive a motor into a hard limit from
 * a single client request. A client wanting to move further must send
 * ContinuousMove repeatedly (e.g. holding a joystick button, which most
 * ONVIF clients do naturally by resending it), giving a human operator a
 * chance to see the result and release before it goes too far. */
static int handle_ptz_continuous_move(const char *body, size_t body_len, char *out,
                                       size_t out_size) {
    double pan_v = 0.0, tilt_v = 0.0;
    const char *pantilt = stristr(body, body_len, "PanTilt");
    if (pantilt) {
        const char *x = stristr(pantilt, (size_t)(body + body_len - pantilt), " x=\"");
        if (x) pan_v = atof(x + 4);
        const char *y = stristr(pantilt, (size_t)(body + body_len - pantilt), " y=\"");
        if (y) tilt_v = atof(y + 4);
    }

    /* Sign only - magnitude of the requested velocity is intentionally
     * ignored, see comment above. */
    int pan_delta = (pan_v > 0.0) ? 10 : (pan_v < 0.0) ? -10 : 0;
    int tilt_delta = (tilt_v > 0.0) ? 10 : (tilt_v < 0.0) ? -10 : 0;

    if (pan_delta != 0) {
        anyka_ptz_move_relative(ANYKA_PTZ_AXIS_PAN, pan_delta);
    }
    if (tilt_delta != 0) {
        anyka_ptz_move_relative(ANYKA_PTZ_AXIS_TILT, tilt_delta);
    }

    return snprintf(
        out, out_size,
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
        "<soap:Envelope xmlns:soap=\"http://www.w3.org/2003/05/soap-envelope\" "
        "xmlns:tptz=\"http://www.onvif.org/ver20/ptz/wsdl\">"
        "<soap:Body><tptz:ContinuousMoveResponse/></soap:Body></soap:Envelope>");
}

static int handle_ptz_stop(char *out, size_t out_size) {
    anyka_ptz_stop(ANYKA_PTZ_AXIS_PAN);
    anyka_ptz_stop(ANYKA_PTZ_AXIS_TILT);
    return snprintf(
        out, out_size,
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
        "<soap:Envelope xmlns:soap=\"http://www.w3.org/2003/05/soap-envelope\" "
        "xmlns:tptz=\"http://www.onvif.org/ver20/ptz/wsdl\">"
        "<soap:Body><tptz:StopResponse/></soap:Body></soap:Envelope>");
}

static int handle_ptz_get_status(char *out, size_t out_size) {
    int pan_steps = 0, tilt_steps = 0;
    anyka_ptz_read_position(ANYKA_PTZ_AXIS_PAN, &pan_steps);
    anyka_ptz_read_position(ANYKA_PTZ_AXIS_TILT, &tilt_steps);

    char utc[32];
    utc_now_iso8601(utc, sizeof(utc));

    /* x/y below are raw step counts, NOT normalized to ONVIF's usual
     * [-1,1] space - the real firmware's steps-per-degree constant
     * ("cycle_steps") is unknown (see docs/ptz_motors section in
     * SDK_API_NOTES.md), so no honest normalization is possible yet.
     * Reporting raw steps is non-compliant but transparent - a client
     * that cares about absolute position accuracy shouldn't trust this
     * until that constant is confirmed. */
    return snprintf(
        out, out_size,
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
        "<soap:Envelope xmlns:soap=\"http://www.w3.org/2003/05/soap-envelope\" "
        "xmlns:tptz=\"http://www.onvif.org/ver20/ptz/wsdl\" "
        "xmlns:tt=\"http://www.onvif.org/ver10/schema\">"
        "<soap:Body><tptz:GetStatusResponse><tptz:PTZStatus>"
        "<tt:Position><tt:PanTilt x=\"%d\" y=\"%d\" space=\"raw-steps\"/></tt:Position>"
        "<tt:MoveStatus><tt:PanTilt>IDLE</tt:PanTilt></tt:MoveStatus>"
        "<tt:UtcTime>%s</tt:UtcTime>"
        "</tptz:PTZStatus></tptz:GetStatusResponse></soap:Body></soap:Envelope>",
        pan_steps, tilt_steps, utc);
}

/* ---------------------------------------------------------------------- *
 * Request dispatch - matches the SOAP operation by plain substring search
 * over the raw body, not real XML parsing (see this file's header comment
 * for why that's an acceptable tradeoff for this project's scope).
 * Checked in a fixed order; PTZ operations are checked first since their
 * names could otherwise collide with substrings of Media operation names
 * in principle (they don't currently, but keeps this robust to future
 * additions).
 * ---------------------------------------------------------------------- */
static int dispatch(const char *body, size_t body_len, char *out, size_t out_size) {
    if (stristr(body, body_len, "ContinuousMove")) {
        return handle_ptz_continuous_move(body, body_len, out, out_size);
    }
    if (stristr(body, body_len, "GetStatus")) {
        return handle_ptz_get_status(out, out_size);
    }
    if (stristr(body, body_len, "Stop")) {
        return handle_ptz_stop(out, out_size);
    }
    if (stristr(body, body_len, "GetConfigurations")) {
        return handle_ptz_get_configurations(out, out_size);
    }
    if (stristr(body, body_len, "GetStreamUri")) {
        return handle_get_stream_uri(out, out_size);
    }
    if (stristr(body, body_len, "GetProfiles")) {
        return handle_get_profiles(out, out_size);
    }
    if (stristr(body, body_len, "GetCapabilities")) {
        return handle_get_capabilities(out, out_size);
    }
    if (stristr(body, body_len, "GetSystemDateAndTime")) {
        return handle_get_system_date_and_time(out, out_size);
    }
    if (stristr(body, body_len, "GetDeviceInformation")) {
        return handle_get_device_information(out, out_size);
    }
    return soap_fault(out, out_size, "Unsupported operation");
}

/* ---------------------------------------------------------------------- *
 * Plain blocking HTTP/1.1 request/response, one connection at a time -
 * ONVIF control traffic is low-frequency/low-concurrency (a client
 * fetches a handful of things at startup, then mostly just PTZ commands),
 * unlike the RTSP server's need for many concurrent long-lived streaming
 * connections - no thread-per-client complexity needed here.
 * ---------------------------------------------------------------------- */
static void handle_http_connection(int fd) {
    struct timeval tv = {RECV_TIMEOUT_SEC, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    static char req_buf[REQUEST_BUF_SIZE];
    size_t len = 0;
    ssize_t n;

    /* Read until we have the full header block. */
    char *header_end = NULL;
    while (len < sizeof(req_buf) - 1) {
        n = recv(fd, req_buf + len, sizeof(req_buf) - 1 - len, 0);
        if (n <= 0) {
            close(fd);
            return;
        }
        len += (size_t)n;
        req_buf[len] = '\0';
        header_end = strstr(req_buf, "\r\n\r\n");
        if (header_end) {
            break;
        }
    }
    if (!header_end) {
        close(fd);
        return;
    }

    size_t header_len = (size_t)(header_end + 4 - req_buf);
    size_t body_have = len - header_len;

    long content_length = 0;
    const char *cl = stristr(req_buf, header_len, "Content-Length:");
    if (cl) {
        content_length = atol(cl + strlen("Content-Length:"));
    }

    /* Read any remaining body bytes not already captured above. */
    while (content_length > 0 && body_have < (size_t)content_length &&
           len < sizeof(req_buf) - 1) {
        n = recv(fd, req_buf + len, sizeof(req_buf) - 1 - len, 0);
        if (n <= 0) {
            break;
        }
        len += (size_t)n;
        body_have += (size_t)n;
    }

    const char *body = header_end + 4;
    size_t actual_body_len = len - header_len;

    static char resp_body[RESPONSE_BUF_SIZE];
    int body_len = dispatch(body, actual_body_len, resp_body, sizeof(resp_body));
    if (body_len < 0) {
        body_len = 0;
    }

    static char resp_buf[RESPONSE_BUF_SIZE + 256];
    int resp_len = snprintf(
        resp_buf, sizeof(resp_buf),
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: application/soap+xml; charset=utf-8\r\n"
        "Content-Length: %d\r\n"
        "Connection: close\r\n"
        "\r\n"
        "%.*s",
        body_len, body_len, resp_body);

    if (resp_len > 0) {
        ssize_t total = 0;
        while (total < resp_len) {
            ssize_t sent = send(fd, resp_buf + total, (size_t)(resp_len - total), 0);
            if (sent <= 0) {
                break;
            }
            total += sent;
        }
    }

    close(fd);
}

static void *onvif_server_thread(void *arg) {
    (void)arg;

    int listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd < 0) {
        perror("onvif_server: socket");
        return NULL;
    }

    int reuse = 1;
    setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons((uint16_t)g_http_port);

    if (bind(listen_fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        perror("onvif_server: bind");
        close(listen_fd);
        return NULL;
    }
    if (listen(listen_fd, 4) != 0) {
        perror("onvif_server: listen");
        close(listen_fd);
        return NULL;
    }

    fprintf(stderr, "onvif_server: listening on http://%s:%d/onvif/device_service\n",
            g_local_ip, g_http_port);

    for (;;) {
        int client_fd = accept(listen_fd, NULL, NULL);
        if (client_fd < 0) {
            continue;
        }
        int nodelay = 1;
        setsockopt(client_fd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));
        handle_http_connection(client_fd);
    }

    return NULL; /* unreachable */
}

int onvif_server_start(int http_port, int rtsp_port) {
    g_http_port = http_port;
    g_rtsp_port = rtsp_port;
    if (onvif_get_local_ip(g_local_ip, sizeof(g_local_ip)) != 0) {
        fprintf(stderr, "onvif_server: could not determine local IP, using 0.0.0.0\n");
    }

    pthread_t tid;
    if (pthread_create(&tid, NULL, onvif_server_thread, NULL) != 0) {
        fprintf(stderr, "onvif_server: failed to create thread\n");
        return -1;
    }
    pthread_detach(tid);
    return 0;
}
