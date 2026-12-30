#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <time.h>
#include "esp_err.h"
#include "sdkconfig.h"

// Browser-based setup (Wi-Fi, the Zello account and channels) on port 80. Until
// onboarding is complete it also brings up a board-named open setup hotspot,
// with the page at http://192.168.4.1 (no captive portal). The hotspot turns
// off as soon as station Wi-Fi gets an IP; the web server itself remains
// available there. Call after net_wifi_init().
//
// After onboarding the hotspot can also be started on request (the Waveshare
// LR1121's Wi-Fi fallback and its MENU+BOOT combo). Such a hotspot is not
// taken down when Wi-Fi gets an IP: it stays up until
// web_config_hotspot_stop() or a restart (saving Wi-Fi restarts).
// The CardputerZero runs the app as a normal user, who can't listen on 80.
#if CONFIG_ZELLO_BOARD_CARDPUTER_ZERO
#define WEB_CONFIG_PORT 8960
#else
#define WEB_CONFIG_PORT 80
#endif

esp_err_t web_config_start(void);
// Local display only; never included in HTTP responses or settings backups.
const char *web_config_access_code(void);
esp_err_t web_config_hotspot_start(void);
void web_config_hotspot_stop(void);

// The newest backup at the root of the microSD card (scheff-zello-backup*.yaml
// or .yml, or an old zello-p4-backup*.xml), for the device to offer during
// onboarding. Mounts the card. Fills in the file name and its modification
// time; returns false if there is no card or no backup on it.
bool web_config_sd_backup_find(char *name, size_t size, time_t *mtime);

// Writes the complete backup to the SD card, as the web config's SD export
// does. `msg` gets a one-line result for the screen either way.
esp_err_t web_config_sd_backup_export(char *msg, size_t size);

// Imports a backup found above, exactly as the web config's SD import does.
// `msg` gets a one-line result for the screen either way.
esp_err_t web_config_sd_backup_import(const char *name, char *msg, size_t size);
