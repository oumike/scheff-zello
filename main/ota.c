// Over-the-air updates from GitHub releases: see ota.h. A C port of
// monster-cyberspace's ota_service.

#include "ota.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "mbedtls/pk.h"
#include "mbedtls/sha256.h"
#include "mem_caps.h"
#include "net_wifi.h"
#include "ota_logic.h"
#include "ota_signing_pubkey.h"

static const char *TAG = "ota";

#define REPO_URL "https://github.com/oumike/scheff-zello"
#if CONFIG_ZELLO_BOARD_TDISPLAY_P4
#define BOARD_SLUG "tdisplay-p4"
#elif CONFIG_ZELLO_BOARD_TANMATSU
#define BOARD_SLUG "tanmatsu"
#elif CONFIG_ZELLO_BOARD_TAB5
#define BOARD_SLUG "tab5"
#elif CONFIG_ZELLO_BOARD_TDECK
#define BOARD_SLUG "tdeck"
#elif CONFIG_ZELLO_BOARD_WIO_TRACKER_L2
#define BOARD_SLUG "wio-tracker-l2"
#elif CONFIG_ZELLO_BOARD_CARDPUTER_ADV
#define BOARD_SLUG "cardputer-adv"
#elif CONFIG_ZELLO_BOARD_WAVESHARE_LR1121
#define BOARD_SLUG "waveshare-lr1121"
#else
#error "No release image name for this board"
#endif

#define TIMEOUT_MS 20000
#define MAX_REDIRECTS 5
#define FIRST_CHECK_DELAY_MS 20000  // after Wi-Fi comes up
#define CHECK_INTERVAL_MS (24LL * 3600 * 1000)
#define VALID_AFTER_MS 30000
#define CHUNK 4096
#define SIG_MAX 128  // a DER ECDSA P-256 signature is at most 72 bytes

#if ZELLO_LOW_MEMORY
// Without PSRAM a check's 12 KB stack and its TLS session come out of the
// internal RAM the Zello connection also needs: the daily check waits until
// there is room rather than fail with no socket or no memory.
#define CHECK_MIN_FREE  (48 * 1024)
#define CHECK_MIN_BLOCK (24 * 1024)
#define CHECK_RETRY_MS  (60 * 1000)

static bool check_has_room(void)
{
    static bool s_logged;
    size_t free = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    size_t block = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    bool room = free >= CHECK_MIN_FREE && block >= CHECK_MIN_BLOCK;
    if (!room && !s_logged) {
        ESP_LOGW(TAG, "update check waiting for internal RAM (%u free, %u largest block)", (unsigned)free,
                 (unsigned)block);
    }
    s_logged = !room;
    return room;
}
#endif

static SemaphoreHandle_t s_mtx;
static ota_status_t s_st;
static bool s_busy;
static char s_location[256];
static bool s_location_too_long;

static void lock(void) { xSemaphoreTake(s_mtx, portMAX_DELAY); }
static void unlock(void) { xSemaphoreGive(s_mtx); }

static void set_state(ota_state_t st, const char *err)
{
    lock();
    s_st.state = st;
    strlcpy(s_st.error, err ? err : "", sizeof(s_st.error));
    unlock();
}

static esp_http_client_handle_t new_client(const char *url, esp_http_client_method_t method,
                                           http_event_handle_cb handler)
{
    esp_http_client_config_t cfg = {
        .url = url,
        .method = method,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = TIMEOUT_MS,
        .disable_auto_redirect = true,
        .max_redirection_count = MAX_REDIRECTS,
        // GitHub's redirects to its asset host carry long signed URLs.
        .buffer_size = 4096,
        .buffer_size_tx = 4096,
        .user_agent = "scheff-zello-ota",
        .event_handler = handler,
    };
    return esp_http_client_init(&cfg);
}

// Opens the client's URL for reading, following redirects by hand (the
// streaming API does not). Returns the status code, or -1 on a network error.
static int open_following(esp_http_client_handle_t h, int64_t *length)
{
    for (int hop = 0; hop <= MAX_REDIRECTS; hop++) {
        if (esp_http_client_open(h, 0) != ESP_OK) return -1;
        *length = esp_http_client_fetch_headers(h);
        int code = esp_http_client_get_status_code(h);
        if (code < 300 || code >= 400) return code;
        if (esp_http_client_set_redirection(h) != ESP_OK) return code;
        esp_http_client_close(h);
    }
    return -1;
}

