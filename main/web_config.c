#include "web_config.h"
#include "mem_caps.h"

#include <ctype.h>
#include <dirent.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "audio.h"
#include "channel_list.h"
#include "crash_report.h"
#include "file_store.h"
#include "net_wifi.h"
#include "nvs.h"
#include "onboard.h"
#include "ota.h"
#include "sdcard.h"
#include "settings.h"
#include "xml_util.h"
#include "yaml_util.h"
#include "zello_client.h"
#if CONFIG_ZELLO_BOARD_CARDPUTER_ZERO
#include <unistd.h>
#ifdef __APPLE__
#include <sys/random.h>  // getentropy(), for the macOS simulator
#endif
#else
#include "esp_random.h"
#endif

static const char *TAG = "web";

#define JOIN_TIMEOUT_MS 20000
// A developer token is a long JWT, so the account POST is the biggest body we
// accept by a wide margin.
#define BODY_MAX   2048
#define BODY_READ_TIMEOUT_MS 15000
#define BODY_TIMEOUT_RETRIES 3
#define SCAN_MAX   30
// A full legacy XML list can exceed 100 KiB when each string byte is escaped.
#define IMPORT_MAX (4096 + 6 * sizeof(settings_t) + CHANNEL_LIST_MAX * \
                    (128 + 6 * (sizeof(((channel_entry_t *)0)->name) + sizeof(((channel_entry_t *)0)->desc))))
#define BACKUP_FILE_NAME "scheff-zello-backup.yaml"
#define SD_BACKUP_PATH   SDCARD_MOUNT "/" BACKUP_FILE_NAME
// Before the rename to Scheff for Zello (and YAML) the SD card backup was
// zello-p4-backup.xml; a card may still hold one, and import reads it.
#define SD_LEGACY_BACKUP_PATH SDCARD_MOUNT "/zello-p4-backup.xml"

#if CONFIG_ZELLO_BOARD_CARDPUTER_ZERO
// The Linux build generates these from web/index.html (linux/embed.cmake).
extern const char index_html_start[];
extern const unsigned long index_html_size;  // with the terminating NUL
#define index_html_end (index_html_start + index_html_size)
#else
extern const char index_html_start[] asm("_binary_index_html_start");
extern const char index_html_end[] asm("_binary_index_html_end");
#endif

static httpd_handle_t s_httpd;
static bool s_ap_stop_pending;
// A hotspot started with web_config_hotspot_start(): its owner stops it.
static volatile bool s_ap_on_request;
#define ACCESS_CODE_LEN 4
#define ACCESS_CODE_OLD_LEN 10  // saved by earlier releases; replaced on first start
#define AUTH_WINDOW_MS 60000
#define AUTH_ATTEMPTS 5
#define SESSION_COOKIE "scheff_zello_session"
static char s_access_code[ACCESS_CODE_LEN + 1], s_session[33];
static TickType_t s_auth_window;
static unsigned s_auth_failures;

static struct {
    enum { JOIN_IDLE, JOIN_BUSY, JOIN_OK, JOIN_FAILED } state;
    char ssid[33];
    char pass[65];
    char msg[96];
} s_join;

// ---- helpers ---------------------------------------------------------------

static esp_err_t send_json(httpd_req_t *req, cJSON *root)
{
    char *txt = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!txt) return httpd_resp_send_500(req);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t e = httpd_resp_sendstr(req, txt);
    free(txt);
    return e;
}

static esp_err_t send_error(httpd_req_t *req, const char *status, const char *msg)
{
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "error", msg);
    httpd_resp_set_status(req, status);
    return send_json(req, root);
}

static esp_err_t reject_request(httpd_req_t *req, const char *status, const char *msg)
{
    httpd_resp_set_hdr(req, "Connection", "close");
    send_error(req, status, msg);
    // Returning success would make HTTPD drain the remaining body before it
    // handles a queued close, defeating our deadline for a slow sender.
    return ESP_FAIL;
}

static esp_err_t send_ok(httpd_req_t *req)
{
    cJSON *root = cJSON_CreateObject();
    cJSON_AddBoolToObject(root, "ok", true);
    return send_json(req, root);
}

static esp_err_t random_bytes(void *out, size_t size)
{
#if CONFIG_ZELLO_BOARD_CARDPUTER_ZERO
    return getentropy(out, size) == 0 ? ESP_OK : ESP_FAIL;
#else
    esp_fill_random(out, size);
    return ESP_OK;
#endif
}

static esp_err_t auth_init(void)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open("web", NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    char stored[ACCESS_CODE_OLD_LEN + 1] = {0};
    size_t size = sizeof(stored);
    err = nvs_get_str(h, "access_code", stored, &size);
    if (err == ESP_OK && size == ACCESS_CODE_OLD_LEN + 1 && strspn(stored, "0123456789") == ACCESS_CODE_OLD_LEN) {
        err = ESP_ERR_NVS_NOT_FOUND;
    } else if (err == ESP_OK && size == sizeof(s_access_code) &&
               strspn(stored, "0123456789") == ACCESS_CODE_LEN) {
        memcpy(s_access_code, stored, sizeof(s_access_code));
    } else if (err == ESP_OK || err == ESP_ERR_NVS_INVALID_LENGTH) {
        err = ESP_ERR_INVALID_STATE;
    }
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        size_t digits = 0;
        while (digits < ACCESS_CODE_LEN) {
            uint8_t bytes[16];
            err = random_bytes(bytes, sizeof(bytes));
            if (err != ESP_OK) break;
            for (size_t i = 0; i < sizeof(bytes) && digits < ACCESS_CODE_LEN; i++)
                if (bytes[i] < 250) s_access_code[digits++] = '0' + bytes[i] % 10;
        }
        s_access_code[ACCESS_CODE_LEN] = 0;
        if (err == ESP_OK) err = nvs_set_str(h, "access_code", s_access_code);
        if (err == ESP_OK) err = nvs_commit(h);
    }
    nvs_close(h);
    if (err != ESP_OK) return err;
    uint8_t token[16];
    err = random_bytes(token, sizeof(token));
    if (err != ESP_OK) return err;
    for (size_t i = 0; i < sizeof(token); i++) snprintf(s_session + i * 2, 3, "%02x", token[i]);
    memset(token, 0, sizeof(token));
    s_auth_failures = 0;
    s_auth_window = xTaskGetTickCount();
    return ESP_OK;
}

const char *web_config_access_code(void)
{
    return s_httpd ? s_access_code : NULL;
}

static bool secret_matches(const char *value, size_t size, const char *expected, size_t expected_size)
{
    if (size != expected_size) return false;
    unsigned difference = 0;
    for (size_t i = 0; i < size; i++) difference |= (unsigned char)value[i] ^ (unsigned char)expected[i];
    return difference == 0;
}

static bool same_origin(httpd_req_t *req)
{
    char origin[192], host[160], expected[192];
    esp_err_t err = httpd_req_get_hdr_value_str(req, "Origin", origin, sizeof(origin));
    if (err == ESP_ERR_NOT_FOUND) return true;
    if (err != ESP_OK || httpd_req_get_hdr_value_str(req, "Host", host, sizeof(host)) != ESP_OK) return false;
    snprintf(expected, sizeof(expected), "http://%s", host);
    return !strcasecmp(origin, expected);
}

static bool authenticated(httpd_req_t *req)
{
    size_t size = httpd_req_get_hdr_value_len(req, "Cookie");
    if (!size || size > 4096) return false;
    char *cookie = malloc(size + 1);
    if (!cookie) return false;
    bool valid = false;
    if (httpd_req_get_hdr_value_str(req, "Cookie", cookie, size + 1) == ESP_OK) {
        for (const char *p = cookie; *p;) {
            while (*p == ' ' || *p == '\t' || *p == ';') p++;
            const char *end = p + strcspn(p, ";");
            size_t prefix = sizeof(SESSION_COOKIE "=") - 1;
            if ((size_t)(end - p) >= prefix && !strncmp(p, SESSION_COOKIE "=", prefix)) {
                valid = secret_matches(p + prefix, (size_t)(end - p) - prefix, s_session, sizeof(s_session) - 1);
                break;
            }
            p = end;
        }
    }
    free(cookie);
    return valid;
}

static esp_err_t h_authenticated(httpd_req_t *req)
{
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    if (!same_origin(req)) return reject_request(req, "403 Forbidden", "Open the device's own web page.");
    if (!authenticated(req)) return reject_request(req, "401 Unauthorized", "Enter the access code shown on the device.");
    const httpd_uri_t *route = req->user_ctx;
    req->user_ctx = route->user_ctx;
    return route->handler(req);
}

