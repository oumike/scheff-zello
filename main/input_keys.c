#include "input_keys.h"

#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "audio.h"
#include "board.h"
#include "display.h"
#include "settings.h"
#include "ui.h"
#include "zello_client.h"
#if CONFIG_ZELLO_BOARD_TANMATSU
#include "bsp/input.h"
#elif CONFIG_ZELLO_BOARD_CARDPUTER_ZERO || CONFIG_ZELLO_BOARD_CARDPUTER_ADV
#include "cp0_keys.h"
#endif

static const char *TAG = "input";

// One LVGL keypad carries the keyboard and, on the T-Deck, the trackball:
// rolling (or the Tanmatsu's arrow keys) moves focus, or a dropdown's
// selection, or a slider. The T-Deck's click is Enter except on the talk
// screen, where ptt.c owns it; ui_saver.c reads it, since held it is also
// the screen button, and hands a short click back as input_keys_click(). On
// the talk screen, typing goes to the message field. While the screensaver is
// up, a typed key wakes the screen instead.

#define KEY_QUEUE_LEN     32
#define FOCUS_REFRESH_MS  150
#define FOCUS_MAX         96
#define FOCUS_PENDING_US  (1000 * 1000)

static lv_group_t *s_group;
static lv_obj_t *s_talk_screen, *s_compose;
static volatile bool s_talk_active;
static lv_obj_t *s_pending_focus;
static int64_t s_pending_until;

static uint32_t s_queue[KEY_QUEUE_LEN];
static uint8_t s_q_head, s_q_len;

static void enqueue(uint32_t key)
{
    if (s_q_len == KEY_QUEUE_LEN) return;
    s_queue[(s_q_head + s_q_len++) % KEY_QUEUE_LEN] = key;
}

static bool focused_is(const lv_obj_class_t *cls)
{
    lv_obj_t *f = lv_group_get_focused(s_group);
    return f && lv_obj_check_type(f, cls);
}

static bool dropdown_open(void)
{
    return focused_is(&lv_dropdown_class) && lv_dropdown_is_open(lv_group_get_focused(s_group));
}

#if CONFIG_ZELLO_BOARD_TANMATSU || CONFIG_ZELLO_BOARD_CARDPUTER_ZERO || CONFIG_ZELLO_BOARD_CARDPUTER_ADV

// Left and right: the cursor in a text field, a slider's value, an open
// dropdown's selection; otherwise focus moves, as with up and down, so a form
// (and a row of buttons in it) can be walked with any arrow.
static uint32_t horizontal_key(bool right)
{
    if (focused_is(&lv_textarea_class) || focused_is(&lv_slider_class) || dropdown_open()) {
        return right ? LV_KEY_RIGHT : LV_KEY_LEFT;
    }
    return right ? LV_KEY_NEXT : LV_KEY_PREV;
}

#define VOLUME_STEP 10

// The volume keys: a step the slider on Home follows.
static esp_err_t adjust_volume(settings_t *values, void *ctx)
{
    int v = values->volume + *(int *)ctx;
    v = v < 0 ? 0 : v > 100 ? 100 : v;
    values->volume = v;
    return ESP_OK;
}

static void volume_step(int delta)
{
    if (settings_update(adjust_volume, &delta) != ESP_OK) return;
    audio_set_volume(g_settings.volume);
    audio_beep();
}

// The talk key (the Tanmatsu's F1, the Cardputers' space bar): held, or
// toggled with ptt_latch. As with the other boards' talk buttons, a press
// while the screen is dark only wakes it, and has to be let go before it can
// talk.
static void on_talk_key(bool down)
{
    static bool s_blocked;
    if (down && ui_saver_key()) {
        s_blocked = true;
        return;
    }
    if (s_blocked) {
        if (!down) s_blocked = false;
        return;
    }
    ESP_LOGI(TAG, "talk key %s", down ? "pressed" : "released");
    if (g_settings.ptt_latch) {
        if (down) zello_set_ptt(!zello_ptt());
    } else {
        zello_set_ptt(down);
    }
}

#endif

