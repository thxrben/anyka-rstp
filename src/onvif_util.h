/*
 * Small shared helpers for the ONVIF layer (ws_discovery.c, onvif_server.c).
 */
#ifndef ONVIF_UTIL_H
#define ONVIF_UTIL_H

/* Fills ip_out (must be at least 16 bytes) with this device's own IPv4
 * address as a dotted-quad string, preferring an interface whose name
 * contains "wlan" (this camera's wifi interface) and falling back to the
 * first non-loopback IPv4 interface found. Returns 0 on success, -1 if no
 * suitable interface was found. Needed because ONVIF's WS-Discovery
 * ProbeMatch and the Media service's GetStreamUri response both need to
 * embed this device's own address as a literal string - there's no
 * "figure it out from the connection" shortcut for UDP multicast the way
 * there is for the RTSP/HTTP TCP servers (which could use getsockname on
 * an accepted connection instead, but this is simpler and works for both). */
int onvif_get_local_ip(char *ip_out, int ip_out_size);

/* A fixed, stable UUID-shaped string used as this device's ONVIF endpoint
 * reference. Doesn't need to be a real UUID (no registry to collide
 * with) - just needs to be stable across restarts so a client doesn't
 * treat every reboot as a new device. Derived from a fixed string, not
 * randomly generated per boot. */
const char *onvif_device_uuid(void);

#endif /* ONVIF_UTIL_H */