static esp_err_t read_body(httpd_req_t *req, size_t max, bool external, char **out)
{
    *out = NULL;
    const size_t size = req->content_len;
    esp_err_t err = ESP_OK;
    char *body = NULL;
    if (!size || size > max) {
        err = ESP_ERR_INVALID_SIZE;
    } else {
        body = external ? heap_caps_malloc(size + 1, MALLOC_CAP_LARGE) : malloc(size + 1);
        if (!body) err = ESP_ERR_NO_MEM;
    }

    size_t got = 0;
    unsigned timeouts = 0;
    TickType_t started = xTaskGetTickCount();
    while (err == ESP_OK && got < size) {
        if ((TickType_t)(xTaskGetTickCount() - started) >= pdMS_TO_TICKS(BODY_READ_TIMEOUT_MS)) {
            err = ESP_ERR_TIMEOUT;
            break;
        }
        int n = httpd_req_recv(req, body + got, req->content_len - got);
        if (n == HTTPD_SOCK_ERR_TIMEOUT) {
            if (++timeouts < BODY_TIMEOUT_RETRIES) continue;
            err = ESP_ERR_TIMEOUT;
        } else if (n <= 0 || (size_t)n > size - got) {
            err = ESP_FAIL;
        } else {
            got += (size_t)n;
        }
    }
    if (err == ESP_OK &&
        (TickType_t)(xTaskGetTickCount() - started) >= pdMS_TO_TICKS(BODY_READ_TIMEOUT_MS)) err = ESP_ERR_TIMEOUT;
    if (err == ESP_OK && memchr(body, 0, got)) err = ESP_ERR_INVALID_ARG;
    if (err != ESP_OK) {
        if (body) memset(body, 0, size + 1);
        free(body);
        return err;
    }
    body[got] = 0;
    *out = body;
    return ESP_OK;
}