#if CONFIG_ZELLO_BOARD_TDECK

#define MOVE_DEBOUNCE_US  (45 * 1000)  // trackball bounce, as camillia-mt

enum { TB_UP, TB_DOWN, TB_LEFT, TB_RIGHT, TB_COUNT };
static const int s_tb_pins[TB_COUNT] = {BOARD_TBALL_UP, BOARD_TBALL_DOWN, BOARD_TBALL_LEFT, BOARD_TBALL_RIGHT};
static volatile uint32_t s_tb_count[TB_COUNT];

static i2c_master_dev_handle_t s_kb;

static void IRAM_ATTR tb_isr(void *arg)
{
    s_tb_count[(int)(intptr_t)arg]++;
}

// A keyboard character: 0 when none is waiting.
static uint8_t keyboard_read(void)
{
    uint8_t c = 0;
    if (s_kb && i2c_master_receive(s_kb, &c, 1, 20) != ESP_OK) c = 0;
    return c;
}

static void poll_keyboard(void)
{
    uint8_t c = keyboard_read();
    if (!c) return;
    switch (c) {
    case 0x0D: enqueue(LV_KEY_ENTER); break;
    case 0x08: enqueue(LV_KEY_BACKSPACE); break;
    case 0x1B: enqueue(LV_KEY_ESC); break;
    case ' ':
        // Space talks on the talk screen, toggling (the keyboard reports
        // presses only, so it can't be held). In a text field it types.
        if (s_talk_active && !focused_is(&lv_textarea_class)) {
            ESP_LOGI(TAG, "space: talk %s", zello_ptt() ? "off" : "on");
            zello_set_ptt(!zello_ptt());
        } else {
            enqueue(' ');
        }
        break;
    default:
        if (c >= 0x20 && c < 0x7F) enqueue(c);
        break;
    }
}

static void poll_trackball(void)
{
    static int64_t last_move_us;

    uint32_t n[TB_COUNT];
    for (int i = 0; i < TB_COUNT; i++) {
        n[i] = s_tb_count[i];
        s_tb_count[i] = 0;
    }
    int64_t now = esp_timer_get_time();
    // Rolling doesn't wake the screen: a pocket does that all day.
    if (ui_saver_active()) return;
    if (now - last_move_us >= MOVE_DEBOUNCE_US) {
        bool open = dropdown_open();
        uint32_t key = 0;
        if (n[TB_UP]) key = open ? LV_KEY_UP : LV_KEY_PREV;
        else if (n[TB_DOWN]) key = open ? LV_KEY_DOWN : LV_KEY_NEXT;
        else if (n[TB_LEFT]) key = LV_KEY_LEFT;
        else if (n[TB_RIGHT]) key = LV_KEY_RIGHT;
        if (key) {
            enqueue(key);
            last_move_us = now;
        }
    }
}

void input_keys_click(void)
{
    if (!s_talk_active) enqueue(LV_KEY_ENTER);
}

static void poll_input(void)
{
    poll_keyboard();
    poll_trackball();
}

static esp_err_t backend_init(void)
{
    // Probe first: polling a keyboard that isn't answering would fail (and
    // log) on every read.
    if (i2c_master_probe(board_main_i2c_bus(), BOARD_KB_ADDR, 50) == ESP_OK) {
        i2c_device_config_t dev = {
            .dev_addr_length = I2C_ADDR_BIT_LEN_7,
            .device_address = BOARD_KB_ADDR,
            .scl_speed_hz = 100000,
        };
        if (i2c_master_bus_add_device(board_main_i2c_bus(), &dev, &s_kb) != ESP_OK) s_kb = NULL;
        // Back to character mode: firmware that read the raw matrix (EchoLink
        // does) leaves the keyboard's own chip in raw mode until power-off.
        // Keyboard firmware too old for raw mode ignores this.
        const uint8_t key_mode = 0x04;
        if (s_kb) i2c_master_transmit(s_kb, &key_mode, 1, 50);
    }
    if (!s_kb) ESP_LOGE(TAG, "keyboard not found at 0x%02x", BOARD_KB_ADDR);

    gpio_config_t io = {
        .pin_bit_mask = (1ULL << BOARD_TBALL_UP) | (1ULL << BOARD_TBALL_DOWN) | (1ULL << BOARD_TBALL_LEFT) |
                        (1ULL << BOARD_TBALL_RIGHT),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .intr_type = GPIO_INTR_NEGEDGE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&io), TAG, "trackball");
    esp_err_t err = gpio_install_isr_service(0);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) return err;
    for (int i = 0; i < TB_COUNT; i++) gpio_isr_handler_add(s_tb_pins[i], tb_isr, (void *)(intptr_t)i);
    // The click line is set up by ptt_button_start(); it is only read here.
    return ESP_OK;
}

