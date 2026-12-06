// Zello client for the LilyGO T-Display-P4 (Wi-Fi through the ESP32-C6
// coprocessor, voice through the ES8311 codec) and the LilyGO T-Deck (the
// S3's own Wi-Fi, the ES7210 mic ADC and MAX98357A amplifier, keyboard and
// trackball) and the Seeed Wio Tracker L2 (the S3's own Wi-Fi, ES8311 DAC and
// ES7243E mic ADC, touch only) and the Nicolai Electronics Tanmatsu (Wi-Fi
// through its ESP32-C6, the ES8156 DAC to speaker or headphones, a keyboard,
// no microphone) and the M5Stack Tab5 (Wi-Fi through its ESP32-C6, the ES8388
// DAC and ES7210 mic ADC, touch only) and the M5Stack Cardputer-Adv (the S3's
// own Wi-Fi, an ES8311 codec, a keyboard, no PSRAM): the Zello Channels API over a
// WebSocket, Opus voice, channel text messages, and an LVGL UI backed by a
// browser-based config.

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "mem_caps.h"
#include "audio.h"
#include "board.h"
#include "channel_list.h"
#include "console_cmds.h"
#include "crash_report.h"
#include "display.h"
#if CONFIG_ZELLO_BOARD_TDECK || CONFIG_ZELLO_BOARD_TANMATSU || CONFIG_ZELLO_BOARD_CARDPUTER_ADV
#include "input_keys.h"
#endif
#include "net_wifi.h"
#include "ota.h"
#include "ptt.h"
#include "settings.h"
#include "ui.h"
#include "web_config.h"
#include "zello_client.h"

static const char *TAG = "main";

static void log_internal_ram(const char *when)
{
    ESP_LOGI(TAG, "internal RAM %s: %u free, %u largest block, %u lowest", when,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
}

static void audio_start(void)
{
    ESP_ERROR_CHECK(audio_init(zello_mic_frame));
    audio_set_volume(g_settings.volume);
    audio_set_mic_gain(g_settings.mic_gain);

    ESP_ERROR_CHECK(zello_init());
}

static esp_err_t wifi_init(void)
{
    // Wi-Fi needs a good slice of internal RAM, and on the T-Deck and the
    // Cardputer-Adv that is what runs short; say how much is left when it starts.
    log_internal_ram("before Wi-Fi");
    // A radio that will not start (e.g. C6 slave firmware too old for the
    // host's ESP-Hosted) must not boot-loop the device: keep the UI and the
    // console up so the problem can be seen.
    esp_err_t err = net_wifi_init();
    if (err != ESP_OK) ESP_LOGE(TAG, "Wi-Fi unavailable: %s", esp_err_to_name(err));
    return err;
}

void app_main(void)
{
    crash_report_init();
    ESP_ERROR_CHECK(settings_load());
    ESP_ERROR_CHECK(board_init());

    // A dead display must not take the radio down with it: the serial console
    // still works without it.
    esp_err_t disp_err = display_init();
    if (disp_err != ESP_OK) ESP_LOGE(TAG, "display init failed: %s", esp_err_to_name(disp_err));
#if CONFIG_ZELLO_BOARD_TDECK || CONFIG_ZELLO_BOARD_TANMATSU || CONFIG_ZELLO_BOARD_CARDPUTER_ADV
    if (disp_err == ESP_OK && input_keys_init() != ESP_OK) ESP_LOGE(TAG, "keyboard unavailable");
#endif
    if (channel_list_init() != ESP_OK) ESP_LOGE(TAG, "channel list storage unavailable");

#if ZELLO_LOW_MEMORY
    // Without PSRAM, Wi-Fi starts first, while the internal RAM is still
    // untouched by the audio and codec buffers: with them allocated first its
    // driver ran out at init.
    esp_err_t net_err = wifi_init();
    audio_start();
#else
    audio_start();
    esp_err_t net_err = wifi_init();
#endif
    crash_report_start();
    if (net_err == ESP_OK && g_settings.wifi_ssid[0]) {
        esp_err_t wifi_err = net_wifi_connect(g_settings.wifi_ssid, g_settings.wifi_pass);
        if (wifi_err != ESP_OK) ESP_LOGE(TAG, "Wi-Fi connection failed: %s", esp_err_to_name(wifi_err));
    } else if (net_err == ESP_OK) {
        ESP_LOGW(TAG, "no Wi-Fi configured: set it up on screen, or use 'wifi <ssid> <password>'");
    }

    if (net_err == ESP_OK) web_config_start();
    ota_start();

    ptt_button_start();
    if (disp_err == ESP_OK) {
        ui_start();
        display_reveal();
    }

    if (!g_settings.username[0]) {
        ESP_LOGW(TAG, "no Zello account configured: open the web config, or use 'set username <name>'");
    }
    console_start();
    log_internal_ram("after start");

    // The console and UI run in their own tasks. Keep waiting for a slow AP
    // here rather than allocating another task or abandoning boot login.
    if (net_err == ESP_OK && g_settings.auto_connect && g_settings.wifi_ssid[0]) {
        while (g_settings.auto_connect && !net_wifi_wait_ip(1000)) {}
        if (g_settings.auto_connect) {
            if (!net_wifi_wait_time(10000)) ESP_LOGW(TAG, "clock not set yet; the first sign-in may need a retry");
            esp_err_t err = zello_auto_connect();
            if (err != ESP_OK) ESP_LOGW(TAG, "automatic sign-in failed: %s", esp_err_to_name(err));
        }
    }
}