static void http_err(char *err, size_t size, const char *what, int code)
{
    if (code < 0) snprintf(err, size, "%s: network error", what);
    else snprintf(err, size, "%s: HTTP %d", what, code);
}

static esp_err_t on_latest_event(esp_http_client_event_t *e)
{
    if (e->event_id == HTTP_EVENT_ON_HEADER && e->header_key && e->header_value &&
        !strcasecmp(e->header_key, "Location")) {
        s_location_too_long = strlcpy(s_location, e->header_value, sizeof(s_location)) >= sizeof(s_location);
    }
    return ESP_OK;
}

// /releases/latest answers 302 to /releases/tag/<tag>; the tag is read from
// that Location without following it.
static bool fetch_latest_tag(char *tag, size_t size, char *err, size_t err_size)
{
    esp_http_client_handle_t h = new_client(REPO_URL "/releases/latest", HTTP_METHOD_HEAD, on_latest_event);
    if (!h) {
        strlcpy(err, "out of memory", err_size);
        return false;
    }
    s_location[0] = 0;
    s_location_too_long = false;
    esp_err_t e = esp_http_client_perform(h);
    int code = e == ESP_OK ? esp_http_client_get_status_code(h) : -1;
    esp_http_client_cleanup(h);
    if (code < 300 || code >= 400) {
        http_err(err, err_size, "check", code);
        return false;
    }
    if (s_location_too_long || !ota_tag_from_location(s_location, tag, size)) {
        strlcpy(err, "no release yet", err_size);
        return false;
    }
    return true;
}

static bool fetch_signature(const char *url, uint8_t *buf, size_t cap, size_t *len, char *err, size_t err_size)
{
    esp_http_client_handle_t h = new_client(url, HTTP_METHOD_GET, NULL);
    if (!h) {
        strlcpy(err, "out of memory", err_size);
        return false;
    }
    int64_t total = 0;
    int code = open_following(h, &total);
    *len = 0;
    if (code == 200 && total <= (int64_t)cap) {
        while (*len < cap) {
            int n = esp_http_client_read(h, (char *)buf + *len, (int)(cap - *len));
            if (n <= 0) break;
            *len += n;
        }
    }
    esp_http_client_close(h);
    esp_http_client_cleanup(h);
    if (code != 200) http_err(err, err_size, "signature", code);
    else if (total > (int64_t)cap) strlcpy(err, "signature too large", err_size);
    else if (!*len) strlcpy(err, "empty signature", err_size);
    return code == 200 && total <= (int64_t)cap && *len > 0;
}

// Detached ECDSA P-256 (DER) over the image's SHA-256. Fails closed.
static bool verify_signature(const uint8_t hash[32], const uint8_t *sig, size_t sig_len)
{
    mbedtls_pk_context pk;
    mbedtls_pk_init(&pk);
    int rc = mbedtls_pk_parse_public_key(&pk, (const unsigned char *)OTA_SIGNING_PUBKEY_PEM,
                                         sizeof(OTA_SIGNING_PUBKEY_PEM));
    if (rc == 0) rc = mbedtls_pk_verify(&pk, MBEDTLS_MD_SHA256, hash, 32, sig, sig_len);
    mbedtls_pk_free(&pk);
    if (rc != 0) ESP_LOGE(TAG, "signature check failed: -0x%04x", (unsigned)-rc);
    return rc == 0;
}

// This project's two app slots (partitions.csv, or partitions_8mb.csv on the
// Cardputer-Adv) with the running app in one of them. A board still on the
// old single-slot table, or running under another table with OTA slots of its
// own (e.g. a launcher), gets no update.
#if CONFIG_ZELLO_BOARD_CARDPUTER_ADV
#define SLOT0_ADDR 0x20000
#define SLOT0_SIZE 0x300000
#define SLOT1_ADDR 0x320000
#define SLOT1_SIZE 0x300000
#else
#define SLOT0_ADDR 0x20000
#define SLOT0_SIZE 0x5F0000
#define SLOT1_ADDR 0xA50000
#define SLOT1_SIZE 0x5B0000
#endif
static bool layout_supports_update(void)
{
    const esp_partition_t *s0 =
        esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, NULL);
    const esp_partition_t *s1 =
        esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_1, NULL);
    const esp_partition_t *run = esp_ota_get_running_partition();
    return s0 && s1 && run && s0->address == SLOT0_ADDR && s0->size == SLOT0_SIZE && s1->address == SLOT1_ADDR &&
           s1->size == SLOT1_SIZE && (run->address == s0->address || run->address == s1->address);
}