#elif CONFIG_ZELLO_BOARD_TANMATSU

static QueueHandle_t s_events;
static volatile bool s_power_down;

static void on_navigation(const bsp_input_event_args_navigation_t *nav)
{
    if (nav->key == BSP_INPUT_NAVIGATION_KEY_F1) {
        on_talk_key(nav->state);
        return;
    }
    if (!nav->state) return;  // act on presses only
    switch (nav->key) {
    case BSP_INPUT_NAVIGATION_KEY_RETURN: enqueue(LV_KEY_ENTER); break;
    case BSP_INPUT_NAVIGATION_KEY_ESC: enqueue(LV_KEY_ESC); break;
    case BSP_INPUT_NAVIGATION_KEY_UP: enqueue(dropdown_open() ? LV_KEY_UP : LV_KEY_PREV); break;
    case BSP_INPUT_NAVIGATION_KEY_DOWN: enqueue(dropdown_open() ? LV_KEY_DOWN : LV_KEY_NEXT); break;
    case BSP_INPUT_NAVIGATION_KEY_LEFT: enqueue(horizontal_key(false)); break;
    case BSP_INPUT_NAVIGATION_KEY_RIGHT: enqueue(horizontal_key(true)); break;
    case BSP_INPUT_NAVIGATION_KEY_HOME: enqueue(LV_KEY_HOME); break;
    case BSP_INPUT_NAVIGATION_KEY_END: enqueue(LV_KEY_END); break;
    case BSP_INPUT_NAVIGATION_KEY_TAB:
        // Tab also arrives as a '\t' character, which isn't passed on.
        enqueue(nav->modifiers & BSP_INPUT_MODIFIER_SHIFT ? LV_KEY_PREV : LV_KEY_NEXT);
        break;
    case BSP_INPUT_NAVIGATION_KEY_F2:
        // To the message field, when the talk screen is in front.
        if (s_compose && lv_screen_active() == s_talk_screen) input_keys_focus(s_compose);
        break;
    case BSP_INPUT_NAVIGATION_KEY_F6:
    case BSP_INPUT_NAVIGATION_KEY_VOLUME_UP: volume_step(VOLUME_STEP); break;
    case BSP_INPUT_NAVIGATION_KEY_F5:
    case BSP_INPUT_NAVIGATION_KEY_VOLUME_DOWN: volume_step(-VOLUME_STEP); break;
    // Backspace and the space bar also arrive as characters, handled there.
    default: break;
    }
}

static void poll_input(void)
{
    if (!s_events) return;
    bsp_input_event_t ev;
    while (s_q_len < KEY_QUEUE_LEN && xQueueReceive(s_events, &ev, 0) == pdTRUE) {
        switch (ev.type) {
        case INPUT_EVENT_TYPE_KEYBOARD: {
            char c = ev.args_keyboard.ascii;
            if (ev.args_keyboard.modifiers & (BSP_INPUT_MODIFIER_CTRL | BSP_INPUT_MODIFIER_ALT)) break;
            if (c == '\b') enqueue(LV_KEY_BACKSPACE);
            else if ((unsigned char)c >= 0x20 && (unsigned char)c < 0x7F) enqueue((uint32_t)c);
            break;
        }
        case INPUT_EVENT_TYPE_NAVIGATION: on_navigation(&ev.args_navigation); break;
        case INPUT_EVENT_TYPE_ACTION:
            // The coprocessor moves the sound between the speaker and the
            // headphone jack by itself; this is just for the log.
            if (ev.args_action.type == BSP_INPUT_ACTION_TYPE_AUDIO_JACK) {
                ESP_LOGI(TAG, "headphones %s", ev.args_action.state ? "plugged in" : "unplugged");
            } else if (ev.args_action.type == BSP_INPUT_ACTION_TYPE_POWER_BUTTON) {
                s_power_down = ev.args_action.state;
            }
            break;
        default: break;
        }
    }
}

