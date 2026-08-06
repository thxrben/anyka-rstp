#include "onvif_auth.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* ---------------------------------------------------------------------- *
 * SHA1 - standard public-domain implementation (the algorithm is fixed by
 * spec, RFC 3174 - this is a straightforward from-scratch implementation,
 * not vendored code, verified against known test vectors before use in
 * onvif_auth_check below - see this project's build/test notes).
 * ---------------------------------------------------------------------- */
typedef struct {
    uint32_t state[5];
    uint32_t count[2];
    uint8_t buffer[64];
} Sha1Ctx;

#define SHA1_ROL(value, bits) (((value) << (bits)) | ((value) >> (32 - (bits))))

static void sha1_transform(uint32_t state[5], const uint8_t buffer[64]) {
    uint32_t w[80];
    for (int i = 0; i < 16; i++) {
        w[i] = ((uint32_t)buffer[i * 4] << 24) | ((uint32_t)buffer[i * 4 + 1] << 16) |
               ((uint32_t)buffer[i * 4 + 2] << 8) | ((uint32_t)buffer[i * 4 + 3]);
    }
    for (int i = 16; i < 80; i++) {
        w[i] = SHA1_ROL(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    }

    uint32_t a = state[0], b = state[1], c = state[2], d = state[3], e = state[4];

    for (int i = 0; i < 80; i++) {
        uint32_t f, k;
        if (i < 20) {
            f = (b & c) | ((~b) & d);
            k = 0x5A827999u;
        } else if (i < 40) {
            f = b ^ c ^ d;
            k = 0x6ED9EBA1u;
        } else if (i < 60) {
            f = (b & c) | (b & d) | (c & d);
            k = 0x8F1BBCDCu;
        } else {
            f = b ^ c ^ d;
            k = 0xCA62C1D6u;
        }
        uint32_t temp = SHA1_ROL(a, 5) + f + e + k + w[i];
        e = d;
        d = c;
        c = SHA1_ROL(b, 30);
        b = a;
        a = temp;
    }

    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
    state[4] += e;
}

static void sha1_init(Sha1Ctx *ctx) {
    ctx->state[0] = 0x67452301u;
    ctx->state[1] = 0xEFCDAB89u;
    ctx->state[2] = 0x98BADCFEu;
    ctx->state[3] = 0x10325476u;
    ctx->state[4] = 0xC3D2E1F0u;
    ctx->count[0] = ctx->count[1] = 0;
}

static void sha1_update(Sha1Ctx *ctx, const uint8_t *data, size_t len) {
    size_t i, j;
    j = (ctx->count[0] >> 3) & 63;
    if ((ctx->count[0] += (uint32_t)(len << 3)) < (len << 3)) {
        ctx->count[1]++;
    }
    ctx->count[1] += (uint32_t)(len >> 29);
    size_t part = 64 - j;
    if (len >= part) {
        memcpy(&ctx->buffer[j], data, part);
        sha1_transform(ctx->state, ctx->buffer);
        for (i = part; i + 63 < len; i += 64) {
            sha1_transform(ctx->state, &data[i]);
        }
        j = 0;
    } else {
        i = 0;
    }
    memcpy(&ctx->buffer[j], &data[i], len - i);
}

static void sha1_final(uint8_t digest[20], Sha1Ctx *ctx) {
    uint8_t finalcount[8];
    for (int i = 0; i < 8; i++) {
        finalcount[i] =
            (uint8_t)((ctx->count[(i >= 4 ? 0 : 1)] >> ((3 - (i & 3)) * 8)) & 255);
    }
    uint8_t c = 0200;
    sha1_update(ctx, &c, 1);
    c = 0000;
    while ((ctx->count[0] & 504) != 448) {
        sha1_update(ctx, &c, 1);
    }
    sha1_update(ctx, finalcount, 8);
    for (int i = 0; i < 20; i++) {
        digest[i] = (uint8_t)((ctx->state[i >> 2] >> ((3 - (i & 3)) * 8)) & 255);
    }
}

static void sha1(const uint8_t *data, size_t len, uint8_t digest[20]) {
    Sha1Ctx ctx;
    sha1_init(&ctx);
    sha1_update(&ctx, data, len);
    sha1_final(digest, &ctx);
}

/* ---------------------------------------------------------------------- *
 * Base64 encode/decode - standard alphabet, no line wrapping (not needed
 * for the short nonce/digest values used here).
 * ---------------------------------------------------------------------- */
static const char BASE64_ALPHABET[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static size_t base64_encode(const uint8_t *data, size_t len, char *out, size_t out_cap) {
    size_t out_len = 0;
    size_t i = 0;
    while (i + 2 < len && out_len + 4 < out_cap) {
        uint32_t n = ((uint32_t)data[i] << 16) | ((uint32_t)data[i + 1] << 8) | data[i + 2];
        out[out_len++] = BASE64_ALPHABET[(n >> 18) & 0x3F];
        out[out_len++] = BASE64_ALPHABET[(n >> 12) & 0x3F];
        out[out_len++] = BASE64_ALPHABET[(n >> 6) & 0x3F];
        out[out_len++] = BASE64_ALPHABET[n & 0x3F];
        i += 3;
    }
    size_t remaining = len - i;
    if (remaining > 0 && out_len + 4 < out_cap) {
        uint32_t n = (uint32_t)data[i] << 16;
        if (remaining == 2) {
            n |= (uint32_t)data[i + 1] << 8;
        }
        out[out_len++] = BASE64_ALPHABET[(n >> 18) & 0x3F];
        out[out_len++] = BASE64_ALPHABET[(n >> 12) & 0x3F];
        out[out_len++] = (remaining == 2) ? BASE64_ALPHABET[(n >> 6) & 0x3F] : '=';
        out[out_len++] = '=';
    }
    out[out_len] = '\0';
    return out_len;
}

static int base64_char_value(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

static size_t base64_decode(const char *in, uint8_t *out, size_t out_cap) {
    size_t out_len = 0;
    int vals[4];
    int n = 0;
    for (const char *p = in; *p && *p != '='; p++) {
        int v = base64_char_value(*p);
        if (v < 0) {
            continue; /* skip whitespace/newlines, tolerant of minor formatting */
        }
        vals[n++] = v;
        if (n == 4) {
            uint32_t triple = ((uint32_t)vals[0] << 18) | ((uint32_t)vals[1] << 12) |
                               ((uint32_t)vals[2] << 6) | (uint32_t)vals[3];
            if (out_len + 3 <= out_cap) {
                out[out_len++] = (uint8_t)((triple >> 16) & 0xFF);
                out[out_len++] = (uint8_t)((triple >> 8) & 0xFF);
                out[out_len++] = (uint8_t)(triple & 0xFF);
            }
            n = 0;
        }
    }
    if (n >= 2 && out_len + 1 <= out_cap) {
        uint32_t triple = ((uint32_t)vals[0] << 18) | ((uint32_t)vals[1] << 12);
        if (n >= 3) {
            triple |= (uint32_t)vals[2] << 6;
        }
        out[out_len++] = (uint8_t)((triple >> 16) & 0xFF);
        if (n == 3 && out_len + 1 <= out_cap) {
            out[out_len++] = (uint8_t)((triple >> 8) & 0xFF);
        }
    }
    return out_len;
}

/* ---------------------------------------------------------------------- *
 * WS-Security UsernameToken extraction + verification.
 * ---------------------------------------------------------------------- */
static const char *find_ci(const char *haystack, size_t haystack_len, const char *needle) {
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

/* Finds the opening tag of the first element whose LOCAL name (ignoring
 * any namespace prefix) is EXACTLY `local_name` - not merely a substring
 * match. This distinction matters: a naive substring search for
 * "Username" also matches inside "UsernameToken" (its own parent
 * element in the real WS-Security structure, which always appears
 * first) - an earlier version of this function did exactly that and
 * always extracted an empty string from the gap between
 * "...UsernameToken>" and the real "<wsse:Username>" that follows it,
 * silently breaking every single auth check regardless of credentials
 * (caught via a real end-to-end test with matching credentials that
 * still failed - see docs/onvif_compliance_testing.md). Requires the
 * character right before the match to be '<' or ':' (tag name start)
 * and the character right after to be '>', whitespace, or '/'
 * (self-closing) - i.e. the match must be a complete tag name, not a
 * prefix of a longer one. */
static const char *find_element_open_tag(const char *body, size_t body_len,
                                          const char *local_name) {
    size_t name_len = strlen(local_name);
    const char *search_from = body;
    size_t search_len = body_len;
    for (;;) {
        const char *m = find_ci(search_from, search_len, local_name);
        if (!m) {
            return NULL;
        }
        bool boundary_before = (m > body) && (m[-1] == '<' || m[-1] == ':');
        char after = (m + name_len < body + body_len) ? m[name_len] : '\0';
        bool boundary_after = (after == '>' || after == ' ' || after == '\t' || after == '/');
        if (boundary_before && boundary_after) {
            return m;
        }
        /* Not a real match (e.g. matched inside a longer tag/attribute
         * name) - keep searching past it. */
        size_t advance = (size_t)(m - search_from) + 1;
        if (advance >= search_len) {
            return NULL;
        }
        search_from = m + 1;
        search_len = body_len - (size_t)(search_from - body);
    }
}

/* Extracts the text content of the element found by
 * find_element_open_tag above. Handles attributes on the opening tag
 * (e.g. `<wsse:Password Type="...">`) by scanning to the closing '>'
 * before looking for content. Not real XML parsing - same
 * substring-based tradeoff as the rest of this project's ONVIF layer
 * (see onvif_server.c's header comment). */
static int extract_element_text(const char *body, size_t body_len, const char *local_name,
                                 char *out, size_t out_cap) {
    const char *tag = find_element_open_tag(body, body_len, local_name);
    if (!tag) {
        return -1;
    }
    size_t remaining = (size_t)(body + body_len - tag);
    const char *gt = memchr(tag, '>', remaining);
    if (!gt) {
        return -1;
    }
    const char *lt = memchr(gt + 1, '<', (size_t)(body + body_len - (gt + 1)));
    if (!lt) {
        return -1;
    }
    size_t len = (size_t)(lt - (gt + 1));
    if (len >= out_cap) {
        len = out_cap - 1;
    }
    memcpy(out, gt + 1, len);
    out[len] = '\0';
    return 0;
}

static char g_onvif_user[128];
static char g_onvif_password[128];
static int g_auth_enabled = 0;

void onvif_auth_configure(const char *user, const char *password) {
    if (user[0] == '\0') {
        g_auth_enabled = 0;
        return;
    }
    snprintf(g_onvif_user, sizeof(g_onvif_user), "%s", user);
    snprintf(g_onvif_password, sizeof(g_onvif_password), "%s", password);
    g_auth_enabled = 1;
    fprintf(stderr, "onvif_auth: WS-Security UsernameToken auth ENABLED for user '%s'\n",
            g_onvif_user);
}

int onvif_auth_check(const char *body, size_t body_len) {
    if (!g_auth_enabled) {
        return 1;
    }

    char username[128], password_digest_b64[128], nonce_b64[128], created[64];
    if (extract_element_text(body, body_len, "Username", username, sizeof(username)) != 0 ||
        extract_element_text(body, body_len, "Password", password_digest_b64,
                              sizeof(password_digest_b64)) != 0 ||
        extract_element_text(body, body_len, "Nonce", nonce_b64, sizeof(nonce_b64)) != 0 ||
        extract_element_text(body, body_len, "Created", created, sizeof(created)) != 0) {
        fprintf(stderr, "onvif_auth: request missing wsse:UsernameToken fields, rejecting\n");
        return 0;
    }

    if (strcmp(username, g_onvif_user) != 0) {
        fprintf(stderr, "onvif_auth: username mismatch ('%s'), rejecting\n", username);
        return 0;
    }

    uint8_t nonce_bytes[128];
    size_t nonce_len = base64_decode(nonce_b64, nonce_bytes, sizeof(nonce_bytes));

    /* digest = SHA1(nonce_bytes || created_bytes || password_bytes) */
    uint8_t hash_input[128 + 64 + 128];
    size_t pos = 0;
    if (nonce_len > sizeof(hash_input)) {
        nonce_len = sizeof(hash_input);
    }
    memcpy(hash_input + pos, nonce_bytes, nonce_len);
    pos += nonce_len;
    size_t created_len = strlen(created);
    if (pos + created_len > sizeof(hash_input)) {
        created_len = sizeof(hash_input) - pos;
    }
    memcpy(hash_input + pos, created, created_len);
    pos += created_len;
    size_t password_len = strlen(g_onvif_password);
    if (pos + password_len > sizeof(hash_input)) {
        password_len = sizeof(hash_input) - pos;
    }
    memcpy(hash_input + pos, g_onvif_password, password_len);
    pos += password_len;

    uint8_t digest[20];
    sha1(hash_input, pos, digest);

    char expected_digest_b64[64];
    base64_encode(digest, sizeof(digest), expected_digest_b64, sizeof(expected_digest_b64));

    if (strcmp(expected_digest_b64, password_digest_b64) != 0) {
        fprintf(stderr, "onvif_auth: password digest mismatch for user '%s', rejecting\n",
                username);
        return 0;
    }

    return 1;
}