static cJSON *read_json(httpd_req_t *req)
{
    char *body = NULL;
    if (read_body(req, BODY_MAX, false, &body) != ESP_OK) return NULL;
    size_t size = req->content_len;
    bool valid = true, in_string = false;
    for (size_t i = 0; i < size; i++) {
        unsigned char c = (unsigned char)body[i];
        if (in_string && c == '\\') {
            // cJSON represents strings with C terminators, so a decoded NUL
            // would silently change an identifier (or even an object key).
            if (i + 5 < size && !memcmp(body + i + 1, "u0000", 5)) valid = false;
            i++;
        } else if (c == '"') {
            in_string = !in_string;
        } else if (c < 0x20 && (in_string || (c != '\t' && c != '\r' && c != '\n'))) {
            valid = false;
        }
    }
    const char *end = NULL;
    cJSON *j = valid ? cJSON_ParseWithLengthOpts(body, size + 1, &end, false) : NULL;
    if (j) {
        while (end < body + size && (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n')) end++;
        if (end != body + size || !cJSON_IsObject(j)) {
            cJSON_Delete(j);
            j = NULL;
        }
    }
    // The token and the passwords passed through here; don't leave them in the
    // heap for whatever allocates this block next.
    memset(body, 0, size);
    free(body);
    return j;
}

static esp_err_t h_unlock(httpd_req_t *req)
{
    if (!same_origin(req)) return reject_request(req, "403 Forbidden", "Open the device's own web page.");
    TickType_t now = xTaskGetTickCount();
    if ((TickType_t)(now - s_auth_window) >= pdMS_TO_TICKS(AUTH_WINDOW_MS)) {
        s_auth_window = now;
        s_auth_failures = 0;
    }
    if (s_auth_failures >= AUTH_ATTEMPTS) {
        httpd_resp_set_hdr(req, "Retry-After", "60");
        return reject_request(req, "429 Too Many Requests", "Too many attempts. Wait a minute, then try again.");
    }
    cJSON *j = read_json(req);
    cJSON *code = j ? cJSON_GetObjectItemCaseSensitive(j, "code") : NULL;
    bool valid = cJSON_IsString(code) &&
                 secret_matches(code->valuestring, strlen(code->valuestring), s_access_code, ACCESS_CODE_LEN);
    if (cJSON_IsString(code)) memset(code->valuestring, 0, strlen(code->valuestring));
    cJSON_Delete(j);
    if (!valid) {
        s_auth_failures++;
        return reject_request(req, "401 Unauthorized", "Incorrect access code.");
    }
    char cookie[128];
    snprintf(cookie, sizeof(cookie), SESSION_COOKIE "=%s; HttpOnly; SameSite=Strict; Path=/", s_session);
    httpd_resp_set_hdr(req, "Set-Cookie", cookie);
    return send_ok(req);
}

static esp_err_t h_lock(httpd_req_t *req);

static esp_err_t check_empty_body(httpd_req_t *req, bool allow_json)
{
    if (!req->content_len) return ESP_OK;
    // Command buttons post {}, while GET handlers never accept a body.
    cJSON *j = allow_json ? read_json(req) : NULL;
    bool empty_object = j && cJSON_GetArraySize(j) == 0;
    cJSON_Delete(j);
    if (empty_object) return ESP_OK;
    return reject_request(req, "400 Bad Request",
                          allow_json ? "Send an empty body or an empty JSON object."
                                     : "This request does not accept a body.");
}

static esp_err_t h_lock(httpd_req_t *req)
{
    if (check_empty_body(req, true) != ESP_OK) return ESP_FAIL;
    httpd_resp_set_hdr(req, "Set-Cookie", SESSION_COOKIE "=; HttpOnly; SameSite=Strict; Path=/; Max-Age=0");
    return send_ok(req);
}

static const char *json_str(cJSON *obj, const char *key)
{
    cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
    return cJSON_IsString(v) ? v->valuestring : "";
}

static bool json_string_field(cJSON *obj, const char *key, size_t size, bool required, const char **out)
{
    cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (!v && !required) {
        *out = "";
        return true;
    }
    if (!cJSON_IsString(v) || !v->valuestring || strlen(v->valuestring) >= size ||
        (required && !v->valuestring[0])) return false;
    *out = v->valuestring;
    return true;
}

// ---- backup ----------------------------------------------------------------

// The backup is YAML: every setting, then the channel list. Strings are
// always quoted, so a password full of punctuation survives a hand edit.
static esp_err_t backup_write(yaml_write_cb_t write, void *ctx)
{
    settings_t settings;
    settings_get(&settings);
    channel_entry_t *list = heap_caps_malloc(CHANNEL_LIST_MAX * sizeof(*list), MALLOC_CAP_LARGE);
    if (!list) return ESP_ERR_NO_MEM;
    size_t n = channel_list_get(NULL, false, list, CHANNEL_LIST_MAX);

    esp_err_t err = yaml_write_text(write, ctx,
                                    "# Scheff for Zello backup: every setting and the channel list.\n"
                                    "# It holds your Wi-Fi password, Zello password and developer token\n"
                                    "# in clear text; store it accordingly.\n"
                                    "scheff-backup: 1\n"
                                    "settings:\n");
#define W(call) do { if (err == ESP_OK) err = call; } while (0)
    W(yaml_write_str(write, ctx, "  ", "network", settings.network == ZELLO_NET_WORK ? "work" : "consumer"));
    W(yaml_write_str(write, ctx, "  ", "username", settings.username));
    W(yaml_write_str(write, ctx, "  ", "password", settings.password));
    W(yaml_write_str(write, ctx, "  ", "auth_token", settings.auth_token));
    W(yaml_write_str(write, ctx, "  ", "work_network", settings.work_network));
    W(yaml_write_str(write, ctx, "  ", "channel", settings.channel));
    W(yaml_write_str(write, ctx, "  ", "wifi_ssid", settings.wifi_ssid));
    W(yaml_write_str(write, ctx, "  ", "wifi_pass", settings.wifi_pass));
    W(yaml_write_u32(write, ctx, "  ", "volume", settings.volume));
    W(yaml_write_u32(write, ctx, "  ", "mic_gain", settings.mic_gain));
    W(yaml_write_bool(write, ctx, "  ", "auto_connect", settings.auto_connect));
    W(yaml_write_bool(write, ctx, "  ", "ptt_latch", settings.ptt_latch));
    W(yaml_write_str(write, ctx, "  ", "vibrate", settings_vibrate_name(settings.vibrate)));
    W(yaml_write_text(write, ctx, n ? "channels:\n" : "channels: []\n"));
    for (size_t i = 0; i < n; i++) {
        W(yaml_write_str(write, ctx, "  - ", "name", list[i].name));
        W(yaml_write_str(write, ctx, "    ", "desc", list[i].desc));
        W(yaml_write_bool(write, ctx, "    ", "favorite", list[i].favorite));
        W(yaml_write_u32(write, ctx, "    ", "uses", list[i].uses));
    }
#undef W
    free(list);
    memset(&settings, 0, sizeof(settings));
    return err;
}

// What a YAML backup held. Settings start as the current ones, so a file that
// lists only some of them (a hand-trimmed one, say) changes only those.
typedef struct {
    settings_t settings;
    bool has_settings, has_channels;
    channel_entry_t *channels;
    size_t count;
    int item;  // the list index `channels[count - 1]` came from
} yaml_backup_t;

static esp_err_t backup_yaml_setting(void *ctx, const char *section, int item, const char *key, const char *value)
{
    (void)item;
    if (section && !strcmp(section, "settings") && key) {
        settings_t *s = ctx;
        uint32_t number;
#define STR(field) \
    if (!strcmp(key, #field)) \
        return strlcpy(s->field, value, sizeof(s->field)) < sizeof(s->field) ? ESP_OK : ESP_ERR_INVALID_ARG
        STR(username);
        STR(password);
        STR(auth_token);
        STR(work_network);
        STR(channel);
        STR(wifi_ssid);
        STR(wifi_pass);
#undef STR
        if (!strcmp(key, "network")) {
            if (!strcmp(value, "work")) s->network = ZELLO_NET_WORK;
            else if (!strcmp(value, "consumer")) s->network = ZELLO_NET_CONSUMER;
            else return ESP_ERR_INVALID_ARG;
        } else if (!strcmp(key, "volume")) {
            if (!yaml_u32(value, 100, &number)) return ESP_ERR_INVALID_ARG;
            s->volume = number;
        } else if (!strcmp(key, "mic_gain")) {
            if (!yaml_u32(value, 42, &number)) return ESP_ERR_INVALID_ARG;
            s->mic_gain = number;
        } else if (!strcmp(key, "auto_connect")) {
            if (!yaml_bool(value, &s->auto_connect)) return ESP_ERR_INVALID_ARG;
        } else if (!strcmp(key, "ptt_latch")) {
            if (!yaml_bool(value, &s->ptt_latch)) return ESP_ERR_INVALID_ARG;
        } else if (!strcmp(key, "vibrate")) {
            if (!settings_vibrate_parse(value, &s->vibrate)) return ESP_ERR_INVALID_ARG;
        }
        return ESP_OK;
    }
    return ESP_OK;
}

static esp_err_t backup_yaml_value(void *ctx, const char *section, int item, const char *key, const char *value)
{
    yaml_backup_t *b = ctx;
    if (!section) {
        // "zello-backup" is what the first YAML backups called it.
        if (key && (!strcmp(key, "scheff-backup") || !strcmp(key, "zello-backup")) && strcmp(value, "1")) {
            return ESP_ERR_INVALID_VERSION;
        }
        return ESP_OK;
    }
    if (!strcmp(section, "settings")) {
        b->has_settings = true;
        return backup_yaml_setting(&b->settings, section, item, key, value);
    }

    if (!strcmp(section, "channels")) {
        b->has_channels = true;
        if (!key) return ESP_OK;
        if (item < 0) return ESP_ERR_INVALID_ARG;  // a map where the list should be
        if (b->count == 0 || item != b->item) {
            if (b->count == CHANNEL_LIST_MAX) return ESP_ERR_INVALID_ARG;
            memset(&b->channels[b->count++], 0, sizeof(b->channels[0]));
            b->item = item;
        }
        channel_entry_t *e = &b->channels[b->count - 1];
        if (!strcmp(key, "name")) {
            if (strlcpy(e->name, value, sizeof(e->name)) >= sizeof(e->name)) return ESP_ERR_INVALID_ARG;
        } else if (!strcmp(key, "desc")) {
            if (strlcpy(e->desc, value, sizeof(e->desc)) >= sizeof(e->desc)) return ESP_ERR_INVALID_ARG;
        } else if (!strcmp(key, "favorite")) {
            if (!yaml_bool(value, &e->favorite)) return ESP_ERR_INVALID_ARG;
        } else if (!strcmp(key, "uses")) {
            if (!yaml_u32(value, UINT32_MAX, &e->uses)) return ESP_ERR_INVALID_ARG;
        }
        return ESP_OK;
    }
    return ESP_OK;  // an unknown section is ignored
}

// Reads the <settings> element out of an old XML backup. `*found` says whether
// there was one at all: a bare channel list is a valid thing to import.
static esp_err_t backup_parse_settings_xml(const char *xml, settings_t *settings, bool *found)
{
    const char *element = xml_find_element(xml, "settings");
    *found = element != NULL;
    if (!element) return ESP_OK;
    const char *end = xml_element_end(element);
    if (!end) return ESP_ERR_INVALID_ARG;

    char value[16];
    if (xml_attr(element, end, "version", value, sizeof(value)) != 1 || strcmp(value, "1")) {
        return ESP_ERR_INVALID_VERSION;
    }

    memset(settings, 0, sizeof(*settings));
#define READ_STR(field) \
    do { \
        if (xml_attr(element, end, #field, settings->field, sizeof(settings->field)) != 1) \
            return ESP_ERR_INVALID_ARG; \
    } while (0)
    READ_STR(username);
    READ_STR(password);
    READ_STR(auth_token);
    READ_STR(work_network);
    READ_STR(channel);
    READ_STR(wifi_ssid);
    READ_STR(wifi_pass);
#undef READ_STR

    if (xml_attr(element, end, "network", value, sizeof(value)) != 1) return ESP_ERR_INVALID_ARG;
    if (!strcmp(value, "work")) settings->network = ZELLO_NET_WORK;
    else if (!strcmp(value, "consumer")) settings->network = ZELLO_NET_CONSUMER;
    else return ESP_ERR_INVALID_ARG;

    uint32_t number;
    if (!xml_attr_u32(element, end, "volume", 100, &number)) return ESP_ERR_INVALID_ARG;
    settings->volume = number;
    if (!xml_attr_u32(element, end, "mic_gain", 42, &number)) return ESP_ERR_INVALID_ARG;
    settings->mic_gain = number;
    if (!xml_attr_bool(element, end, "auto_connect", &settings->auto_connect)) return ESP_ERR_INVALID_ARG;
    if (!xml_attr_bool(element, end, "ptt_latch", &settings->ptt_latch)) return ESP_ERR_INVALID_ARG;
    return ESP_OK;
}

static void restored_wifi_task(void *arg)
{
    vTaskDelay(pdMS_TO_TICKS(500));
    settings_t settings;
    settings_get(&settings);
    net_wifi_connect(settings.wifi_ssid, settings.wifi_pass);
    onboard_settings_changed();
    vTaskDelete(NULL);
}

typedef struct {
    const settings_t *settings;
    const char *yaml;
    bool wifi_changed, reconnecting;
} restore_settings_t;

static esp_err_t restore_settings(settings_t *values, void *ctx)
{
    restore_settings_t *restore = ctx;
    char ssid[sizeof(values->wifi_ssid)], pass[sizeof(values->wifi_pass)];
    strlcpy(ssid, values->wifi_ssid, sizeof(ssid));
    strlcpy(pass, values->wifi_pass, sizeof(pass));
    // Merge partial YAML against the current snapshot, not the one captured
    // before parsing and channel-list I/O.
    esp_err_t err = ESP_OK;
    if (restore->yaml) err = yaml_parse(restore->yaml, backup_yaml_setting, values, NULL);
    else *values = *restore->settings;
    restore->wifi_changed = strcmp(ssid, values->wifi_ssid) || strcmp(pass, values->wifi_pass);
    restore->reconnecting = restore->wifi_changed && values->wifi_ssid[0];
    memset(pass, 0, sizeof(pass));
    return err;
}

static esp_err_t backup_apply_settings(const settings_t *settings, const char *yaml,
                                      bool *wifi_changed, bool *reconnecting)
{
    restore_settings_t restore = {.settings = settings, .yaml = yaml};
    esp_err_t err = settings_update(restore_settings, &restore);
    if (err != ESP_OK) return err;
    *wifi_changed = restore.wifi_changed;
    *reconnecting = restore.reconnecting;
    settings_t current;
    settings_get(&current);
    audio_set_volume(current.volume);
    audio_set_mic_gain(current.mic_gain);
    zello_reconfigure();
    if (*reconnecting) {
        if (xTaskCreate(restored_wifi_task, "restore_wifi", 4096, NULL, 5, NULL) != pdPASS) {
            *reconnecting = false;
            onboard_settings_changed();
        }
    } else {
        onboard_settings_changed();
    }
    return ESP_OK;
}

// ---- handlers --------------------------------------------------------------

static esp_err_t h_index(httpd_req_t *req)
{
    if (check_empty_body(req, false) != ESP_OK) return ESP_FAIL;
    httpd_resp_set_type(req, "text/html");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "Content-Security-Policy", "frame-ancestors 'none'");
    httpd_resp_set_hdr(req, "Referrer-Policy", "no-referrer");
    return httpd_resp_send(req, index_html_start, index_html_end - index_html_start - 1);
}

static esp_err_t h_status(httpd_req_t *req)
{
    if (check_empty_body(req, false) != ESP_OK) return ESP_FAIL;
    settings_t settings;
    settings_get(&settings);
    zello_status_t zs;
    zello_get_status(&zs);

    cJSON *root = cJSON_CreateObject();
    char ip[16] = "";
    bool sta = net_wifi_sta_ip(ip, sizeof(ip));

    cJSON *wifi = cJSON_AddObjectToObject(root, "wifi");
    cJSON_AddStringToObject(wifi, "ssid", settings.wifi_ssid);
    cJSON_AddBoolToObject(wifi, "connected", sta);
    cJSON_AddStringToObject(wifi, "ip", ip);

    // Neither password nor the token ever leaves the device; only whether one
    // is stored.
    cJSON *acct = cJSON_AddObjectToObject(root, "account");
    cJSON_AddStringToObject(acct, "network", settings.network == ZELLO_NET_WORK ? "work" : "consumer");
    cJSON_AddStringToObject(acct, "username", settings.username);
    cJSON_AddStringToObject(acct, "work_network", settings.work_network);
    cJSON_AddBoolToObject(acct, "has_password", settings.password[0] != 0);
    cJSON_AddBoolToObject(acct, "has_token", settings.auth_token[0] != 0);

    static const char *const STATES[] = {"offline", "connecting", "signing_in", "online", "failed"};
    cJSON *zello = cJSON_AddObjectToObject(root, "zello");
    cJSON_AddStringToObject(zello, "state", STATES[zs.state]);
    cJSON_AddStringToObject(zello, "channel", settings.channel);
    cJSON_AddNumberToObject(zello, "users_online", zs.users_online);
    cJSON_AddBoolToObject(zello, "talking", zs.ptt);
    cJSON_AddBoolToObject(zello, "receiving", zs.receiving);
    cJSON_AddStringToObject(zello, "talker", zs.talker);
    cJSON_AddStringToObject(zello, "error", zs.error);

    cJSON *ap = cJSON_AddObjectToObject(root, "ap");
    cJSON_AddBoolToObject(ap, "active", net_wifi_ap_active());
    cJSON_AddStringToObject(ap, "ssid", net_wifi_ap_active() ? net_wifi_ap_ssid() : "");

    static const char *const JOIN_STATES[] = {"idle", "joining", "ok", "failed"};
    cJSON *join = cJSON_AddObjectToObject(root, "join");
    cJSON_AddStringToObject(join, "state", JOIN_STATES[s_join.state]);
    cJSON_AddStringToObject(join, "ssid", s_join.ssid);
    cJSON_AddStringToObject(join, "msg", s_join.msg);

    cJSON *audio = cJSON_AddObjectToObject(root, "audio");
    cJSON_AddNumberToObject(audio, "volume", g_settings.volume);
    cJSON_AddNumberToObject(audio, "mic_gain", g_settings.mic_gain);
    cJSON_AddBoolToObject(audio, "ptt_latch", g_settings.ptt_latch);
    cJSON_AddStringToObject(audio, "vibrate", settings_vibrate_name(g_settings.vibrate));

    cJSON_AddNumberToObject(root, "channels", channel_list_count());
    cJSON_AddNumberToObject(root, "favorites", channel_list_favorite_count());
    cJSON_AddBoolToObject(root, "onboarded", onboard_complete());

    // What the page should offer: the CardputerZero's Wi-Fi belongs to its
    // OS, and its backups live in a folder rather than on a card.
    cJSON *device = cJSON_AddObjectToObject(root, "device");
#if CONFIG_ZELLO_BOARD_CARDPUTER_ZERO
    cJSON_AddBoolToObject(device, "os_wifi", true);
    cJSON_AddBoolToObject(device, "crash_reports", false);
#else
    cJSON_AddBoolToObject(device, "os_wifi", false);
    // Reports are written to the microSD card, so none without a slot.
    cJSON_AddBoolToObject(device, "crash_reports", SDCARD_SUPPORTED);
#endif
    cJSON_AddBoolToObject(device, "storage", SDCARD_SUPPORTED);
    // Only this board has a vibration motor.
#if CONFIG_ZELLO_BOARD_WAVESHARE_LR1121
    cJSON_AddBoolToObject(device, "vibrate", true);
#else
    cJSON_AddBoolToObject(device, "vibrate", false);
#endif
    cJSON_AddStringToObject(device, "storage_on", SDCARD_ON);
    cJSON_AddStringToObject(device, "storage_from", SDCARD_FROM);

    // Absent where there are no over-the-air updates (the CardputerZero
    // updates from its app store), so the page leaves the section out.
#if OTA_SUPPORTED
    ota_status_t os;
    ota_get_status(&os);
    cJSON *ota = cJSON_AddObjectToObject(root, "ota");
    cJSON_AddBoolToObject(ota, "layout_ok", os.layout_ok);
    cJSON_AddStringToObject(ota, "state", ota_state_name(os.state));
    cJSON_AddStringToObject(ota, "current", os.current);
    cJSON_AddStringToObject(ota, "latest", os.latest);
    cJSON_AddStringToObject(ota, "error", os.error);
    cJSON_AddNumberToObject(ota, "percent", ota_percent(&os));
#endif
    return send_json(req, root);
}

static esp_err_t h_log(httpd_req_t *req)
{
    if (check_empty_body(req, false) != ESP_OK) return ESP_FAIL;
    char *log = malloc(ZELLO_LOG_MAX);
    if (!log) return httpd_resp_send_500(req);
    zello_get_log(log, ZELLO_LOG_MAX);
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "log", log);
    free(log);
    return send_json(req, root);
}

static esp_err_t h_scan(httpd_req_t *req)
{
    if (check_empty_body(req, false) != ESP_OK) return ESP_FAIL;
    net_wifi_ap_t *aps = calloc(SCAN_MAX, sizeof(*aps));
    if (!aps) return httpd_resp_send_500(req);
    int n = net_wifi_scan(aps, SCAN_MAX);
    if (n < 0) {
        free(aps);
        return send_error(req, "503 Service Unavailable", "Scan failed. Try again.");
    }
    cJSON *arr = cJSON_CreateArray();
    for (int i = 0; i < n; i++) {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "ssid", aps[i].ssid);
        cJSON_AddNumberToObject(o, "rssi", aps[i].rssi);
        cJSON_AddBoolToObject(o, "secure", aps[i].secure);
        cJSON_AddItemToArray(arr, o);
    }
    free(aps);
    return send_json(req, arr);
}

static void join_task(void *arg)
{
    net_join_result_t res = net_wifi_join(s_join.ssid, s_join.pass, JOIN_TIMEOUT_MS);
    switch (res) {
    case NET_JOIN_OK: s_join.msg[0] = 0; break;
    case NET_JOIN_BAD_PASSWORD: strlcpy(s_join.msg, "The password was rejected.", sizeof(s_join.msg)); break;
    case NET_JOIN_NOT_FOUND:
        snprintf(s_join.msg, sizeof(s_join.msg), "Couldn't find \"%s\". Check the name, or scan again.", s_join.ssid);
        break;
    case NET_JOIN_TIMEOUT: strlcpy(s_join.msg, "Timed out waiting for the network.", sizeof(s_join.msg)); break;
    default: strlcpy(s_join.msg, "Couldn't connect to the network.", sizeof(s_join.msg)); break;
    }
    if (res == NET_JOIN_OK && onboard_save_wifi(s_join.ssid, s_join.pass) != ESP_OK) {
        res = NET_JOIN_FAILED;
        strlcpy(s_join.msg, "Connected, but couldn't save the Wi-Fi settings.", sizeof(s_join.msg));
    }
    memset(s_join.pass, 0, sizeof(s_join.pass));
    s_join.state = res == NET_JOIN_OK ? JOIN_OK : JOIN_FAILED;
    vTaskDelete(NULL);
}

static esp_err_t h_wifi(httpd_req_t *req)
{
    cJSON *j = read_json(req);
    if (!j) return reject_request(req, "400 Bad Request", "Bad request.");
    const char *ssid = json_str(j, "ssid");
    if (!ssid[0] || strlen(ssid) > 32) {
        cJSON_Delete(j);
        return send_error(req, "400 Bad Request", "Enter a network name.");
    }
    if (s_join.state == JOIN_BUSY) {
        cJSON_Delete(j);
        return send_error(req, "409 Conflict", "Already connecting. Wait a moment.");
    }
    strlcpy(s_join.ssid, ssid, sizeof(s_join.ssid));
    strlcpy(s_join.pass, json_str(j, "pass"), sizeof(s_join.pass));
    cJSON_Delete(j);
    s_join.msg[0] = 0;
    s_join.state = JOIN_BUSY;
    // Answer first: joining can move the hotspot's channel and drop the phone
    // for a moment. The page polls /api/status for the outcome.
    if (xTaskCreate(join_task, "web_join", 6144, NULL, 5, NULL) != pdPASS) {
        s_join.state = JOIN_FAILED;
        return send_error(req, "500 Internal Server Error", "Couldn't start the join.");
    }
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "state", "joining");
    return send_json(req, root);
}

static esp_err_t h_account(httpd_req_t *req)
{
    cJSON *j = read_json(req);
    if (!j) return reject_request(req, "400 Bad Request", "Bad request.");
    const char *err = NULL;
    // A blank password or token keeps the stored one; the page never sees
    // either, so it cannot echo them back.
    esp_err_t e = onboard_save_account(json_str(j, "network"), json_str(j, "username"), json_str(j, "password"),
                                       json_str(j, "auth_token"), json_str(j, "work_network"), &err);
    cJSON_Delete(j);
    if (e != ESP_OK) return send_error(req, "400 Bad Request", err ? err : "Couldn't save.");
    return send_ok(req);
}

static esp_err_t update_audio(settings_t *values, void *ctx)
{
    cJSON *j = ctx;
    cJSON *volume = cJSON_GetObjectItemCaseSensitive(j, "volume");
    cJSON *gain = cJSON_GetObjectItemCaseSensitive(j, "mic_gain");
    cJSON *latch = cJSON_GetObjectItemCaseSensitive(j, "ptt_latch");
    if (cJSON_IsNumber(volume) && volume->valuedouble >= 0 && volume->valuedouble <= 100) {
        values->volume = (uint8_t)volume->valuedouble;
    }
    if (cJSON_IsNumber(gain) && gain->valuedouble >= 0 && gain->valuedouble <= 42) {
        values->mic_gain = (uint8_t)gain->valuedouble;
    }
    if (cJSON_IsBool(latch)) values->ptt_latch = cJSON_IsTrue(latch);
    cJSON *vibrate = cJSON_GetObjectItemCaseSensitive(j, "vibrate");
    if (vibrate && !(cJSON_IsString(vibrate) && settings_vibrate_parse(vibrate->valuestring, &values->vibrate))) {
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_OK;
}

static esp_err_t h_audio(httpd_req_t *req)
{
    cJSON *j = read_json(req);
    if (!j) return reject_request(req, "400 Bad Request", "Bad request.");
    esp_err_t err = settings_update(update_audio, j);
    cJSON_Delete(j);
    if (err == ESP_ERR_INVALID_ARG) return send_error(req, "400 Bad Request", "Bad request.");
    if (err != ESP_OK) {
        return send_error(req, "500 Internal Server Error", "Couldn't save the audio settings.");
    }
    settings_t settings;
    settings_get(&settings);
    audio_set_volume(settings.volume);
    audio_set_mic_gain(settings.mic_gain);
    return send_ok(req);
}

// ---- channels --------------------------------------------------------------

// Decodes %XX and '+' in a query value, in place.
static bool url_decode(char *s)
{
    char *o = s;
    for (; *s; s++) {
        if (*s == '+') {
            *o++ = ' ';
        } else if (*s == '%') {
            if (!isxdigit((unsigned char)s[1]) || !isxdigit((unsigned char)s[2])) return false;
            char hex[3] = {s[1], s[2], 0};
            char decoded = (char)strtol(hex, NULL, 16);
            if (!decoded) return false;
            *o++ = decoded;
            s += 2;
        } else {
            *o++ = *s;
        }
    }
    *o = 0;
    return true;
}

// GET /api/channels[?q=text]
static esp_err_t h_channels(httpd_req_t *req)
{
    if (check_empty_body(req, false) != ESP_OK) return ESP_FAIL;
    enum { QUERY_MAX = sizeof(((channel_entry_t *)0)->name) - 1 };
    char qs[3 * QUERY_MAX + 3] = "", query[sizeof(qs)] = "";
    esp_err_t err = httpd_req_get_url_query_str(req, qs, sizeof(qs));
    if (err != ESP_OK && err != ESP_ERR_NOT_FOUND) {
        return send_error(req, "400 Bad Request", "The channel search is too long or invalid.");
    }
    if (err == ESP_OK) {
        err = httpd_query_key_value(qs, "q", query, sizeof(query));
        if (err != ESP_OK && err != ESP_ERR_NOT_FOUND) {
            return send_error(req, "400 Bad Request", "The channel search is too long or invalid.");
        }
    }
    if (!url_decode(query) || strlen(query) > QUERY_MAX) {
        return send_error(req, "400 Bad Request", "The channel search must fit in 64 UTF-8 bytes.");
    }

    channel_entry_t *list = calloc(CHANNEL_LIST_MAX, sizeof(*list));
    if (!list) return httpd_resp_send_500(req);
    size_t n = channel_list_get(query, false, list, CHANNEL_LIST_MAX);

    cJSON *arr = cJSON_CreateArray();
    for (size_t i = 0; i < n; i++) {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "name", list[i].name);
        cJSON_AddStringToObject(o, "desc", list[i].desc);
        cJSON_AddNumberToObject(o, "uses", list[i].uses);
        cJSON_AddBoolToObject(o, "favorite", list[i].favorite);
        cJSON_AddBoolToObject(o, "current", !strcmp(list[i].name, g_settings.channel));
        cJSON_AddItemToArray(arr, o);
    }
    free(list);
    return send_json(req, arr);
}

// POST /api/channels {orig_name, name, desc}: add or edit.
static esp_err_t h_channel_save(httpd_req_t *req)
{
    cJSON *j = read_json(req);
    if (!j) return reject_request(req, "400 Bad Request", "Bad request.");
    channel_entry_t entry = {0};
    const char *orig, *name, *desc, *error = NULL;
    if (!json_string_field(j, "name", sizeof(entry.name), true, &name)) {
        error = "A channel name of 1 to 64 UTF-8 bytes is required.";
    } else if (!json_string_field(j, "orig_name", sizeof(entry.name), false, &orig)) {
        error = "The original channel name must be a string of at most 64 UTF-8 bytes.";
    } else if (!json_string_field(j, "desc", sizeof(entry.desc), false, &desc)) {
        error = "The channel note must be a string of at most 63 UTF-8 bytes.";
    }
    if (error) {
        cJSON_Delete(j);
        return send_error(req, "400 Bad Request", error);
    }
    if (orig[0]) channel_list_find(orig, &entry);  // keep the favorite flag and use count
    strlcpy(entry.name, name, sizeof(entry.name));
    strlcpy(entry.desc, desc, sizeof(entry.desc));
    esp_err_t err = channel_list_put(orig[0] ? orig : NULL, &entry);
    cJSON_Delete(j);
    if (err == ESP_ERR_NO_MEM) {
        return send_error(req, "400 Bad Request", "The channel list is full. Delete one first.");
    }
    if (err != ESP_OK) return send_error(req, "500 Internal Server Error", "Couldn't save the channel list.");
    return send_ok(req);
}

// POST /api/channels/delete {name}
static esp_err_t h_channel_delete(httpd_req_t *req)
{
    cJSON *j = read_json(req);
    if (!j) return reject_request(req, "400 Bad Request", "Bad request.");
    const char *name;
    if (!json_string_field(j, "name", sizeof(((channel_entry_t *)0)->name), true, &name)) {
        cJSON_Delete(j);
        return send_error(req, "400 Bad Request", "A channel name of 1 to 64 UTF-8 bytes is required.");
    }
    esp_err_t err = channel_list_delete(name);
    cJSON_Delete(j);
    if (err == ESP_ERR_NOT_FOUND) return send_error(req, "404 Not Found", "No such channel.");
    if (err != ESP_OK) return send_error(req, "500 Internal Server Error", "Couldn't save the channel list.");
    return send_ok(req);
}

// POST /api/channels/favorite {name, favorite}
static esp_err_t h_channel_favorite(httpd_req_t *req)
{
    cJSON *j = read_json(req);
    if (!j) return reject_request(req, "400 Bad Request", "Bad request.");
    const char *name;
    cJSON *favorite = cJSON_GetObjectItemCaseSensitive(j, "favorite");
    if (!json_string_field(j, "name", sizeof(((channel_entry_t *)0)->name), true, &name) ||
        !cJSON_IsBool(favorite)) {
        cJSON_Delete(j);
        return send_error(req, "400 Bad Request", "A channel name of 1 to 64 UTF-8 bytes and a boolean favorite are required.");
    }
    bool fav = cJSON_IsTrue(favorite);
    esp_err_t err = channel_list_set_favorite(name, fav);
    cJSON_Delete(j);
    if (err == ESP_ERR_NOT_FOUND) return send_error(req, "404 Not Found", "No such channel.");
    if (err != ESP_OK) return send_error(req, "500 Internal Server Error", "Couldn't save the channel list.");
    cJSON *root = cJSON_CreateObject();
    cJSON_AddBoolToObject(root, "favorite", fav);
    return send_json(req, root);
}

// POST /api/channels/join {name}: make it the channel we're signed in to.
static esp_err_t h_channel_join(httpd_req_t *req)
{
    cJSON *j = read_json(req);
    if (!j) return reject_request(req, "400 Bad Request", "Bad request.");
    const char *name;
    if (!json_string_field(j, "name", sizeof(((channel_entry_t *)0)->name), true, &name)) {
        cJSON_Delete(j);
        return send_error(req, "400 Bad Request", "A channel name of 1 to 64 UTF-8 bytes is required.");
    }
    const char *err = NULL;
    esp_err_t result = onboard_save_channel(name, &err);
    cJSON_Delete(j);
    if (result != ESP_OK) {
        return send_error(req, "400 Bad Request", err ? err : "Couldn't join that channel.");
    }
    return send_ok(req);
}

// POST /api/text {text}
static esp_err_t h_text(httpd_req_t *req)
{
    cJSON *j = read_json(req);
    if (!j) return reject_request(req, "400 Bad Request", "Bad request.");
    char text[257];
    strlcpy(text, json_str(j, "text"), sizeof(text));
    cJSON_Delete(j);
    esp_err_t err = zello_send_text(text);
    if (err == ESP_ERR_INVALID_STATE) return send_error(req, "409 Conflict", "Not signed in to a channel.");
    if (err != ESP_OK) return send_error(req, "400 Bad Request", "Couldn't send that message.");
    return send_ok(req);
}

// ---- export / import -------------------------------------------------------

static esp_err_t backup_http_write(void *ctx, const char *data, size_t len)
{
    return httpd_resp_send_chunk(ctx, data, len);
}

static esp_err_t backup_file_write(void *ctx, const char *data, size_t len)
{
    return fwrite(data, 1, len, ctx) == len ? ESP_OK : ESP_FAIL;
}

// GET /api/export: all settings and the channel list as one download.
static esp_err_t h_export_download(httpd_req_t *req)
{
    if (check_empty_body(req, false) != ESP_OK) return ESP_FAIL;
    httpd_resp_set_type(req, "application/yaml");
    httpd_resp_set_hdr(req, "Content-Disposition", "attachment; filename=\"" BACKUP_FILE_NAME "\"");
    esp_err_t err = backup_write(backup_http_write, req);
    return err == ESP_OK ? httpd_resp_send_chunk(req, NULL, 0) : err;
}

// What an import did, or why it failed (nothing changed, unless `fail` says
// otherwise). `status` is the HTTP status for a failure.
typedef struct {
    const char *fail;
    const char *status;
    char msg[96];
    size_t count;
    bool has_settings, channels_replaced, wifi_changed, reconnecting;
} import_outcome_t;

static void import_failed(import_outcome_t *o, const char *status, const char *fail)
{
    o->status = status;
    o->fail = fail;
}

static void import_yaml(const char *text, import_outcome_t *o)
{
    yaml_backup_t *b = heap_caps_calloc(1, sizeof(*b), MALLOC_CAP_LARGE);
    channel_entry_t *list = heap_caps_malloc(CHANNEL_LIST_MAX * sizeof(*list), MALLOC_CAP_LARGE);
    if (!b || !list) {
        free(b);
        free(list);
        import_failed(o, "500 Internal Server Error", "Not enough memory for the import; nothing was changed.");
        return;
    }
    settings_get(&b->settings);
    b->channels = list;

    int line = 0;
    esp_err_t err = yaml_parse(text, backup_yaml_value, b, &line);
    if (err == ESP_ERR_INVALID_VERSION) {
        import_failed(o, "400 Bad Request", "This backup is from a newer version; nothing was changed.");
    } else if (err == ESP_ERR_INVALID_ARG) {
        snprintf(o->msg, sizeof(o->msg), "Line %d of the backup isn't valid; nothing was changed.", line);
        import_failed(o, "400 Bad Request", o->msg);
    } else if (err != ESP_OK) {
        import_failed(o, "500 Internal Server Error", "Import failed; nothing was changed.");
    } else if (!b->has_settings && !b->has_channels) {
        import_failed(o, "400 Bad Request", "That file has no settings or channels; nothing was changed.");
    }

    // An empty list in the file leaves the device's list alone rather than
    // wiping it.
    o->count = channel_list_count();
    if (!o->fail && b->count) {
        err = channel_list_replace(b->channels, b->count, &o->count);
        if (err == ESP_OK) {
            o->channels_replaced = true;
        } else if (err != ESP_ERR_NOT_FOUND) {
            import_failed(o, "500 Internal Server Error", "Import failed; nothing was changed.");
        }
    }

    if (!o->fail && b->has_settings &&
        backup_apply_settings(&b->settings, text, &o->wifi_changed, &o->reconnecting) != ESP_OK) {
        import_failed(o, "500 Internal Server Error",
                      o->channels_replaced ? "The channel list was restored, but the settings could not be saved."
                                           : "The settings could not be saved.");
    }
    o->has_settings = b->has_settings;
    memset(b, 0, sizeof(*b));  // it held the passwords and the token
    free(b);
    free(list);
}

static void import_xml(const char *xml, import_outcome_t *o)
{
    if (xml_validate_document(xml) != ESP_OK) {
        import_failed(o, "400 Bad Request", "The XML backup is malformed; nothing was changed.");
        return;
    }
    settings_t restored;
    esp_err_t err = backup_parse_settings_xml(xml, &restored, &o->has_settings);
    if (err == ESP_ERR_INVALID_VERSION) {
        import_failed(o, "400 Bad Request", "This backup uses an unsupported settings version.");
        return;
    }
    if (err != ESP_OK) {
        import_failed(o, "400 Bad Request", "The backup settings are incomplete or invalid; nothing was changed.");
        return;
    }

    o->count = channel_list_count();
    err = channel_list_import_buffer(xml, &o->count);
    o->channels_replaced = err == ESP_OK;
    if (err == ESP_ERR_NOT_FOUND && !o->has_settings) {
        import_failed(o, "400 Bad Request", "That file has no <channel> entries; nothing was changed.");
        return;
    }
    if (err != ESP_OK && err != ESP_ERR_NOT_FOUND) {
        import_failed(o, err == ESP_ERR_INVALID_ARG ? "400 Bad Request" : "500 Internal Server Error",
                      "Import failed; nothing was changed.");
        return;
    }
    if (!o->channels_replaced) o->count = channel_list_count();

    if (o->has_settings && backup_apply_settings(&restored, NULL, &o->wifi_changed, &o->reconnecting) != ESP_OK) {
        import_failed(o, "500 Internal Server Error",
                      o->channels_replaced ? "The channel list was restored, but the settings could not be saved."
                                           : "The settings could not be saved.");
    }
}

// One import at a time, whether from the page or the device's own prompt.
static atomic_flag s_importing = ATOMIC_FLAG_INIT;

// A backup is YAML now; one that starts with '<' is an XML backup from before.
static void import_backup(const char *text, import_outcome_t *o)
{
    memset(o, 0, sizeof(*o));
    if (atomic_flag_test_and_set(&s_importing)) {
        import_failed(o, "409 Conflict", "Another import is running; nothing was changed.");
        return;
    }
    const char *p = text;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (!strncmp(p, "\xEF\xBB\xBF", 3)) p += 3;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p == '<') import_xml(text, o);
    else import_yaml(text, o);
    atomic_flag_clear(&s_importing);
}

static esp_err_t send_import(httpd_req_t *req, const import_outcome_t *o, const char *what)
{
    if (o->fail) return send_error(req, o->status, o->fail);
    cJSON *root = cJSON_CreateObject();
    cJSON_AddNumberToObject(root, "count", o->count);
    cJSON_AddStringToObject(root, "from", what);
    cJSON_AddBoolToObject(root, "settings", o->has_settings);
    cJSON_AddBoolToObject(root, "channels", o->channels_replaced);
    cJSON_AddBoolToObject(root, "wifi_changed", o->wifi_changed);
    cJSON_AddBoolToObject(root, "reconnecting", o->reconnecting);
    return send_json(req, root);
}

// POST /api/import: the body is a complete backup, or just a channel list.
static esp_err_t h_import_upload(httpd_req_t *req)
{
    char *buf = NULL;
    esp_err_t err = read_body(req, IMPORT_MAX, true, &buf);
    if (err == ESP_ERR_INVALID_SIZE) {
        return reject_request(req, "400 Bad Request", "That file is empty or too large.");
    }
    if (err == ESP_ERR_NO_MEM) return reject_request(req, "500 Internal Server Error", "Not enough memory for the upload.");
    if (err == ESP_ERR_TIMEOUT) return reject_request(req, "408 Request Timeout", "The upload timed out.");
    if (err != ESP_OK) {
        return reject_request(req, "400 Bad Request", "The upload is incomplete or contains a NUL byte.");
    }
    import_outcome_t o;
    import_backup(buf, &o);
    memset(buf, 0, req->content_len);  // the backup carries the passwords and the token
    free(buf);
    return send_import(req, &o, "upload");
}

static esp_err_t sd_error(httpd_req_t *req)
{
    return send_error(req, "503 Service Unavailable", SDCARD_MISSING);
}

// POST /api/sd/export and /api/sd/import: a complete backup at the root of the
// microSD card.
// Writes the complete backup to the card. ESP_ERR_NOT_FOUND: no card;
// otherwise `fail` says what went wrong.
static esp_err_t sd_export(const char **fail)
{
    *fail = "Couldn't write the backup " SDCARD_ON ".";
    if (sdcard_mount() != ESP_OK) return ESP_ERR_NOT_FOUND;
    if (file_store_recover(SD_BACKUP_PATH) != ESP_OK) {
        *fail = "Couldn't recover the backup " SDCARD_ON ".";
        return ESP_FAIL;
    }
    FILE *file = fopen(SD_BACKUP_PATH ".tmp", "w");
    if (!file) return ESP_FAIL;
    esp_err_t err = backup_write(backup_file_write, file);
    if (err == ESP_OK && fflush(file) != 0) err = ESP_FAIL;
    if (fclose(file) != 0) err = ESP_FAIL;
    if (err == ESP_OK) err = file_store_commit(SD_BACKUP_PATH);
    if (err != ESP_OK) {
        remove(SD_BACKUP_PATH ".tmp");
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t web_config_sd_backup_export(char *msg, size_t size)
{
    const char *fail;
    esp_err_t err = sd_export(&fail);
    if (err == ESP_ERR_NOT_FOUND) {
        strlcpy(msg, SDCARD_MISSING, size);
    } else if (err != ESP_OK) {
        strlcpy(msg, fail, size);
    } else {
        unsigned n = channel_list_count();
        snprintf(msg, size, "Saved the settings and %u channel%s to " BACKUP_FILE_NAME " " SDCARD_ON ".", n,
                 n == 1 ? "" : "s");
    }
    return err;
}

static esp_err_t h_sd_export(httpd_req_t *req)
{
    if (check_empty_body(req, true) != ESP_OK) return ESP_FAIL;
    const char *fail;
    esp_err_t err = sd_export(&fail);
    if (err == ESP_ERR_NOT_FOUND) return sd_error(req);
    if (err != ESP_OK) return send_error(req, "500 Internal Server Error", fail);
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "path", BACKUP_FILE_NAME);
    cJSON_AddNumberToObject(root, "count", channel_list_count());
    cJSON_AddBoolToObject(root, "settings", true);
    return send_json(req, root);
}

static esp_err_t backup_read_file(const char *path, char **out)
{
    *out = NULL;
    esp_err_t err = file_store_recover(path);
    if (err != ESP_OK) return err;
    FILE *file = fopen(path, "r");
    if (!file) return ESP_ERR_NOT_FOUND;
    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        return ESP_FAIL;
    }
    long size = ftell(file);
    if (size <= 0 || (size_t)size > IMPORT_MAX) {
        fclose(file);
        return ESP_ERR_INVALID_SIZE;
    }
    if (fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return ESP_FAIL;
    }
    char *data = heap_caps_malloc(size + 1, MALLOC_CAP_LARGE);
    if (!data) {
        fclose(file);
        return ESP_ERR_NO_MEM;
    }
    size_t got = fread(data, 1, size, file);
    bool ok = got == (size_t)size && !ferror(file);
    if (fclose(file) != 0) ok = false;
    err = !ok ? ESP_FAIL : memchr(data, 0, got) ? ESP_ERR_INVALID_ARG : ESP_OK;
    if (err != ESP_OK) {
        memset(data, 0, size + 1);
        free(data);
        return err;
    }
    data[got] = 0;
    *out = data;
    return ESP_OK;
}

static esp_err_t h_sd_import(httpd_req_t *req)
{
    if (check_empty_body(req, true) != ESP_OK) return ESP_FAIL;
    if (sdcard_mount() != ESP_OK) return sd_error(req);
    char *text = NULL;
    esp_err_t err = backup_read_file(SD_BACKUP_PATH, &text);
    if (err == ESP_ERR_NOT_FOUND) err = backup_read_file(SD_LEGACY_BACKUP_PATH, &text);
    if (err == ESP_ERR_NOT_FOUND) {
        return send_error(req, "404 Not Found", "No " BACKUP_FILE_NAME " " SDCARD_ON ".");
    }
    if (err == ESP_ERR_INVALID_SIZE) return send_error(req, "400 Bad Request", "That file is empty or too large.");
    if (err == ESP_ERR_INVALID_ARG) return send_error(req, "400 Bad Request", "The backup contains a NUL byte.");
    if (err != ESP_OK) return send_error(req, "500 Internal Server Error", "Couldn't read the backup " SDCARD_ON ".");
    import_outcome_t o;
    import_backup(text, &o);
    memset(text, 0, strlen(text));
    free(text);
    return send_import(req, &o, "sd");
}

// ---- the onboarding prompt -------------------------------------------------

static bool backup_name_ok(const char *name)
{
    static const struct {
        const char *prefix, *suffix;
    } kinds[] = {
        {"scheff-zello-backup", ".yaml"},
        {"scheff-zello-backup", ".yml"},
        {"zello-p4-backup", ".xml"},
    };
    size_t len = strlen(name);
    for (size_t i = 0; i < sizeof(kinds) / sizeof(kinds[0]); i++) {
        size_t p = strlen(kinds[i].prefix), x = strlen(kinds[i].suffix);
        if (len >= p + x && !strncasecmp(name, kinds[i].prefix, p) && !strcasecmp(name + len - x, kinds[i].suffix)) {
            return true;
        }
    }
    return false;
}

bool web_config_sd_backup_find(char *name, size_t size, time_t *mtime)
{
    name[0] = 0;
    *mtime = 0;
    if (sdcard_mount() != ESP_OK) return false;
    // An export the power cut short leaves only its .tmp; finish it first.
    file_store_recover(SD_BACKUP_PATH);
    DIR *dir = opendir(SDCARD_MOUNT);
    if (!dir) return false;
    bool found = false;
    struct dirent *e;
    while ((e = readdir(dir))) {
        if (!backup_name_ok(e->d_name)) continue;
        char path[300];
        struct stat st;
        snprintf(path, sizeof(path), SDCARD_MOUNT "/%s", e->d_name);
        if (stat(path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0) continue;
        if (!found || st.st_mtime > *mtime) {
            found = true;
            *mtime = st.st_mtime;
            strlcpy(name, e->d_name, size);
        }
    }
    closedir(dir);
    return found;
}

esp_err_t web_config_sd_backup_import(const char *name, char *msg, size_t size)
{
    char path[300];
    snprintf(path, sizeof(path), SDCARD_MOUNT "/%s", name);
    char *text = NULL;
    esp_err_t err = sdcard_mount();
    if (err == ESP_OK) err = backup_read_file(path, &text);
    if (err != ESP_OK) {
        snprintf(msg, size, "Couldn't read %s " SDCARD_FROM ".", name);
        return err;
    }
    import_outcome_t o;
    import_backup(text, &o);
    memset(text, 0, strlen(text));
    free(text);
    if (o.fail) {
        strlcpy(msg, o.fail, size);
        return ESP_FAIL;
    }
    if (o.channels_replaced && o.has_settings) {
        snprintf(msg, size, "Restored the settings and %u channel%s.", (unsigned)o.count, o.count == 1 ? "" : "s");
    } else if (o.channels_replaced) {
        snprintf(msg, size, "Restored %u channel%s.", (unsigned)o.count, o.count == 1 ? "" : "s");
    } else {
        strlcpy(msg, "Restored the settings.", size);
    }
    ESP_LOGI(TAG, "onboarding import of %s: %s", name, msg);
    return ESP_OK;
}

// ---- crash reports ---------------------------------------------------------

static void crash_list_add(void *ctx, const char *name, long size)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "name", name);
    cJSON_AddNumberToObject(o, "size", size);
    cJSON_AddItemToArray(ctx, o);
}

