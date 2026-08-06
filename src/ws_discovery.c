#include "ws_discovery.h"
#include "onvif_util.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#define WSD_MCAST_ADDR "239.255.255.250"
#define WSD_PORT 3702
#define RECV_BUF_SIZE 4096
#define REPLY_BUF_SIZE 2048

static int g_http_port;

/* Extracts the text content of the first `<...MessageID>...</...MessageID>`
 * element found (tolerates any namespace prefix, e.g. `a:MessageID` or
 * `wsa:MessageID` - real clients vary). Returns 0 and fills out (up to
 * out_size-1 bytes, NUL-terminated) on success, -1 if not found. This is a
 * plain substring search, not real XML parsing - deliberately minimal,
 * matches this project's "just enough to interop" scope for the ONVIF
 * layer (see onvif_server.c for the same approach applied to SOAP bodies). */
static int extract_message_id(const char *body, size_t len, char *out, size_t out_size) {
    const char *tag = "MessageID>";
    const char *pos = NULL;
    for (size_t i = 0; i + strlen(tag) <= len; i++) {
        if (memcmp(body + i, tag, strlen(tag)) == 0) {
            pos = body + i + strlen(tag);
            break;
        }
    }
    if (!pos) {
        return -1;
    }
    const char *end = memchr(pos, '<', (size_t)((body + len) - pos));
    if (!end) {
        return -1;
    }
    size_t val_len = (size_t)(end - pos);
    if (val_len >= out_size) {
        val_len = out_size - 1;
    }
    memcpy(out, pos, val_len);
    out[val_len] = '\0';
    return 0;
}

static int contains_probe(const char *body, size_t len) {
    /* Looks for a `Probe` element (any namespace prefix) - e.g. `:Probe>`
     * or `:Probe ` (some clients add attributes) right after a namespace
     * separator, to avoid matching unrelated words containing "Probe". */
    for (size_t i = 0; i + 6 <= len; i++) {
        if (body[i] == ':' && memcmp(body + i + 1, "Probe", 5) == 0) {
            char next = (i + 6 < len) ? body[i + 6] : '\0';
            if (next == '>' || next == ' ' || next == '/') {
                return 1;
            }
        }
    }
    return 0;
}

static void build_probe_match(char *out, size_t out_size, const char *relates_to,
                               const char *local_ip) {
    struct timeval now;
    gettimeofday(&now, NULL);
    /* Doesn't need to be a real UUID, just distinct-looking per reply -
     * see onvif_util.h's comment on why the device UUID itself is fixed
     * rather than random (this message ID is a different, per-reply
     * concept from that stable per-device identity). */
    snprintf(
        out, out_size,
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
        "<soap:Envelope xmlns:soap=\"http://www.w3.org/2003/05/soap-envelope\" "
        "xmlns:wsa=\"http://schemas.xmlsoap.org/ws/2004/08/addressing\" "
        "xmlns:wsd=\"http://schemas.xmlsoap.org/ws/2005/04/discovery\" "
        "xmlns:dn=\"http://www.onvif.org/ver10/network/wsdl\">"
        "<soap:Header>"
        "<wsa:MessageID>urn:uuid:%s-%08lx</wsa:MessageID>"
        "<wsa:RelatesTo>%s</wsa:RelatesTo>"
        "<wsa:To>http://schemas.xmlsoap.org/ws/2004/08/addressing/role/anonymous</wsa:To>"
        "<wsa:Action>http://schemas.xmlsoap.org/ws/2005/04/discovery/ProbeMatches</wsa:Action>"
        "</soap:Header>"
        "<soap:Body>"
        "<wsd:ProbeMatches>"
        "<wsd:ProbeMatch>"
        "<wsa:EndpointReference><wsa:Address>urn:uuid:%s</wsa:Address></wsa:EndpointReference>"
        "<wsd:Types>dn:NetworkVideoTransmitter</wsd:Types>"
        "<wsd:Scopes>onvif://www.onvif.org/type/video_encoder "
        "onvif://www.onvif.org/Profile/Streaming</wsd:Scopes>"
        "<wsd:XAddrs>http://%s:%d/onvif/device_service</wsd:XAddrs>"
        "<wsd:MetadataVersion>1</wsd:MetadataVersion>"
        "</wsd:ProbeMatch>"
        "</wsd:ProbeMatches>"
        "</soap:Body>"
        "</soap:Envelope>",
        onvif_device_uuid(), (unsigned long)now.tv_usec, relates_to, onvif_device_uuid(),
        local_ip, g_http_port);
}

static void *ws_discovery_thread(void *arg) {
    (void)arg;

    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) {
        perror("ws_discovery: socket");
        return NULL;
    }

    int reuse = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

    struct sockaddr_in bind_addr;
    memset(&bind_addr, 0, sizeof(bind_addr));
    bind_addr.sin_family = AF_INET;
    bind_addr.sin_addr.s_addr = INADDR_ANY;
    bind_addr.sin_port = htons(WSD_PORT);
    if (bind(fd, (struct sockaddr *)&bind_addr, sizeof(bind_addr)) != 0) {
        perror("ws_discovery: bind");
        close(fd);
        return NULL;
    }

    struct ip_mreq mreq;
    memset(&mreq, 0, sizeof(mreq));
    mreq.imr_multiaddr.s_addr = inet_addr(WSD_MCAST_ADDR);
    mreq.imr_interface.s_addr = INADDR_ANY;
    if (setsockopt(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof(mreq)) != 0) {
        perror("ws_discovery: IP_ADD_MEMBERSHIP");
        close(fd);
        return NULL;
    }

    char local_ip[16];
    if (onvif_get_local_ip(local_ip, sizeof(local_ip)) != 0) {
        fprintf(stderr, "ws_discovery: could not determine local IP, using 0.0.0.0\n");
        snprintf(local_ip, sizeof(local_ip), "0.0.0.0");
    }

    fprintf(stderr,
            "ws_discovery: listening on %s:%d (local ip %s, advertising ONVIF port %d)\n",
            WSD_MCAST_ADDR, WSD_PORT, local_ip, g_http_port);

    static char recv_buf[RECV_BUF_SIZE];
    static char reply_buf[REPLY_BUF_SIZE];
    for (;;) {
        struct sockaddr_in from;
        socklen_t from_len = sizeof(from);
        ssize_t n = recvfrom(fd, recv_buf, sizeof(recv_buf) - 1, 0, (struct sockaddr *)&from,
                              &from_len);
        if (n <= 0) {
            continue;
        }
        recv_buf[n] = '\0';

        if (!contains_probe(recv_buf, (size_t)n)) {
            continue; /* not a Probe (e.g. a Hello/Bye from another device chattering
                       * on the same multicast group) - ignore */
        }

        char relates_to[128] = "urn:uuid:00000000-0000-0000-0000-000000000000";
        extract_message_id(recv_buf, (size_t)n, relates_to, sizeof(relates_to));

        build_probe_match(reply_buf, sizeof(reply_buf), relates_to, local_ip);
        sendto(fd, reply_buf, strlen(reply_buf), 0, (struct sockaddr *)&from, from_len);
    }

    return NULL; /* unreachable */
}

int ws_discovery_start(int onvif_http_port) {
    g_http_port = onvif_http_port;
    pthread_t tid;
    if (pthread_create(&tid, NULL, ws_discovery_thread, NULL) != 0) {
        fprintf(stderr, "ws_discovery: failed to create thread\n");
        return -1;
    }
    pthread_detach(tid);
    return 0;
}
