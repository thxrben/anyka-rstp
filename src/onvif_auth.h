/*
 * WS-Security UsernameToken (digest) verification for the ONVIF server -
 * see https://www.oasis-open.org/committees/download.php/13392/
 * oasis-200401-wss-soap-message-security-1.0.pdf, the classic
 * PasswordDigest scheme every ONVIF client speaks:
 *   digest = Base64(SHA1(Base64Decode(Nonce) + Created + Password))
 * (Created and Password are their raw bytes as-is, not base64-decoded;
 * only Nonce is base64 in the wire format and needs decoding first.)
 */
#ifndef ONVIF_AUTH_H
#define ONVIF_AUTH_H

#include <stddef.h>

/* Configures the required username/password. Passing an empty username
 * disables auth entirely (onvif_auth_check always succeeds) - this
 * project's default/backward-compatible behavior when no credentials are
 * configured (see anyka_config.h). */
void onvif_auth_configure(const char *user, const char *password);

/* Returns 1 if either auth is disabled (no username configured) or the
 * SOAP request body contains a valid wsse:UsernameToken matching the
 * configured credentials. Returns 0 otherwise (missing/malformed
 * UsernameToken, wrong username, or digest mismatch). */
int onvif_auth_check(const char *body, size_t body_len);

#endif /* ONVIF_AUTH_H */