static esp_err_t backend_init(void)
{
    ESP_RETURN_ON_ERROR(bsp_input_get_queue(&s_events), TAG, "input queue");
    bool jack = false;
    if (bsp_input_read_action(BSP_INPUT_ACTION_TYPE_AUDIO_JACK, &jack) == ESP_OK) {
        ESP_LOGI(TAG, "audio out: %s", jack ? "headphones" : "speaker");
    }
    return ESP_OK;
}

bool input_keys_power_button(void)
{
    return s_power_down;
}

#elif CONFIG_ZELLO_BOARD_CARDPUTER_ZERO || CONFIG_ZELLO_BOARD_CARDPUTER_ADV

// The keyboard arrives from the HAL already through its keymap (shift, sym
// and fn layers, key repeat): characters, navigation keys, and the space bar
// as a press and a release so it can be held to talk. The Cardputer-Adv's
// adv_keys.c gives the same events from its TCA8418.
static bool s_space_talks;  // the space press now held down started talking

#if CONFIG_ZELLO_BOARD_CARDPUTER_ADV
// The Cardputer-Adv's arrows are printed on ; . , / and need fn; with no
// text field focused there is nothing to type, so they work without it.
// The - and = (+) keys change the volume the same way.
static uint32_t adv_arrow(uint32_t key)
{
    if (focused_is(&lv_textarea_class)) return key;
    switch (key) {
    case ';': return CP0_K_UP;
    case '.': return CP0_K_DOWN;
    case ',': return CP0_K_LEFT;
    case '/': return CP0_K_RIGHT;
    case '-':
    case '_': return CP0_K_VOL_DOWN;
    case '=':
    case '+': return CP0_K_VOL_UP;
    default: return key;
    }
}
#endif

static void on_key(const cp0_key_event_t *ev_in)
{
    cp0_key_event_t adj = *ev_in;
#if CONFIG_ZELLO_BOARD_CARDPUTER_ADV
    adj.key = adv_arrow(adj.key);
#endif
    const cp0_key_event_t *ev = &adj;
    if (ev->key == CP0_K_SPACE) {
        // Space talks on the talk screen, unless a text field has focus; then
        // (and everywhere else) it types.
        if (ev->down && s_talk_active && !focused_is(&lv_textarea_class)) {
            s_space_talks = true;
            on_talk_key(true);
        } else if (!ev->down && s_space_talks) {
            s_space_talks = false;
            on_talk_key(false);
        } else if (ev->down) {
            enqueue(' ');
        }
        return;
    }
    if (!ev->down) return;  // everything else acts on presses
    switch (ev->key) {
    case CP0_K_ENTER: enqueue(LV_KEY_ENTER); break;
    case CP0_K_ESC: enqueue(LV_KEY_ESC); break;
    case CP0_K_UP: enqueue(dropdown_open() ? LV_KEY_UP : LV_KEY_PREV); break;
    case CP0_K_DOWN: enqueue(dropdown_open() ? LV_KEY_DOWN : LV_KEY_NEXT); break;
    case CP0_K_LEFT: enqueue(horizontal_key(false)); break;
    case CP0_K_RIGHT: enqueue(horizontal_key(true)); break;
    case CP0_K_TAB: enqueue(LV_KEY_NEXT); break;
    case CP0_K_BACKTAB: enqueue(LV_KEY_PREV); break;
    case CP0_K_BACKSPACE: enqueue(LV_KEY_BACKSPACE); break;
    case CP0_K_DELETE: enqueue(LV_KEY_DEL); break;
    case CP0_K_HOME: enqueue(LV_KEY_HOME); break;
    case CP0_K_END: enqueue(LV_KEY_END); break;
    case CP0_K_VOL_UP: volume_step(VOLUME_STEP); break;
    case CP0_K_VOL_DOWN: volume_step(-VOLUME_STEP); break;
    default:
        if (ev->key >= 0x20 && ev->key < 0x7F) enqueue(ev->key);
        break;
    }
}