// GET /api/crash: the last reset reason and every report file.
static esp_err_t h_crash_list(httpd_req_t *req)
{
    if (check_empty_body(req, false) != ESP_OK) return ESP_FAIL;
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "last_reset", crash_report_last_reset());
    cJSON *files = cJSON_AddArrayToObject(root, "files");
    cJSON_AddBoolToObject(root, "sd", crash_report_list(crash_list_add, files) == ESP_OK);
    return send_json(req, root);
}

// GET /api/crash/file?name=NNNN-crash.txt: one report as a download.
static esp_err_t h_crash_file(httpd_req_t *req)
{
    if (check_empty_body(req, false) != ESP_OK) return ESP_FAIL;
    char query[96], name[48];
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) != ESP_OK ||
        httpd_query_key_value(query, "name", name, sizeof(name)) != ESP_OK) {
        return send_error(req, "400 Bad Request", "No report named.");
    }
    FILE *f = crash_report_open(name);
    if (!f) return send_error(req, "404 Not Found", "No such report.");

    char disp[96];
    snprintf(disp, sizeof(disp), "attachment; filename=\"%s\"", name);
    bool elf = strstr(name, ".elf") != NULL;
    httpd_resp_set_type(req, elf ? "application/octet-stream" : "text/plain; charset=utf-8");
    httpd_resp_set_hdr(req, "Content-Disposition", disp);
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    char *buf = malloc(4096);
    esp_err_t err = buf ? ESP_OK : ESP_ERR_NO_MEM;
    size_t n;
    while (err == ESP_OK && (n = fread(buf, 1, 4096, f)) > 0) err = httpd_resp_send_chunk(req, buf, n);
    free(buf);
    fclose(f);
    if (err != ESP_OK) return err == ESP_ERR_NO_MEM ? httpd_resp_send_500(req) : err;
    return httpd_resp_send_chunk(req, NULL, 0);
}

