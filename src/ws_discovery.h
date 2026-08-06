/*
 * WS-Discovery: the UDP multicast "how do ONVIF clients/NVRs find this
 * camera on the LAN" mechanism. Listens on 239.255.255.250:3702 (the fixed
 * WS-Discovery multicast group/port) for Probe messages and replies
 * unicast with a ProbeMatch pointing at this device's ONVIF HTTP service
 * (see onvif_server.h).
 */
#ifndef WS_DISCOVERY_H
#define WS_DISCOVERY_H

/* Starts the background responder thread. onvif_http_port is embedded in
 * the XAddrs field of every ProbeMatch reply. Returns 0 on success, -1 on
 * failure (e.g. couldn't join the multicast group). */
int ws_discovery_start(int onvif_http_port);

#endif /* WS_DISCOVERY_H */