// Holding Esc quits (the launcher ends the app at the same moment): a ring
// on the system layer fills as it's held, around the seconds left. It waits a
// moment first, so a tap to go back doesn't flash it.
#define QUIT_HINT_MS 300
static lv_obj_t *s_quit_panel, *s_quit_arc, *s_quit_count;

static void quit_hold_show(uint32_t held_ms)
{
    if (held_ms < QUIT_HINT_MS) {
        if (s_quit_panel) lv_obj_delete(s_quit_panel);
        s_quit_panel = NULL;
        return;
    }
    if (!s_quit_panel) {
        lv_obj_t *p = lv_obj_create(lv_layer_sys());
        lv_obj_remove_style_all(p);
        lv_obj_set_size(p, 128, 128);
        lv_obj_center(p);
        lv_obj_set_style_bg_color(p, lv_color_hex(0x000000), 0);
        lv_obj_set_style_bg_opa(p, LV_OPA_80, 0);
        lv_obj_set_style_radius(p, LV_RADIUS_CIRCLE, 0);
        lv_obj_remove_flag(p, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);

        lv_obj_t *arc = lv_arc_create(p);
        lv_obj_set_size(arc, 112, 112);
        lv_obj_center(arc);
        lv_arc_set_rotation(arc, 270);
        lv_arc_set_bg_angles(arc, 0, 360);
        lv_arc_set_range(arc, 0, CP0_KEYS_QUIT_HOLD_MS);
        lv_obj_remove_style(arc, NULL, LV_PART_KNOB);
        lv_obj_remove_flag(arc, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_arc_width(arc, 10, LV_PART_MAIN);
        lv_obj_set_style_arc_width(arc, 10, LV_PART_INDICATOR);
        lv_obj_set_style_arc_color(arc, lv_color_hex(0x3a3a3a), LV_PART_MAIN);
        lv_obj_set_style_arc_color(arc, lv_color_hex(0xd23c3c), LV_PART_INDICATOR);

        lv_obj_t *count = lv_label_create(p);
        lv_obj_set_style_text_font(count, &lv_font_montserrat_28, 0);
        lv_obj_set_style_text_color(count, lv_color_hex(0xffffff), 0);
        lv_obj_align(count, LV_ALIGN_CENTER, 0, -8);

        lv_obj_t *what = lv_label_create(p);
        lv_label_set_text(what, "Quit");
        lv_obj_set_style_text_font(what, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(what, lv_color_hex(0xbbbbbb), 0);
        lv_obj_align(what, LV_ALIGN_CENTER, 0, 18);

        s_quit_panel = p;
        s_quit_arc = arc;
        s_quit_count = count;
    }
    if (held_ms > CP0_KEYS_QUIT_HOLD_MS) held_ms = CP0_KEYS_QUIT_HOLD_MS;
    unsigned tenths = (CP0_KEYS_QUIT_HOLD_MS - held_ms + 99) / 100;
    lv_arc_set_value(s_quit_arc, (int32_t)held_ms);
    lv_label_set_text_fmt(s_quit_count, "%u.%u", tenths / 10, tenths % 10);
}

static void poll_input(void)
{
    cp0_key_event_t ev;
    while (s_q_len < KEY_QUEUE_LEN && cp0_keys_next(&ev)) on_key(&ev);
    quit_hold_show(cp0_keys_esc_held_ms());
}

static esp_err_t backend_init(void)
{
    return cp0_keys_start();
}

void input_keys_click(void) {}

bool input_keys_power_button(void)
{
    return false;
}

#endif

// On the talk screen, a character typed with no text field focused starts a
// message: it moves focus to the message field first. Runs inside LVGL's
// input read, so the lock is already held.
static void route_to_compose(uint32_t key)
{
    if (!s_talk_active || !s_compose || key < 0x20 || key >= 0x7F) return;
    if (focused_is(&lv_textarea_class)) return;
    if (lv_group_get_focused(s_group) == s_compose) return;
    lv_group_focus_obj(s_compose);
}

// Each queued key goes to LVGL as a press, then a release on the next read.
// Esc, unless it's closing an open dropdown, is also LV_EVENT_CANCEL to the
// screen or full-screen form in front, so one can go back on it.
static lv_obj_t *focus_root(void);

static void send_escape(void)
{
    if (dropdown_open()) return;
    lv_obj_send_event(focus_root(), LV_EVENT_CANCEL, NULL);
}

// DEBUG: abort (core dump) when the LVGL loop stalls, to see where it hangs.
static volatile uint32_t s_ui_beat;
static void ui_stall_task(void *arg)
{
    uint32_t last = s_ui_beat;
    int stalled = 0;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        if (s_ui_beat != last) {
            last = s_ui_beat;
            stalled = 0;
        } else if (++stalled == 8) {
            ESP_LOGE(TAG, "UI stalled for 8 s: aborting for a core dump");
            abort();
        }
    }
}

static void keypad_read(lv_indev_t *indev, lv_indev_data_t *data)
{
    static uint32_t last_key;
    static bool release_pending;

    s_ui_beat++;

    if (release_pending) {
        release_pending = false;
        data->key = last_key;
        data->state = LV_INDEV_STATE_RELEASED;
        data->continue_reading = s_q_len > 0;
        return;
    }
    poll_input();
    if (s_q_len && ui_saver_active()) {
        s_q_len = 0;
        ui_saver_key();
    }
    if (s_q_len) {
        last_key = s_queue[s_q_head];
        route_to_compose(last_key);
        if (last_key == LV_KEY_ESC) send_escape();
        s_q_head = (s_q_head + 1) % KEY_QUEUE_LEN;
        s_q_len--;
        release_pending = true;
        data->key = last_key;
        data->state = LV_INDEV_STATE_PRESSED;
        data->continue_reading = true;
    } else {
        data->key = last_key;
        data->state = LV_INDEV_STATE_RELEASED;
    }
}

// ---- focus group ------------------------------------------------------------

// What the user is looking at: a full-screen form or modal on the top layer
// (the newest one), otherwise the loaded screen. The status bar lives on the
// top layer too, but it is small, so it is never picked.
static lv_obj_t *focus_root(void)
{
    lv_obj_t *top = lv_layer_top();
    for (int32_t i = (int32_t)lv_obj_get_child_count(top) - 1; i >= 0; i--) {
        lv_obj_t *c = lv_obj_get_child(top, i);
        if (lv_obj_has_flag(c, LV_OBJ_FLAG_HIDDEN)) continue;
        if (lv_obj_get_width(c) >= DISPLAY_H_RES && lv_obj_get_height(c) >= DISPLAY_V_RES) return c;
    }
    return lv_screen_active();
}

static bool focusable(lv_obj_t *o)
{
    static const lv_obj_class_t *const classes[] = {
        &lv_button_class, &lv_textarea_class, &lv_slider_class,
        &lv_dropdown_class, &lv_switch_class, &lv_checkbox_class,
    };
    for (size_t i = 0; i < sizeof(classes) / sizeof(classes[0]); i++) {
        if (lv_obj_check_type(o, classes[i])) return true;
    }
    return false;
}

// Visible focusable objects under `o` in tree order. Hidden subtrees (the
// never-shown on-screen keyboard, fields for the other network type) are skipped.
static void collect(lv_obj_t *o, lv_obj_t **out, size_t *n)
{
    if (lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN) || *n >= FOCUS_MAX) return;
    if (focusable(o)) out[(*n)++] = o;
    uint32_t count = lv_obj_get_child_count(o);
    for (uint32_t i = 0; i < count; i++) collect(lv_obj_get_child(o, i), out, n);
}