static void do_check(void)
{
    set_state(OTA_CHECKING, NULL);
    char tag[sizeof(s_st.latest)], err[sizeof(s_st.error)];
    if (!fetch_latest_tag(tag, sizeof(tag), err, sizeof(err))) {
        ESP_LOGW(TAG, "check failed: %s", err);
        set_state(OTA_FAILED, err);
        return;
    }
    bool newer = ota_tag_is_newer(s_st.current, tag);
    lock();
    strlcpy(s_st.latest, tag, sizeof(s_st.latest));
    unlock();
    ESP_LOGI(TAG, "latest %s, running %s%s", tag, s_st.current, newer ? ": update available" : "");
    set_state(newer ? OTA_AVAILABLE : OTA_UP_TO_DATE, NULL);
}

static bool do_install(char *err, size_t err_size)
{
    char tag[sizeof(s_st.latest)];
    lock();
    strlcpy(tag, s_st.latest, sizeof(tag));
    unlock();
    const esp_partition_t *next = esp_ota_get_next_update_partition(NULL);
    if (!next) {
        strlcpy(err, "no update slot", err_size);
        return false;
    }
    char url[160];
    snprintf(url, sizeof(url), REPO_URL "/releases/download/%s/scheff-zello-" BOARD_SLUG "-ota.bin", tag);
    char sig_url[sizeof(url) + 4];
    snprintf(sig_url, sizeof(sig_url), "%s.sig", url);

    // The signature first: a release without one stops before the slot is touched.
    uint8_t sig[SIG_MAX];
    size_t sig_len = 0;
    if (!fetch_signature(sig_url, sig, sizeof(sig), &sig_len, err, err_size)) return false;

    char *chunk = heap_caps_malloc(CHUNK, MALLOC_CAP_DEFAULT);
    esp_http_client_handle_t h = chunk ? new_client(url, HTTP_METHOD_GET, NULL) : NULL;
    if (!h) {
        free(chunk);
        strlcpy(err, "out of memory", err_size);
        return false;
    }
    int64_t len = 0;
    int code = open_following(h, &len);
    if (code != 200 || len > (int64_t)next->size) {
        if (code != 200) http_err(err, err_size, "download", code);
        else strlcpy(err, "image too large: install over USB", err_size);
        esp_http_client_cleanup(h);
        free(chunk);
        return false;
    }
    esp_ota_handle_t ota = 0;
    if (esp_ota_begin(next, len > 0 ? (size_t)len : OTA_SIZE_UNKNOWN, &ota) != ESP_OK) {
        strlcpy(err, "could not erase the update slot", err_size);
        esp_http_client_cleanup(h);
        free(chunk);
        return false;
    }
    lock();
    s_st.written = 0;
    s_st.total = len > 0 ? (size_t)len : 0;
    unlock();

    mbedtls_sha256_context sha;
    mbedtls_sha256_init(&sha);
    mbedtls_sha256_starts(&sha, 0);
    size_t written = 0;
    bool ok = true;
    while (len <= 0 || written < (size_t)len) {
        int n = esp_http_client_read(h, chunk, CHUNK);
        if (n < 0) {
            strlcpy(err, "download failed", err_size);
            ok = false;
            break;
        }
        if (n == 0) {
            if (esp_http_client_is_complete_data_received(h)) break;
            strlcpy(err, "download stalled", err_size);
            ok = false;
            break;
        }
        if (esp_ota_write(ota, chunk, n) != ESP_OK) {
            strlcpy(err, "flash write failed", err_size);
            ok = false;
            break;
        }
        mbedtls_sha256_update(&sha, (const unsigned char *)chunk, n);
        written += n;
        lock();
        s_st.written = written;
        unlock();
    }
    esp_http_client_close(h);
    esp_http_client_cleanup(h);
    free(chunk);
    uint8_t digest[32];
    mbedtls_sha256_finish(&sha, digest);
    mbedtls_sha256_free(&sha);
    if (ok && len > 0 && written != (size_t)len) {
        strlcpy(err, "download incomplete", err_size);
        ok = false;
    }
    // Checked before the slot is made bootable: a tampered or corrupt image
    // fails here and is never booted.
    if (ok && !verify_signature(digest, sig, sig_len)) {
        strlcpy(err, "signature check failed", err_size);
        ok = false;
    }
    if (!ok) {
        esp_ota_abort(ota);
        return false;
    }
    if (esp_ota_end(ota) != ESP_OK) {
        strlcpy(err, "image invalid", err_size);
        return false;
    }
    if (esp_ota_set_boot_partition(next) != ESP_OK) {
        strlcpy(err, "could not select the new slot", err_size);
        return false;
    }
    ESP_LOGI(TAG, "installed %s (%u bytes) in %s", tag, (unsigned)written, next->label);
    return true;
}