// POST /api/crash/delete: removes every report.
static esp_err_t h_crash_delete(httpd_req_t *req)
{
    if (check_empty_body(req, true) != ESP_OK) return ESP_FAIL;
    cJSON *root = cJSON_CreateObject();
    cJSON_AddNumberToObject(root, "deleted", crash_report_delete_all());
    return send_json(req, root);
}

// POST /api/ota/check, /api/ota/install: start the job; /api/status follows it.
static esp_err_t h_ota_check(httpd_req_t *req)
{
    if (check_empty_body(req, true) != ESP_OK) return ESP_FAIL;
    if (!OTA_SUPPORTED) return send_error(req, "404 Not Found", "This device updates from its app store.");
    if (!ota_check()) return send_error(req, "409 Conflict", "Can't check now: busy, offline, or no update slot.");
    return send_ok(req);
}

static esp_err_t h_ota_install(httpd_req_t *req)
{
    if (check_empty_body(req, true) != ESP_OK) return ESP_FAIL;
    if (!OTA_SUPPORTED) return send_error(req, "404 Not Found", "This device updates from its app store.");
    if (!ota_install()) return send_error(req, "409 Conflict", "Can't install now: check for an update first.");
    return send_ok(req);
}

// ---- hotspot lifetime ------------------------------------------------------

