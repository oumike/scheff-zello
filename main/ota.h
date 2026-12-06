#pragma once

// Over-the-air updates straight from this repo's GitHub releases, over HTTPS
// with the certificate bundle the Zello connection uses:
//   https://github.com/oumike/scheff-zello/releases/latest   -> tag (redirect)
//   .../releases/download/<tag>/scheff-zello-<board>-ota.bin      the app image
//   .../releases/download/<tag>/scheff-zello-<board>-ota.bin.sig  its signature
// The image is hashed as it streams into the spare app slot, and its detached
// ECDSA P-256 signature is checked against the key built into the firmware
// (ota_signing_pubkey.h) before the slot is made bootable. A new image that
// does not stay up for 30 s is rolled back by the bootloader. NVS and the
// channel store are never touched.
//
// A background task checks 20 s after Wi-Fi comes up and then daily; it only
// reports. Installing is always a tap in Settings or a click in the web config.
//
// The CardputerZero (a Linux app) updates through its app store instead, and
// the host tests build the web handlers without ESP-IDF: both get the stubs
// below, which report updates as unsupported.

#include <stdbool.h>
#include <stddef.h>
#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif

#if defined(ESP_PLATFORM) && !CONFIG_ZELLO_BOARD_CARDPUTER_ZERO
#define OTA_SUPPORTED 1
#else
#define OTA_SUPPORTED 0
#endif

typedef enum {
    OTA_IDLE,
    OTA_CHECKING,
    OTA_UP_TO_DATE,
    OTA_AVAILABLE,
    OTA_INSTALLING,
    OTA_DONE,
    OTA_FAILED,
} ota_state_t;

typedef struct {
    ota_state_t state;
    bool layout_ok;    // false on a flash layout without two app slots
    char current[24];  // running version, e.g. "3.3.1"
    char latest[24];   // newest release tag once a check worked, e.g. "v3.3.2"
    char error[64];    // set in OTA_FAILED
    size_t written, total;  // install progress (total 0 = unknown)
} ota_status_t;

#if OTA_SUPPORTED
// Starts the scheduler task. Call once, after Wi-Fi is initialised.
void ota_start(void);
void ota_get_status(ota_status_t *out);
// False when busy, off Wi-Fi, already installed, or on an unsupported layout.
bool ota_check(void);
// Installs the release found by the last check, then restarts.
bool ota_install(void);
#else
static inline void ota_start(void) {}
static inline void ota_get_status(ota_status_t *out)
{
    *out = (ota_status_t){.state = OTA_IDLE};
}
static inline bool ota_check(void) { return false; }
static inline bool ota_install(void) { return false; }
#endif

static inline const char *ota_state_name(ota_state_t s)
{
    switch (s) {
    case OTA_IDLE: return "idle";
    case OTA_CHECKING: return "checking";
    case OTA_UP_TO_DATE: return "up-to-date";
    case OTA_AVAILABLE: return "available";
    case OTA_INSTALLING: return "installing";
    case OTA_DONE: return "done";
    case OTA_FAILED: return "failed";
    }
    return "?";
}

// 0-100, or -1 when the size is unknown.
static inline int ota_percent(const ota_status_t *s)
{
    return s->total ? (int)((unsigned long long)s->written * 100 / s->total) : -1;
}
