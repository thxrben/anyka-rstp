#include "anyka_config.h"

#include <stdio.h>
#include <string.h>

#define ANYKA_CONFIG_PATH "/mnt/device_config.env"

static char *trim(char *s) {
    while (*s == ' ' || *s == '\t') {
        s++;
    }
    size_t len = strlen(s);
    while (len > 0 && (s[len - 1] == '\n' || s[len - 1] == '\r' || s[len - 1] == ' ' ||
                        s[len - 1] == '\t')) {
        s[--len] = '\0';
    }
    return s;
}

/* Strips a single layer of surrounding "..." or '...' quotes, if present -
 * lets the file use `WIFI_SSID="my network"`-style shell quoting (needed
 * for update.nor.sh's own sourcing, e.g. values with spaces) without this
 * parser choking on the literal quote characters. */
static char *unquote(char *s) {
    size_t len = strlen(s);
    if (len >= 2 && ((s[0] == '"' && s[len - 1] == '"') || (s[0] == '\'' && s[len - 1] == '\''))) {
        s[len - 1] = '\0';
        s++;
    }
    return s;
}

static void set_field(char *field, size_t field_size, const char *value) {
    snprintf(field, field_size, "%s", value);
}

int anyka_config_load(AnykaDeviceConfig *out) {
    memset(out, 0, sizeof(*out));

    FILE *f = fopen(ANYKA_CONFIG_PATH, "r");
    if (!f) {
        return -1;
    }

    char line[256];
    while (fgets(line, sizeof(line), f)) {
        char *p = line;
        while (*p == ' ' || *p == '\t') {
            p++;
        }
        if (*p == '#' || *p == '\0' || *p == '\n') {
            continue;
        }

        char *eq = strchr(p, '=');
        if (!eq) {
            continue;
        }
        *eq = '\0';
        char *key = trim(p);
        char *value = unquote(trim(eq + 1));

        if (strcmp(key, "NTP_SERVER") == 0) {
            set_field(out->ntp_server, sizeof(out->ntp_server), value);
        } else if (strcmp(key, "ONVIF_USER") == 0) {
            set_field(out->onvif_user, sizeof(out->onvif_user), value);
        } else if (strcmp(key, "ONVIF_PASSWORD") == 0) {
            set_field(out->onvif_password, sizeof(out->onvif_password), value);
        }
        /* Anything else (WIFI_SSID, WIFI_PSK, AUTOSTART_ANYKA_IPC, ...)
         * is update.nor.sh's concern, not ours - silently ignored. */
    }

    fclose(f);
    return 0;
}
