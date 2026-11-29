// The screensaver, and the screen button that brings it up, the way
// camillia-mt does its lock screen:
//
//   UI --(button tap, or idle)--> SAVER --(dwell)--> DARK
//    ^                              |                  |
//    +-------(button held 2 s)------+------------------+
//
// A tap puts the UI away; only a two-second hold brings it back, which is the
// one input a pocket doesn't produce. A tap on a dark screen lights the
// screensaver again. The screensaver is the logo bouncing slowly round a
// black screen, carrying one line of Zello status with it: the channel and
// how many are listening, or who is talking (moving all of it keeps the
// AMOLED from burning in).
//
// The screen button: BOOT on the T-Display-P4, Power on the Tanmatsu, Wake on
// the Wio Tracker L2. The T-Deck has none to spare, so, as on camillia-mt,
// holding the trackball click puts it away from anywhere but Home (where the
// click is talk) and wakes it; a short click stays Enter, and a typed key
// wakes it too. The Tab5 has no button it can read, so the screen is its
// button: a tap lights a dark screen, and a double tap or a 2 s hold wakes it.

#include <stdio.h>
#include <string.h>
#include "driver/gpio.h"
#include "esp_log.h"
#include "board.h"
#include "onboard.h"
#include "saver_logo.h"
#include "ui.h"
#include "ui_internal.h"
#include "zello_client.h"
#if UI_HAS_KEYBOARD
#include "input_keys.h"
#endif

static const char *TAG = "saver";

#define IDLE_MS        (2 * 60 * 1000)   // UI untouched this long: screensaver
#define DARK_MS        (10 * 60 * 1000)  // screensaver up this long: dark panel
#define HOLD_MS        2000
#define DOUBLE_TAP_MS  500               // tap to tap, for a double tap (Tab5)
#define DEBOUNCE_MS    25
#define TICK_MS        25
#define MOVE_EVERY     2                 // ticks per bounce step
#define TEXT_EVERY     20                // ticks per status refresh

#if CONFIG_ZELLO_BOARD_TANMATSU
#define LOGO  (&saver_logo_150)
#define BOX_W 460
#define STEP  2
#elif CONFIG_ZELLO_BOARD_CARDPUTER_ZERO
// The LCD's size, or the Tanmatsu's in a desktop window.
#define LOGO  UI_DESK(&saver_logo_150, &saver_logo_72)
#define BOX_W UI_DESK(460, 200)
#define STEP  UI_DESK(2, 1)
#elif CONFIG_IDF_TARGET_ESP32S3
#define LOGO  (&saver_logo_72)
#define BOX_W 200
#define STEP  1
#else
#define LOGO  (&saver_logo_220)
#define BOX_W 480
#define STEP  2
#endif

typedef enum { SAVER_OFF, SAVER_ON, SAVER_DARK } saver_state_t;
static volatile saver_state_t s_state;

static lv_obj_t *s_overlay, *s_box, *s_status;
static uint32_t s_since;  // when the screensaver last lit
static int32_t s_x, s_y, s_dx, s_dy;  // set by the first show()
static uint32_t s_ticks;
static char s_status_cache[160];

// ---- the logo -------------------------------------------------------------

static lv_obj_t *logo_create(lv_obj_t *parent)
{
    lv_obj_t *img = lv_image_create(parent);
    lv_image_set_src(img, LOGO);
    lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    return img;
}

// ---- status ----------------------------------------------------------------

static void refresh_text(bool force)
{
    zello_status_t st;
    zello_get_status(&st);

    char text[sizeof(s_status_cache)];
    lv_color_t color;
    if (st.receiving) {
        snprintf(text, sizeof(text), LV_SYMBOL_VOLUME_MAX " %s is talking", st.talker[0] ? st.talker : "Someone");
        color = UI_COLOR_STOP;
    } else {
        ui_zello_describe(&st, text, sizeof(text));
        color = ui_zello_color(&st);
    }
    if (force || strcmp(text, s_status_cache)) {
        strlcpy(s_status_cache, text, sizeof(s_status_cache));
        lv_label_set_text(s_status, text);
        lv_obj_set_style_text_color(s_status, color, 0);
    }
}

// ---- states ----------------------------------------------------------------

