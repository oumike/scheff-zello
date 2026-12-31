// The Waveshare ESP32-S3-LR1121-OLED-1.54's UI: a 128x64 one-bit OLED and
// four buttons, built instead of the touch UI (ui*.c).
//
//   PTT   hold to talk (ptt.c); wakes the screen
//   MENU  next favourite channel / long: Info screen
//   BOOT  volume down / long: screen off
//   PWR   volume up (held 3 s it is the hardware power switch)
//   MENU+BOOT held 3 s: the setup hotspot, for 10 minutes
//
// One task polls the buttons every 10 ms and redraws when something changed
// or once a second. The timing rules live in oled_logic.c.

#include "ui.h"

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "lvgl.h"

#include "audio.h"
#include "board.h"
#include "channel_list.h"
#include "display.h"
#include "net_wifi.h"
#include "oled_logic.h"
#include "onboard.h"
#include "settings.h"
#include "web_config.h"
#include "zello_client.h"

static const char *TAG = "ui_oled";

#define POLL_MS 10
#define STATUS_EVERY 5          // polls between status reads (50 ms)
#define TICK_MS 1000
#define OVERLAY_MS 1500
#define INFO_MS 10000
#define COMBO_AP_MS 600000u
#define SHIFT_MS 300000u        // burn-in shift period
#define VOLUME_STEP 10
// The big line sits midway between the channel (rows 13-20) and the status (row 55).
#define BIG_Y 30
// A talker's name too long for the screen scrolls by, about 2 characters a second.
#define TALKER_SCROLL_PX_S 16

// esp_lvgl_port lights an OLED pixel where LVGL draws dark (see display.c):
// a white screen is a dark panel.
#define LIT  lv_color_black()
#define DARK lv_color_white()

typedef enum { AP_NONE, AP_FALLBACK, AP_COMBO } ap_mode_t;

static atomic_bool s_dirty = true;
static atomic_bool s_wake;
static atomic_bool s_lit = true;

// LVGL objects; touched only with display_lock() held.
static lv_obj_t *s_home, *s_bar, *s_channel, *s_bars[3], *s_battery, *s_big, *s_status;
static lv_obj_t *s_page, *s_page_title, *s_lines[4];
static lv_obj_t *s_overlay, *s_overlay_text;

// Input task state.
static oled_saver_t s_saver;
static btn_t s_menu, s_boot, s_pwr;
static pwr_key_t s_pwr_key;
static combo_t s_combo;
static wifi_fallback_t s_fallback;
static ap_mode_t s_ap_mode;
static uint32_t s_combo_at, s_overlay_until, s_info_until;
static bool s_info, s_overlay_on, s_onboarded, s_panel_lit = true;
static zello_status_t s_status_now;

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static void mark_dirty(void)
{
    atomic_store(&s_dirty, true);
}

// ---- drawing ---------------------------------------------------------------

static lv_obj_t *box(lv_obj_t *parent, int32_t x, int32_t y, int32_t w, int32_t h, lv_color_t bg)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_bg_color(o, bg, 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    return o;
}

static lv_obj_t *text(lv_obj_t *parent, const lv_font_t *font, int32_t x, int32_t y, int32_t w,
                      lv_color_t color)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_pos(l, x, y);
    // One line high: with a content height LVGL wraps rather than adding dots.
    lv_obj_set_size(l, w, lv_font_get_line_height(font));
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, color, 0);
    lv_label_set_text(l, "");
    return l;
}

static void show(lv_obj_t *o, bool on)
{
    if (on) lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
}