static void worker(void *arg)
{
    if (arg) {
        set_state(OTA_INSTALLING, NULL);
        char err[sizeof(s_st.error)];
        if (do_install(err, sizeof(err))) {
            set_state(OTA_DONE, NULL);
            vTaskDelay(pdMS_TO_TICKS(2000));  // long enough for the screen and web page to say so
            esp_restart();
        }
        ESP_LOGE(TAG, "install failed: %s", err);
        set_state(OTA_FAILED, err);
    } else {
        do_check();
    }
    lock();
    s_busy = false;
    unlock();
    vTaskDelete(NULL);
}

static bool begin(bool install)
{
    if (!s_mtx || !net_wifi_has_ip()) return false;
    lock();
    // The UI, the web config and the scheduler all start jobs.
    bool blocked = s_busy || !s_st.layout_ok || s_st.state == OTA_DONE || (install && !s_st.latest[0]);
    if (!blocked) s_busy = true;
    unlock();
    if (blocked) return false;
    // Internal RAM for the stack: flash writes run with the cache off.
    if (xTaskCreate(worker, install ? "ota_install" : "ota_check", 12288, install ? (void *)1 : NULL, 2, NULL) !=
        pdPASS) {
        lock();
        s_busy = false;
        unlock();
        return false;
    }
    return true;
}

static void scheduler(void *arg)
{
    bool valid_marked = false, was_up = false;
    int64_t next_check_ms = 0;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        int64_t now = esp_timer_get_time() / 1000;
        if (!valid_marked && now >= VALID_AFTER_MS) {
            valid_marked = true;
            esp_ota_img_states_t st;
            if (esp_ota_get_state_partition(esp_ota_get_running_partition(), &st) == ESP_OK &&
                st == ESP_OTA_IMG_PENDING_VERIFY) {
                ESP_LOGI(TAG, "new firmware is running fine; keeping it");
            }
            esp_ota_mark_app_valid_cancel_rollback();
        }
        if (!s_st.layout_ok) continue;
        bool up = net_wifi_has_ip();
        if (up && !was_up) next_check_ms = now + FIRST_CHECK_DELAY_MS;
        was_up = up;
        if (!up || !next_check_ms || now < next_check_ms) continue;
#if ZELLO_LOW_MEMORY
        if (!check_has_room()) {
            next_check_ms = now + CHECK_RETRY_MS;
            continue;
        }
#endif
        next_check_ms = now + CHECK_INTERVAL_MS;
        begin(false);
    }
}

void ota_start(void)
{
    if (s_mtx) return;
    s_mtx = xSemaphoreCreateMutex();
    strlcpy(s_st.current, esp_app_get_description()->version, sizeof(s_st.current));
    s_st.layout_ok = layout_supports_update();
    if (!s_st.layout_ok) ESP_LOGW(TAG, "single app slot: flash a release over USB once to get updates");
    xTaskCreate(scheduler, "ota", 3072, NULL, 1, NULL);
}

void ota_get_status(ota_status_t *out)
{
    if (!s_mtx) {
        *out = (ota_status_t){.state = OTA_IDLE};
        return;
    }
    lock();
    *out = s_st;
    unlock();
}

bool ota_check(void) { return begin(false); }
bool ota_install(void) { return begin(true); }