// A field input_keys_focus() asked for, once it has joined the group. The
// pointer is only compared against live objects, and dropped after a second
// so a later object at the same address isn't focused by mistake.
static void apply_pending_focus(lv_obj_t *const *now, size_t n)
{
    if (!s_pending_focus) return;
    if (esp_timer_get_time() > s_pending_until) {
        s_pending_focus = NULL;
        return;
    }
    for (size_t i = 0; i < n; i++) {
        if (now[i] == s_pending_focus) {
            lv_group_focus_obj(now[i]);
            s_pending_focus = NULL;
            return;
        }
    }
}

static void focus_refresh(lv_timer_t *t)
{
    static lv_obj_t *s_last[FOCUS_MAX];
    static size_t s_last_n;

    lv_obj_t *root = focus_root();
    s_talk_active = root == s_talk_screen && s_talk_screen;

    lv_obj_t *now[FOCUS_MAX];
    size_t n = 0;
    collect(root, now, &n);
    if (n == s_last_n && !memcmp(now, s_last, n * sizeof(now[0]))) {
        apply_pending_focus(now, n);
        return;
    }

    // The set changed (another screen, an overlay, a list refilled): rebuild,
    // keeping focus where it was if that object is still here.
    lv_obj_t *focused = lv_group_get_focused(s_group);
    lv_group_remove_all_objs(s_group);
    bool kept = false;
    for (size_t i = 0; i < n; i++) {
        lv_group_add_obj(s_group, now[i]);
        if (now[i] == focused) kept = true;
    }
    if (kept) lv_group_focus_obj(focused);
    memcpy(s_last, now, n * sizeof(now[0]));
    s_last_n = n;
    apply_pending_focus(now, n);
}

