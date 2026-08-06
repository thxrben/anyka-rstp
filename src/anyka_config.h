/*
 * Reads /mnt/device_config.env - a plain KEY=value file on the SD card,
 * shared with ../../update.nor.sh (the parent firmware-patching project's
 * boot script, a separate codebase) so network settings (WiFi SSID/
 * password) and this project's own settings (NTP server, ONVIF
 * credentials) can be changed by editing one file on the SD card,
 * without recompiling anything or re-running prepare_sd_card.sh.
 *
 * Deliberately dead-simple format (one KEY=value per line, '#' comments,
 * no sections/quoting) so it's valid POSIX shell too - update.nor.sh
 * sources it directly (`. /mnt/device_config.env`). This project only
 * reads the keys it cares about (NTP_SERVER/ONVIF_USER/ONVIF_PASSWORD)
 * and silently ignores any others (e.g. WIFI_SSID/WIFI_PSK, which are
 * update.nor.sh's concern, not this program's).
 */
#ifndef ANYKA_CONFIG_H
#define ANYKA_CONFIG_H

#define ANYKA_CONFIG_FIELD_SIZE 128

typedef struct {
    /* Empty string = not configured / feature disabled. */
    char ntp_server[ANYKA_CONFIG_FIELD_SIZE];
    char onvif_user[ANYKA_CONFIG_FIELD_SIZE];
    char onvif_password[ANYKA_CONFIG_FIELD_SIZE];
} AnykaDeviceConfig;

/* Loads and parses /mnt/device_config.env. `out` is always fully
 * zeroed/initialized on return, whether or not the file was found - safe
 * to use unconditionally afterward. Returns 0 if the file was found and
 * read, -1 if it doesn't exist or couldn't be opened (not an error as
 * far as callers are concerned - every setting this file can configure
 * has a sensible "disabled" default). */
int anyka_config_load(AnykaDeviceConfig *out);

#endif /* ANYKA_CONFIG_H */
