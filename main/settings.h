#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <strings.h>
#include "esp_err.h"

// Which Zello network the client talks to. The consumer network always needs a
// developer token; Zello Work takes the network name instead and accepts a
// plain username and password.
typedef enum {
    ZELLO_NET_CONSUMER,
    ZELLO_NET_WORK,
} zello_network_t;

// The developer token is a JWT signed with the key from the Zello developer
// console, so it is long: size the field for one with room to spare.
#define SETTINGS_TOKEN_MAX 1024

typedef struct {
    char username[33];
    char password[65];
    char auth_token[SETTINGS_TOKEN_MAX];
    char work_network[48];  // Zello Work network name (subdomain)
    char channel[65];       // the channel joined at logon
    char wifi_ssid[33];
    char wifi_pass[65];
    uint8_t network;    // zello_network_t
    uint8_t volume;     // 0-100
    uint8_t mic_gain;   // dB, 0-42
    bool auto_connect;  // join `channel` as soon as Wi-Fi is up
    bool ptt_latch;     // tap to start/stop talking instead of press-and-hold
    // Everything above is the NVS snapshot, byte for byte as older firmware
    // wrote it; fields from here on are stored as keys of their own, so a
    // downgrade or an OTA rollback still reads the snapshot.
    uint8_t vibrate;    // settings_vibrate_t: buzz when someone starts talking
} settings_t;

typedef enum {
    SETTINGS_VIBRATE_OFF,
    SETTINGS_VIBRATE_LIGHT,
    SETTINGS_VIBRATE_MEDIUM,
    SETTINGS_VIBRATE_STRONG,
} settings_vibrate_t;

#define SETTINGS_SNAPSHOT_BYTES offsetof(settings_t, vibrate)
_Static_assert(SETTINGS_SNAPSHOT_BYTES == 1338, "settings snapshot layout changed");

static inline const char *settings_vibrate_name(uint8_t level)
{
    static const char *const names[] = {"off", "light", "medium", "strong"};
    return level <= SETTINGS_VIBRATE_STRONG ? names[level] : "medium";
}

// The four names (any case) or their numbers 0-3.
static inline bool settings_vibrate_parse(const char *s, uint8_t *out)
{
    static const char *const names[] = {"off", "light", "medium", "strong"};
    for (uint8_t i = 0; s && i <= SETTINGS_VIBRATE_STRONG; i++) {
        if (!strcasecmp(s, names[i]) || (s[0] == '0' + i && !s[1])) {
            *out = i;
            return true;
        }
    }
    return false;
}

// Loaded at boot from a versioned NVS snapshot. During one-time migration,
// missing legacy fields use Kconfig defaults; legacy volume/mic_gain values
// above 100/42 are warned about and clamped. Other invalid persisted data
// returns an error without erasing it or replacing the current settings.
extern settings_t g_settings;

esp_err_t settings_load(void);
void settings_get(settings_t *out);
// Mutate a private, current snapshot under the settings lock, then persist and
// publish it. Failure leaves the live settings unchanged. The callback must
// not call settings APIs or notify UI/network consumers while holding the lock.
typedef esp_err_t (*settings_update_cb_t)(settings_t *values, void *ctx);
esp_err_t settings_update(settings_update_cb_t update, void *ctx);
// Atomically persists all fields as one NVS blob, leaving the prior snapshot
// intact if the blob write fails. Legacy individual keys are not deleted.
esp_err_t settings_save(void);

// Set a field by name from a string (used by the console and the web config).
// Returns ESP_ERR_NOT_FOUND for an unknown key, ESP_ERR_INVALID_ARG for a bad
// value.
esp_err_t settings_set(const char *key, const char *value);
// The same parser for a transaction's private snapshot.
esp_err_t settings_set_field(settings_t *values, const char *key, const char *value);
// Set and persist one field in a single transaction.
esp_err_t settings_store(const char *key, const char *value);
void settings_print(void);

// wss:// URL for the configured network, into `buf`.
void settings_ws_url(char *buf, size_t size);