static void show(const char *why)
{
    if (s_state != SAVER_OFF) return;
    if (zello_ptt()) zello_set_ptt(false);

    s_overlay = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(s_overlay);
    lv_obj_set_size(s_overlay, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(s_overlay, UI_COLOR_BG, 0);
    lv_obj_set_style_bg_opa(s_overlay, LV_OPA_COVER, 0);
    // Taps land here and go no further.
    lv_obj_add_flag(s_overlay, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(s_overlay, LV_OBJ_FLAG_SCROLLABLE);

    s_box = lv_obj_create(s_overlay);
    lv_obj_remove_style_all(s_box);
    lv_obj_set_size(s_box, BOX_W, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(s_box, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_box, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(s_box, UI_GAP, 0);
    lv_obj_remove_flag(s_box, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);

    logo_create(s_box);
    s_status = ui_label(s_box, "", UI_FONT, UI_COLOR_MUTED);
    lv_obj_set_size(s_status, LV_PCT(100), lv_font_get_line_height(UI_FONT));
    lv_label_set_long_mode(s_status, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(s_status, LV_TEXT_ALIGN_CENTER, 0);
    refresh_text(true);

    lv_obj_update_layout(s_box);
    s_x = (DISPLAY_H_RES - BOX_W) / 2;
    s_y = (DISPLAY_V_RES - lv_obj_get_height(s_box)) / 2;
    lv_obj_set_pos(s_box, s_x, s_y);
    if (!s_dx) s_dx = s_dy = STEP;

    s_state = SAVER_ON;
    s_since = lv_tick_get();
    ESP_LOGI(TAG, "screensaver on (%s)", why);
}

static void wake(const char *why)
{
    if (s_state == SAVER_OFF) return;
    if (s_state == SAVER_DARK) display_backlight(true);
    lv_obj_delete(s_overlay);
    s_overlay = s_box = s_status = NULL;
    s_state = SAVER_OFF;
    lv_display_trigger_activity(NULL);
    ESP_LOGI(TAG, "screen awake (%s)", why);
}

static void go_dark(void)
{
    lv_obj_add_flag(s_box, LV_OBJ_FLAG_HIDDEN);
    display_backlight(false);
    s_state = SAVER_DARK;
    ESP_LOGI(TAG, "screen dark");
}

static void relight(void)
{
    lv_obj_remove_flag(s_box, LV_OBJ_FLAG_HIDDEN);
    refresh_text(true);
    display_backlight(true);
    s_state = SAVER_ON;
    s_since = lv_tick_get();
    ESP_LOGI(TAG, "screensaver lit again");
}

bool ui_saver_active(void)
{
    return s_state != SAVER_OFF;
}

bool ui_saver_key(void)
{
    if (s_state == SAVER_OFF) return false;
    wake("key");
    return true;
}

// ---- the screen button -----------------------------------------------------

#if CONFIG_ZELLO_BOARD_TAB5
static lv_indev_t *touch_indev(void)
{
    for (lv_indev_t *i = lv_indev_get_next(NULL); i; i = lv_indev_get_next(i)) {
        if (lv_indev_get_type(i) == LV_INDEV_TYPE_POINTER) return i;
    }
    return NULL;
}
#endif

static bool button_down(void)
{
#if CONFIG_ZELLO_BOARD_TDISPLAY_P4
    return gpio_get_level(BOARD_WAKE_BUTTON) == 0;
#elif CONFIG_ZELLO_BOARD_TANMATSU
    return input_keys_power_button();
#elif CONFIG_ZELLO_BOARD_WIO_TRACKER_L2
    bool pressed = false;
    board_wake_button(&pressed);
    return pressed;
#elif CONFIG_ZELLO_BOARD_TDECK
    return gpio_get_level(BOARD_TBALL_CLICK) == 0;
#elif CONFIG_ZELLO_BOARD_TAB5
    // No readable button: a touch on the screensaver stands in for one, so a
    // tap relights a dark screen, and a double tap or a 2 s hold wakes it.
    lv_indev_t *touch = touch_indev();
    return s_state != SAVER_OFF && touch && lv_indev_get_state(touch) == LV_INDEV_STATE_PRESSED;
#else
    return false;
#endif
}

static void button_tap(void)
{
#if CONFIG_ZELLO_BOARD_TAB5
    // The finger is already up, so nothing is left to press the UI.
    static uint32_t last_tap;
    bool second = last_tap && lv_tick_elaps(last_tap) <= DOUBLE_TAP_MS;
    last_tap = second ? 0 : lv_tick_get();
    if (second) wake("double tap");
    else if (s_state == SAVER_DARK) relight();
#elif CONFIG_ZELLO_BOARD_TDECK
    // The click: Enter, and nothing while the UI is away.
    if (s_state == SAVER_OFF) input_keys_click();
#else
    if (s_state == SAVER_OFF) show("button");
    else if (s_state == SAVER_DARK) relight();
#endif
}

static void button_hold(void)
{
    if (s_state != SAVER_OFF) {
        wake("button held");
#if CONFIG_ZELLO_BOARD_TAB5
        // The finger that woke it is still down: don't let it press the UI.
        lv_indev_wait_release(touch_indev());
#endif
        return;
    }
#if CONFIG_ZELLO_BOARD_TDECK
    // On Home the click is talk, and holding it is a long transmission.
    if (!input_keys_talk_active()) show("trackball held");
#endif
    // Otherwise already awake: the hold is spent, so letting go isn't a tap.
}

static void button_poll(void)
{
    static bool raw, stable, claimed;
    static uint32_t changed, pressed_at;

    bool now = button_down();
    if (now != raw) {
        raw = now;
        changed = lv_tick_get();
    }
    if (stable != raw && lv_tick_elaps(changed) >= DEBOUNCE_MS) {
        stable = raw;
        if (stable) {
            pressed_at = lv_tick_get();
            claimed = false;
        } else if (!claimed) {
            button_tap();
        }
    }
    if (stable && !claimed && lv_tick_elaps(pressed_at) >= HOLD_MS) {
        claimed = true;
        button_hold();
    }
}

// ---- timer -----------------------------------------------------------------

static void bounce(void)
{
    int32_t w = lv_obj_get_width(s_box), h = lv_obj_get_height(s_box);
    int32_t max_x = DISPLAY_H_RES - w, min_y = UI_SAFE_TOP, max_y = DISPLAY_V_RES - UI_SAFE_BOTTOM - h;
    if (max_x < 0) max_x = 0;
    if (max_y < min_y) max_y = min_y;
    s_x += s_dx;
    s_y += s_dy;
    if (s_x <= 0 || s_x >= max_x) s_dx = s_x <= 0 ? STEP : -STEP;
    if (s_y <= min_y || s_y >= max_y) s_dy = s_y <= min_y ? STEP : -STEP;
    s_x = LV_CLAMP(0, s_x, max_x);
    s_y = LV_CLAMP(min_y, s_y, max_y);
    lv_obj_set_pos(s_box, s_x, s_y);
}

static void tick(lv_timer_t *t)
{
    button_poll();
    s_ticks++;

    if (s_state == SAVER_OFF) {
        // Transmitting (on a button LVGL doesn't see) is using the device.
        if (zello_ptt()) lv_display_trigger_activity(NULL);
        // A desktop window leaves idling to the desktop's own screensaver.
        if (!UI_DESKTOP && onboard_complete() && lv_display_get_inactive_time(NULL) >= IDLE_MS) show("idle");
        return;
    }

    // Anything opened since (a modal, a busy spinner) stays behind it.
    lv_obj_t *top = lv_layer_top();
    if (lv_obj_get_index(s_overlay) != (int32_t)lv_obj_get_child_count(top) - 1) {
        lv_obj_move_foreground(s_overlay);
    }

    if (s_state == SAVER_DARK) return;
    if (lv_tick_elaps(s_since) >= DARK_MS) {
        go_dark();
        return;
    }
    if (s_ticks % TEXT_EVERY == 0) refresh_text(false);
    if (s_ticks % MOVE_EVERY == 0) bounce();
}

void ui_saver_init(void)
{
#if CONFIG_ZELLO_BOARD_TDISPLAY_P4
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << BOARD_WAKE_BUTTON,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    gpio_config(&io);
#endif
    lv_timer_create(tick, TICK_MS, NULL);
}