// The hotspot goes as soon as station Wi-Fi has an address; from then on the
// web config is reached on the network the device joined.
static void ap_stop_task(void *arg)
{
    while (net_wifi_ap_active() && !net_wifi_has_ip() && !s_ap_on_request) vTaskDelay(pdMS_TO_TICKS(500));
    if (net_wifi_ap_active() && !s_ap_on_request) net_wifi_ap_stop();
    s_ap_stop_pending = false;
    vTaskDelete(NULL);
}

static void onboard_changed(void)
{
    if (net_wifi_ap_active() && !s_ap_stop_pending && !s_ap_on_request) {
        s_ap_stop_pending = true;
        if (xTaskCreate(ap_stop_task, "web_ap_stop", 3072, NULL, 3, NULL) != pdPASS) s_ap_stop_pending = false;
    }
}

esp_err_t web_config_hotspot_start(void)
{
    s_ap_on_request = true;
    esp_err_t err = net_wifi_ap_start();
    if (err == ESP_OK) ESP_LOGI(TAG, "setup hotspot up (on request)");
    else s_ap_on_request = false;
    return err;
}

void web_config_hotspot_stop(void)
{
    if (!s_ap_on_request) return;
    s_ap_on_request = false;
    net_wifi_ap_stop();
    ESP_LOGI(TAG, "setup hotspot down (on request)");
}