static void build(void)
{
    lv_obj_t *scr = lv_screen_active();
    lv_obj_remove_style_all(scr);
    lv_obj_set_style_bg_color(scr, DARK, 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    // Home: inverted title bar, the channel, the big line, the status line.
    s_home = box(scr, 0, 0, DISPLAY_H_RES, DISPLAY_V_RES, DARK);
    s_bar = box(s_home, 0, 0, DISPLAY_H_RES, 10, LIT);
    for (int i = 0; i < 3; i++) s_bars[i] = box(s_bar, 76 + i * 3, 7 - 2 * i, 2, 2 + 2 * i, DARK);
    // unscii_8 is 8 px a character: 5 for "100%+", 16 for the channel.
    s_battery = text(s_bar, &lv_font_unscii_8, 87, 1, 41, DARK);
    lv_obj_set_style_text_align(s_battery, LV_TEXT_ALIGN_RIGHT, 0);
    s_channel = text(s_home, &lv_font_unscii_8, 0, 13, DISPLAY_H_RES, LIT);
    lv_obj_set_style_text_align(s_channel, LV_TEXT_ALIGN_CENTER, 0);
    s_big = text(s_home, &lv_font_unscii_16, 0, BIG_Y, DISPLAY_H_RES, LIT);
    lv_obj_set_style_text_align(s_big, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_anim_duration(s_big, lv_anim_speed(TALKER_SCROLL_PX_S), 0);
    s_status = text(s_home, &lv_font_unscii_8, 0, 55, DISPLAY_H_RES, LIT);

    // Setup and Info: a title and four lines.
    s_page = box(scr, 0, 0, DISPLAY_H_RES, DISPLAY_V_RES, DARK);
    s_page_title = text(s_page, &lv_font_unscii_8, 0, 0, DISPLAY_H_RES, LIT);
    for (int i = 0; i < 4; i++) s_lines[i] = text(s_page, &lv_font_unscii_8, 0, 16 + i * 12, DISPLAY_H_RES, LIT);

    // The short overlay for a channel or volume change.
    s_overlay = box(scr, 4, 20, DISPLAY_H_RES - 8, 24, DARK);
    lv_obj_set_style_border_color(s_overlay, LIT, 0);
    lv_obj_set_style_border_width(s_overlay, 1, 0);
    s_overlay_text = text(s_overlay, &lv_font_unscii_8, 2, 8, DISPLAY_H_RES - 12, LIT);
    lv_obj_set_style_text_align(s_overlay_text, LV_TEXT_ALIGN_CENTER, 0);
    show(s_overlay, false);
}

static int wifi_bars(void)
{
    int rssi;
    if (!net_wifi_has_ip() || esp_wifi_sta_get_rssi(&rssi) != ESP_OK) return 0;
    return rssi > -60 ? 3 : rssi > -70 ? 2 : rssi > -80 ? 1 : 0;
}

static const char *state_text(const zello_status_t *st)
{
    if (!net_wifi_has_ip()) return "No Wi-Fi";
    switch (st->state) {
    // At most 8 characters, so "<state> vol 100" fits the 16-character line.
    case ZELLO_CONNECTING: return "Connect";
    case ZELLO_LOGGING_IN: return "Login";
    case ZELLO_ONLINE: return "Online";
    case ZELLO_FAILED: return st->error[0] ? st->error : "Failed";
    default: return "Offline";
    }
}

static void draw_home(const zello_status_t *st, uint32_t now)
{
    // Inverted for the whole of a transmission.
    bool tx = st->ptt || st->starting;
    lv_color_t fg = tx ? DARK : LIT, bg = tx ? LIT : DARK;
    lv_obj_set_style_bg_color(s_home, bg, 0);
    lv_obj_set_style_text_color(s_channel, fg, 0);
    lv_obj_set_style_text_color(s_big, fg, 0);
    lv_obj_set_style_text_color(s_status, fg, 0);

    // Burn-in: the title bar, channel and status line move 1 px every few minutes.
    int32_t shift = (now / SHIFT_MS) & 1;
    lv_obj_set_x(s_bar, shift);
    lv_obj_set_x(s_channel, shift);
    lv_obj_set_x(s_status, shift);

    settings_t settings;
    settings_get(&settings);
    const char *channel = st->channel[0] ? st->channel : settings.channel;
    lv_label_set_text(s_channel, channel[0] ? channel : "no channel");
    int bars = wifi_bars();
    for (int i = 0; i < 3; i++) show(s_bars[i], i < bars);
    uint8_t pct;
    char buf[80];
    if (board_battery_percent(&pct) == ESP_OK) {
        snprintf(buf, sizeof(buf), "%u%%%s", pct, board_charging() ? "+" : "");
    } else {
        buf[0] = 0;
    }
    lv_label_set_text(s_battery, buf);

    // unscii_16 fits 8 characters; anything longer drops to unscii_8 (16).
    if (st->ptt) snprintf(buf, sizeof(buf), "TX");
    else if (st->starting) snprintf(buf, sizeof(buf), "TX..");
    else if (st->receiving) snprintf(buf, sizeof(buf), "%s", st->talker[0] ? st->talker : "...");
    else if (st->state == ZELLO_ONLINE) snprintf(buf, sizeof(buf), "%lu online", (unsigned long)st->users_online);
    else snprintf(buf, sizeof(buf), "--");
    const lv_font_t *font = strlen(buf) > 8 ? &lv_font_unscii_8 : &lv_font_unscii_16;
    lv_obj_set_style_text_font(s_big, font, 0);
    lv_obj_set_height(s_big, lv_font_get_line_height(font));
    lv_obj_set_y(s_big, font == &lv_font_unscii_16 ? BIG_Y : BIG_Y + 4);
    // LVGL only scrolls when the name does not fit, and keeps its place when
    // the same text is set again on the next redraw.
    bool talker = !st->ptt && !st->starting && st->receiving && st->talker[0];
    lv_label_long_mode_t mode = talker ? LV_LABEL_LONG_MODE_SCROLL_CIRCULAR : LV_LABEL_LONG_MODE_DOTS;
    if (lv_label_get_long_mode(s_big) != mode) lv_label_set_long_mode(s_big, mode);
    lv_label_set_text(s_big, buf);

    if (st->state == ZELLO_FAILED && net_wifi_has_ip()) {
        lv_label_set_text(s_status, state_text(st));
    } else {
        snprintf(buf, sizeof(buf), "%s vol %u", state_text(st), settings.volume);
        lv_label_set_text(s_status, buf);
    }
}

static void draw_setup(void)
{
    lv_label_set_text(s_page_title, "Setup");
    if (net_wifi_ap_active()) {
        lv_label_set_text(s_lines[0], net_wifi_ap_ssid());
        lv_label_set_text(s_lines[1], "192.168.4.1");
    } else {
        char ip[16];
        lv_label_set_text(s_lines[0], "Open in browser:");
        lv_label_set_text(s_lines[1], net_wifi_sta_ip(ip, sizeof(ip)) ? ip : "no Wi-Fi yet");
    }
    lv_label_set_text_fmt(s_lines[2], "code %s", web_config_access_code());
    const char *next = !onboard_wifi_done()      ? "next: Wi-Fi"
                       : !onboard_account_done() ? "next: account"
                       : !onboard_channel_done() ? "next: channel"
                                                 : "change settings";
    lv_label_set_text(s_lines[3], next);
}

static void draw_info(void)
{
    settings_t settings;
    settings_get(&settings);
    char ip[16];
    lv_label_set_text(s_page_title, "Info");
    lv_label_set_text(s_lines[0], settings.wifi_ssid[0] ? settings.wifi_ssid : "no Wi-Fi");
    lv_label_set_text(s_lines[1], net_wifi_sta_ip(ip, sizeof(ip)) ? ip : "no IP");
    lv_label_set_text_fmt(s_lines[2], "code %s", web_config_access_code());
    lv_label_set_text_fmt(s_lines[3], "v%s", esp_app_get_description()->version);
}

static void redraw(uint32_t now)
{
    s_onboarded = onboard_complete();
    bool setup = !s_onboarded || s_ap_mode != AP_NONE;
    if (!display_lock()) return;
    if (s_info) draw_info();
    else if (setup) draw_setup();
    else draw_home(&s_status_now, now);
    show(s_page, s_info || setup);
    show(s_home, !(s_info || setup));
    show(s_overlay, s_overlay_on);
    display_unlock();
}

static void overlay(const char *msg, uint32_t now)
{
    if (!display_lock()) return;
    lv_label_set_text(s_overlay_text, msg);
    display_unlock();
    s_overlay_on = true;
    s_overlay_until = now + OVERLAY_MS;
    mark_dirty();
}

// ---- actions ---------------------------------------------------------------

static void next_channel(uint32_t now)
{
    channel_entry_t *list = heap_caps_malloc(CHANNEL_LIST_MAX * sizeof(*list), MALLOC_CAP_SPIRAM);
    if (!list) return;
    size_t n = channel_list_get(NULL, true, list, CHANNEL_LIST_MAX);
    if (n == 0) n = channel_list_get(NULL, false, list, CHANNEL_LIST_MAX);
    if (n > 0) {
        size_t next = 0;
        for (size_t i = 0; i < n; i++) {
            if (strcmp(list[i].name, s_status_now.channel) == 0) {
                next = (i + 1) % n;
                break;
            }
        }
        if (strcmp(list[next].name, s_status_now.channel) != 0) {
            ESP_LOGI(TAG, "channel -> %s", list[next].name);
            zello_set_channel(list[next].name);
        }
        overlay(list[next].name, now);
    } else {
        overlay("no channels", now);
    }
    heap_caps_free(list);
}

static void change_volume(int delta, uint32_t now)
{
    int v = g_settings.volume + delta;
    if (v > 100) v = 100;
    if (v < 0) v = 0;
    char buf[16];
    snprintf(buf, sizeof(buf), "%d", v);
    if (settings_store("volume", buf) == ESP_OK) audio_set_volume(v);
    snprintf(buf, sizeof(buf), "vol %d", v);
    overlay(buf, now);
}

static void hotspots(uint32_t now)
{
    bool has_ip = net_wifi_has_ip();
    if (wifi_fallback_poll(&s_fallback, s_onboarded, has_ip, now) && s_ap_mode == AP_NONE) {
        ESP_LOGW(TAG, "no Wi-Fi for a minute: starting the setup hotspot");
        if (web_config_hotspot_start() == ESP_OK) s_ap_mode = AP_FALLBACK;
        mark_dirty();
    }
    if (s_ap_mode == AP_FALLBACK && has_ip) {
        web_config_hotspot_stop();
        s_ap_mode = AP_NONE;
        mark_dirty();
    }
    if (s_ap_mode == AP_COMBO && now - s_combo_at >= COMBO_AP_MS) {
        // Still without Wi-Fi, it carries on as the fallback hotspot.
        if (has_ip || !s_onboarded) {
            web_config_hotspot_stop();
            s_ap_mode = AP_NONE;
        } else {
            s_ap_mode = AP_FALLBACK;
        }
        mark_dirty();
    }
}

static void combo_fired(uint32_t now)
{
    // Before onboarding the setup hotspot is already up, and must stay up.
    if (!s_onboarded) return;
    ESP_LOGI(TAG, "MENU+BOOT: starting the setup hotspot");
    if (s_ap_mode != AP_NONE || web_config_hotspot_start() == ESP_OK) {
        s_ap_mode = AP_COMBO;
        s_combo_at = now;
    }
    s_info = false;
    mark_dirty();
}

static void on_event(btn_event_t ev, char which, uint32_t now)
{
    if (ev == BTN_NONE) return;
    mark_dirty();
    switch (which) {
    case 'M':
        if (s_info) s_info = false;
        else if (ev == BTN_LONG) {
            s_info = true;
            s_info_until = now + INFO_MS;
        } else if (s_onboarded && s_ap_mode == AP_NONE) {
            next_channel(now);
        }
        break;
    case 'B':
        if (ev == BTN_LONG) oled_saver_force_off(&s_saver);
        else change_volume(-VOLUME_STEP, now);
        break;
    case 'P':
        if (ev == BTN_SHORT) change_volume(VOLUME_STEP, now);
        break;
    }
}

// ---- the task --------------------------------------------------------------

static void input_task(void *arg)
{
    uint32_t start = now_ms(), last_tick = start;
    oled_saver_init(&s_saver, start);
    pwr_key_init(&s_pwr_key, gpio_get_level(BOARD_PWR_BUTTON), start);
    unsigned polls = 0;
    bool was_rx = false;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(POLL_MS));
        uint32_t now = now_ms();

        if (polls++ % STATUS_EVERY == 0) {
            zello_get_status(&s_status_now);
            if (s_status_now.receiving && !was_rx) {
                board_vibrate(g_settings.vibrate);
                mark_dirty();
            } else if (!s_status_now.receiving && was_rx) {
                mark_dirty();
            }
            was_rx = s_status_now.receiving;
            oled_saver_receiving(&s_saver, s_status_now.receiving, now);
        }
        if (atomic_exchange(&s_wake, false)) oled_saver_button(&s_saver, now);

        bool menu = gpio_get_level(BOARD_MENU_BUTTON) == 0;
        bool boot = gpio_get_level(BOARD_BOOT_BUTTON) == 0;
        bool pwr = pwr_key_down(&s_pwr_key, gpio_get_level(BOARD_PWR_BUTTON), now);
        bool fresh = (menu && !s_menu.down) || (boot && !s_boot.down) || (pwr && !s_pwr.down);

        bool combo = combo_poll(&s_combo, menu, boot, now);
        btn_event_t ev_m = btn_poll(&s_menu, menu, now);
        btn_event_t ev_b = btn_poll(&s_boot, boot, now);
        btn_event_t ev_p = btn_poll(&s_pwr, pwr, now);

        if (fresh) {
            // A press that finds the screen dark only wakes it.
            if (!s_panel_lit) {
                if (menu) btn_swallow(&s_menu);
                if (boot) btn_swallow(&s_boot);
                if (pwr) btn_swallow(&s_pwr);
            }
            oled_saver_button(&s_saver, now);
        }
        if (combo_engaged(&s_combo)) {
            btn_swallow(&s_menu);
            btn_swallow(&s_boot);
            ev_m = ev_b = BTN_NONE;
        }
        if (combo) combo_fired(now);
        on_event(ev_m, 'M', now);
        on_event(ev_b, 'B', now);
        on_event(ev_p, 'P', now);

        hotspots(now);
        if (s_info && (int32_t)(now - s_info_until) >= 0) {
            s_info = false;
            mark_dirty();
        }
        if (s_overlay_on && (int32_t)(now - s_overlay_until) >= 0) {
            s_overlay_on = false;
            mark_dirty();
        }

        bool lit = oled_saver_lit(&s_saver, now);
        atomic_store(&s_lit, lit);
        if (lit != s_panel_lit) {
            if (lit) redraw(now);  // a fresh frame before the panel lights
            if (display_lock()) {
                display_backlight(lit);
                display_unlock();
            }
            s_panel_lit = lit;
        }

        if (now - last_tick >= TICK_MS) {
            last_tick = now;
            s_onboarded = onboard_complete();  // redraw() skips this while dark
            mark_dirty();
        }
        if (atomic_exchange(&s_dirty, false) && s_panel_lit) redraw(now);
    }
}

void ui_start(void)
{
    s_onboarded = onboard_complete();
    zello_get_status(&s_status_now);
    if (!display_lock()) return;
    build();
    display_unlock();
    redraw(now_ms());

    zello_set_changed_cb(mark_dirty);
    onboard_set_ui_cb(mark_dirty);
    channel_list_set_changed_cb(mark_dirty);
    if (xTaskCreate(input_task, "ui_oled", 4096, NULL, 5, NULL) != pdPASS) {
        ESP_LOGE(TAG, "no memory for the input task");
    }
}

void ui_oled_wake(void)
{
    atomic_store(&s_wake, true);
}

bool ui_saver_active(void)
{
    return !atomic_load(&s_lit);
}

bool ui_saver_key(void)
{
    return false;
}