void input_keys_focus(lv_obj_t *obj)
{
    s_pending_focus = obj;
    s_pending_until = esp_timer_get_time() + FOCUS_PENDING_US;
    if (lv_obj_get_group(obj) == s_group) {
        lv_group_focus_obj(obj);
        s_pending_focus = NULL;
    }
}

void input_keys_set_talk_screen(lv_obj_t *scr, lv_obj_t *compose)
{
    s_talk_screen = scr;
    s_compose = compose;
}

bool input_keys_talk_active(void)
{
    return s_talk_active;
}

// Focus on the last control scrolls its container to the end, so text below
// it (the web address and access code on the setup screens) can be read
// without a touch screen.
static void focus_changed(lv_group_t *g)
{
    lv_obj_t *f = lv_group_get_focused(g);
    uint32_t n = lv_group_get_obj_count(g);
    if (!f || !n || lv_group_get_obj_by_index(g, n - 1) != f) return;
    for (lv_obj_t *p = lv_obj_get_parent(f); p; p = lv_obj_get_parent(p)) {
        int32_t below = lv_obj_get_scroll_bottom(p);
        if (below > 0) {
            lv_obj_scroll_by_bounded(p, 0, -below, LV_ANIM_ON);
            return;
        }
    }
}

esp_err_t input_keys_init(void)
{
    ESP_RETURN_ON_ERROR(backend_init(), TAG, "keyboard");

    ESP_RETURN_ON_FALSE(display_lock(), ESP_FAIL, TAG, "lvgl lock");
    s_group = lv_group_create();
    lv_group_set_wrap(s_group, true);
    lv_group_set_focus_cb(s_group, focus_changed);
    lv_indev_t *kp = lv_indev_create();
    lv_indev_set_type(kp, LV_INDEV_TYPE_KEYPAD);
    lv_indev_set_read_cb(kp, keypad_read);
    lv_indev_set_group(kp, s_group);
    lv_timer_create(focus_refresh, FOCUS_REFRESH_MS, NULL);
    display_unlock();
    xTaskCreate(ui_stall_task, "ui_stall", 3072, NULL, 5, NULL);

    ESP_LOGI(TAG, "keyboard ready");
    return ESP_OK;
}