esp_err_t web_config_start(void)
{
    if (s_httpd) return ESP_OK;
    esp_err_t e = auth_init();
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "web access-code initialization failed: %s", esp_err_to_name(e));
        return e;
    }
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.server_port = WEB_CONFIG_PORT;
    cfg.max_uri_handlers = 28;
    cfg.lru_purge_enable = true;
    cfg.stack_size = 6144;
#if ZELLO_LOW_MEMORY
    cfg.max_open_sockets = 3;  // each open connection costs internal RAM
#endif
    e = httpd_start(&s_httpd, &cfg);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "httpd start: %s", esp_err_to_name(e));
        return e;
    }

    static httpd_uri_t uris[] = {
        {.uri = "/", .method = HTTP_GET, .handler = h_index},
        {.uri = "/api/unlock", .method = HTTP_POST, .handler = h_unlock},
        {.uri = "/api/lock", .method = HTTP_POST, .handler = h_lock},
        {.uri = "/api/status", .method = HTTP_GET, .handler = h_status},
        {.uri = "/api/log", .method = HTTP_GET, .handler = h_log},
        {.uri = "/api/scan", .method = HTTP_GET, .handler = h_scan},
        {.uri = "/api/wifi", .method = HTTP_POST, .handler = h_wifi},
        {.uri = "/api/account", .method = HTTP_POST, .handler = h_account},
        {.uri = "/api/audio", .method = HTTP_POST, .handler = h_audio},
        {.uri = "/api/channels", .method = HTTP_GET, .handler = h_channels},
        {.uri = "/api/channels", .method = HTTP_POST, .handler = h_channel_save},
        {.uri = "/api/channels/delete", .method = HTTP_POST, .handler = h_channel_delete},
        {.uri = "/api/channels/favorite", .method = HTTP_POST, .handler = h_channel_favorite},
        {.uri = "/api/channels/join", .method = HTTP_POST, .handler = h_channel_join},
        {.uri = "/api/text", .method = HTTP_POST, .handler = h_text},
        {.uri = "/api/export", .method = HTTP_GET, .handler = h_export_download},
        {.uri = "/api/import", .method = HTTP_POST, .handler = h_import_upload},
        {.uri = "/api/sd/export", .method = HTTP_POST, .handler = h_sd_export},
        {.uri = "/api/sd/import", .method = HTTP_POST, .handler = h_sd_import},
        {.uri = "/api/crash", .method = HTTP_GET, .handler = h_crash_list},
        {.uri = "/api/crash/file", .method = HTTP_GET, .handler = h_crash_file},
        {.uri = "/api/crash/delete", .method = HTTP_POST, .handler = h_crash_delete},
        {.uri = "/api/ota/check", .method = HTTP_POST, .handler = h_ota_check},
        {.uri = "/api/ota/install", .method = HTTP_POST, .handler = h_ota_install},
    };
    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) {
        httpd_uri_t route = uris[i];
        if (route.handler != h_index && route.handler != h_unlock) {
            route.handler = h_authenticated;
            route.user_ctx = &uris[i];
        }
        e = httpd_register_uri_handler(s_httpd, &route);
        if (e != ESP_OK) {
            ESP_LOGE(TAG, "registering web route: %s", esp_err_to_name(e));
            httpd_stop(s_httpd);
            s_httpd = NULL;
            return e;
        }
    }

    onboard_set_web_cb(onboard_changed);

    // Until onboarding is done, also offer the setup hotspot. Its monitor
    // turns it off after station Wi-Fi has a confirmed IP.
    if (!onboard_complete() && net_wifi_ap_start() == ESP_OK) {
        onboard_changed();
    }
    ESP_LOGI(TAG, "web config on port %d%s", WEB_CONFIG_PORT, net_wifi_ap_active() ? " (setup hotspot up)" : "");
    return ESP_OK;
}
