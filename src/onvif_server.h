/*
 * A minimal ONVIF HTTP/SOAP service - just enough for a generic ONVIF
 * client/NVR to discover this camera (see ws_discovery.h), read basic
 * device info, get the RTSP stream URI, and drive PTZ. This is
 * deliberately NOT a spec-compliant ONVIF implementation: SOAP bodies are
 * matched by a plain substring search for the operation name rather than
 * real XML parsing, and only a small subset of each service's operations
 * is implemented (whatever a typical basic client needs to work, not the
 * full WSDL surface). See onvif_server.c for exactly which operations are
 * handled and PTZ's safety-motivated behavior differences from the real
 * ONVIF PTZ spec.
 */
#ifndef ONVIF_SERVER_H
#define ONVIF_SERVER_H

/* Starts the ONVIF HTTP server thread. http_port is what it listens on
 * (also embedded in GetCapabilities' XAddrs fields). rtsp_port is
 * embedded in GetStreamUri's response. `onvif_user`/`onvif_password`
 * configure WS-Security UsernameToken auth (see onvif_auth.h) - pass an
 * empty string for `onvif_user` to leave the server open-access (this
 * project's original/default behavior). Returns 0 on success, -1 on
 * failure (e.g. couldn't bind). */
int onvif_server_start(int http_port, int rtsp_port, const char *onvif_user,
                        const char *onvif_password);

#endif /* ONVIF_SERVER_H */
