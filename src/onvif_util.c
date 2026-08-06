#include "onvif_util.h"

#include <arpa/inet.h>
#include <ifaddrs.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>

int onvif_get_local_ip(char *ip_out, int ip_out_size) {
    struct ifaddrs *ifaddr;
    if (getifaddrs(&ifaddr) != 0) {
        return -1;
    }

    char fallback[16] = {0};
    char preferred[16] = {0};

    for (struct ifaddrs *ifa = ifaddr; ifa != NULL; ifa = ifa->ifa_next) {
        if (ifa->ifa_addr == NULL || ifa->ifa_addr->sa_family != AF_INET) {
            continue;
        }
        struct sockaddr_in *sa = (struct sockaddr_in *)ifa->ifa_addr;
        if (sa->sin_addr.s_addr == htonl(INADDR_LOOPBACK)) {
            continue;
        }
        char buf[16];
        if (!inet_ntop(AF_INET, &sa->sin_addr, buf, sizeof(buf))) {
            continue;
        }
        if (fallback[0] == '\0') {
            snprintf(fallback, sizeof(fallback), "%s", buf);
        }
        if (strstr(ifa->ifa_name, "wlan") != NULL) {
            snprintf(preferred, sizeof(preferred), "%s", buf);
            break;
        }
    }
    freeifaddrs(ifaddr);

    const char *chosen = preferred[0] != '\0' ? preferred : fallback;
    if (chosen[0] == '\0') {
        return -1;
    }
    snprintf(ip_out, (size_t)ip_out_size, "%s", chosen);
    return 0;
}

const char *onvif_device_uuid(void) {
    /* Fixed, not randomly generated per boot - see header comment. Shaped
     * like a UUID (some clients validate the format loosely) but not
     * derived from real device entropy - doesn't need to be, there's no
     * registry of these to collide with for a single-device LAN service. */
    return "4e3f2a10-1234-4a39-8e31-0123456789ab";
}
