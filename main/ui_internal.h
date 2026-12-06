#pragma once

// Shared pieces of the touch UI. Everything here must be called with the LVGL
// lock held: from LVGL callbacks (which already hold it), or between
// display_lock()/display_unlock().

#include <stdbool.h>
#include "sdkconfig.h"
#include "lvgl.h"
#include "channel_list.h"
#include "display.h"
#include "net_wifi.h"
#include "zello_client.h"

#if CONFIG_ZELLO_BOARD_CARDPUTER_ZERO

// CardputerZero: a 320x170 LCD (316x168 inside the bezel) above a keyboard.
// The T-Deck's landscape layout and fonts, tightened for 70 fewer rows.
// In a desktop window (the same binary, or the simulator) the screen is the
// window, at any size: the Tanmatsu's sizes instead, chosen at start-up.
#define UI_DESKTOP display_windowed()
#define UI_DESK(desktop, lcd) (UI_DESKTOP ? (desktop) : (lcd))
#define UI_PAD    UI_DESK(8, 3)
#define UI_GAP    UI_DESK(8, 2)
#define UI_BTN_H  UI_DESK(44, 22)
#define UI_FIELD_H UI_DESK(40, 22)
#define UI_RADIUS UI_DESK(8, 4)
#define UI_SAFE_TOP    0
#define UI_SAFE_BOTTOM 0

#define UI_FONT_SMALL UI_DESK(&lv_font_montserrat_16, &lv_font_montserrat_12)
#define UI_FONT       UI_DESK(&lv_font_montserrat_20, &lv_font_montserrat_14)
#define UI_FONT_TITLE UI_DESK(&lv_font_montserrat_28, &lv_font_montserrat_16)
#define UI_STATUS_BAR_W     UI_DESK(32, 100)  // a window shows only the Zello link
#define UI_STATUS_BAR_H     UI_DESK(32, 16)
#define UI_SPINNER_SIZE     UI_DESK(48, 24)
#define UI_ICON_BUTTON_SIZE UI_DESK(40, 20)
#define UI_EDIT_BUTTON_H    UI_DESK(36, 18)
#define UI_CLEAR_BUTTON_W   UI_DESK(40, 22)
#define UI_TALK_BUTTON_H    UI_DESK(70, 26)
#define UI_SLIDER_H         UI_DESK(16, 6)
#define UI_VOLUME_VALUE_W   UI_DESK(52, 34)
#define UI_VOLUME_PAD       UI_DESK(2 * UI_PAD, 2)
#define UI_METER_H          UI_DESK(12, 4)
#define UI_ZELLO_ICON_DIV   UI_DESK(1, 2)

#define UI_LANDSCAPE    1
#define UI_HAS_KEYBOARD 1
// The OS joins Wi-Fi networks; the app only uses the connection.
#define UI_OS_WIFI      1
// The LCD is too short for the activity log and message line beside the talk
// controls: they get a Chat screen of their own, opened from Home's header.
// A desktop window has the room to keep them on Home.
#define UI_CHAT_SCREEN_BUILT 1
#define UI_CHAT_SCREEN  (!UI_DESKTOP)

#elif CONFIG_ZELLO_BOARD_CARDPUTER_ADV

// Cardputer-Adv: a 240x135 LCD above the CardputerZero's keyboard. The
// CardputerZero's LCD layout, tightened again; text stays 12/14 px, as below
// that Montserrat reads as blocky.
#define UI_PAD    2
#define UI_GAP    2
#define UI_BTN_H  20
#define UI_FIELD_H 20
#define UI_RADIUS 3
#define UI_SAFE_TOP    0
#define UI_SAFE_BOTTOM 0

#define UI_FONT_SMALL (&lv_font_montserrat_12)
#define UI_FONT       (&lv_font_montserrat_12)
#define UI_FONT_TITLE (&lv_font_montserrat_14)
#define UI_STATUS_BAR_W     96
#define UI_STATUS_BAR_H     14
#define UI_SPINNER_SIZE     20
#define UI_ICON_BUTTON_SIZE 18
#define UI_EDIT_BUTTON_H    16
#define UI_CLEAR_BUTTON_W   20
#define UI_TALK_BUTTON_H    24
#define UI_SLIDER_H         6
#define UI_VOLUME_VALUE_W   30
#define UI_VOLUME_PAD       2
#define UI_METER_H          4
#define UI_ZELLO_ICON_DIV   2

#define UI_LANDSCAPE    1
#define UI_HAS_KEYBOARD 1
// Too short for the activity log and message line beside the talk controls:
// they get a Chat screen of their own, as on the CardputerZero's LCD.
#define UI_CHAT_SCREEN  1
// Home has no room for "In <channel> - N listening": the header names the
// channel, so the status line shows only while not signed in.
#define UI_HOME_STATUS_ONLINE 0

#elif CONFIG_ZELLO_BOARD_TANMATSU

// Tanmatsu: an 800x480 LCD (turned to landscape) above a full keyboard, so
// the home screen is the T-Deck's landscape layout at about two and a half
// times the size, and the on-screen keyboard never shows.
#define UI_PAD    8
#define UI_GAP    8
#define UI_BTN_H  44
#define UI_FIELD_H 40
#define UI_RADIUS 8
#define UI_SAFE_TOP    0
#define UI_SAFE_BOTTOM 0

#define UI_FONT_SMALL (&lv_font_montserrat_16)
#define UI_FONT       (&lv_font_montserrat_20)
#define UI_FONT_TITLE (&lv_font_montserrat_28)
#define UI_STATUS_BAR_W     190
#define UI_STATUS_BAR_H     32
#define UI_SPINNER_SIZE     48
#define UI_ICON_BUTTON_SIZE 40
#define UI_EDIT_BUTTON_H    36
#define UI_CLEAR_BUTTON_W   40
#define UI_TALK_BUTTON_H    70
#define UI_SLIDER_H         16
#define UI_VOLUME_VALUE_W   52
#define UI_VOLUME_PAD       (2 * UI_PAD)
#define UI_METER_H          12
#define UI_ZELLO_ICON_DIV   1

#define UI_LANDSCAPE    1
#define UI_HAS_KEYBOARD 1

#elif CONFIG_IDF_TARGET_ESP32S3

// T-Deck and Wio Tracker L2: a 320x240 LCD with square corners, and the
// home screen laid out for landscape. Text is 12/14/16 px, about what
// camillia-mt and wadamesh use on the same screens: 8 and 10 px Montserrat
// are too few pixels to anti-alias and read as blocky.
#define UI_PAD    4
#define UI_GAP    3
#define UI_BTN_H  26
#define UI_FIELD_H 24
#define UI_RADIUS 5
#define UI_SAFE_TOP    0
#define UI_SAFE_BOTTOM 0

#define UI_FONT_SMALL (&lv_font_montserrat_12)
#define UI_FONT       (&lv_font_montserrat_14)
#define UI_FONT_TITLE (&lv_font_montserrat_16)
#define UI_STATUS_BAR_W     108
#define UI_STATUS_BAR_H     18
#define UI_SPINNER_SIZE     28
#define UI_ICON_BUTTON_SIZE 22
#define UI_EDIT_BUTTON_H    20
#define UI_CLEAR_BUTTON_W   24
#define UI_TALK_BUTTON_H    30
#define UI_SLIDER_H         8
#define UI_VOLUME_VALUE_W   34
#define UI_VOLUME_PAD       3  // above and below the volume row on Home
#define UI_METER_H          5  // any thinner and it reads as a hairline
// The Zello link icon is drawn in pixels: this divides its size.
#define UI_ZELLO_ICON_DIV   2

// The home screen as rows across a wide screen.
#define UI_LANDSCAPE    1
#if CONFIG_ZELLO_BOARD_WIO_TRACKER_L2
// Home: the volume as a slider up the right-hand side of the activity panel,
// which gets the height a volume row would take, under a smaller channel name.
#define UI_VOLUME_VERTICAL 1
#define UI_HOME_HEADER_FONT UI_FONT_SMALL
#endif
// The T-Deck types text on its keyboard, so the on-screen one is never shown;
// the Wio Tracker L2 is touch only.
#if CONFIG_ZELLO_BOARD_TDECK
#define UI_HAS_KEYBOARD 1
#else
#define UI_HAS_KEYBOARD 0
#endif

#else

#define UI_PAD    16
#define UI_GAP    14
#define UI_BTN_H  96
#define UI_FIELD_H 72
#define UI_RADIUS 14
#if CONFIG_ZELLO_BOARD_TAB5
// The Tab5's 720x1280 LCD has square corners: only a small margin.
#define UI_SAFE_TOP    16
#define UI_SAFE_BOTTOM 16
#else
// The AMOLED's corners are curved: keep content this far from the top and
// bottom edges. Every screen and full-screen form gets it from
// ui_layout_create(); anything placed outside that layout must add it itself.
#define UI_SAFE_TOP    72
#define UI_SAFE_BOTTOM 32
#endif

#define UI_FONT_SMALL (&lv_font_montserrat_20)
#define UI_FONT       (&lv_font_montserrat_28)
#define UI_FONT_TITLE (&lv_font_montserrat_36)
#define UI_STATUS_BAR_W     240
#define UI_STATUS_BAR_H     48
#define UI_SPINNER_SIZE     96
#define UI_ICON_BUTTON_SIZE 80
#define UI_EDIT_BUTTON_H    56
#define UI_CLEAR_BUTTON_W   80
#define UI_TALK_BUTTON_H    260
#define UI_SLIDER_H         28
#define UI_VOLUME_VALUE_W   72
#define UI_METER_H          18

#define UI_ZELLO_ICON_DIV   1

#define UI_LANDSCAPE    0
#define UI_HAS_KEYBOARD 0

#endif

#ifndef UI_OS_WIFI
#define UI_OS_WIFI 0
#endif
#ifndef UI_VOLUME_VERTICAL
#define UI_VOLUME_VERTICAL 0
#endif
#ifndef UI_CHAT_SCREEN
#define UI_CHAT_SCREEN 0
#endif
// Whether the Chat screen's code is compiled in; UI_CHAT_SCREEN says whether
// it is used, which on the CardputerZero is decided at run time.
#ifndef UI_CHAT_SCREEN_BUILT
#define UI_CHAT_SCREEN_BUILT UI_CHAT_SCREEN
#endif
// A desktop window: the CardputerZero app's or the simulator's.
#ifndef UI_DESKTOP
#define UI_DESKTOP 0
#endif
#ifndef UI_HOME_STATUS_ONLINE
#define UI_HOME_STATUS_ONLINE 1
#endif
#ifndef UI_HOME_HEADER_FONT
#define UI_HOME_HEADER_FONT UI_FONT
#endif

// Zello's own palette, dark: the accent is Zello yellow, and the talk button
// stays green/red so the "safe to talk" signal reads the same as on a radio.
#define UI_COLOR_BG      lv_color_hex(0x000000)
#define UI_COLOR_PANEL   lv_color_hex(0x1a1d23)
#define UI_COLOR_MUTED   lv_color_hex(0x9aa3ad)
#define UI_COLOR_ACCENT  lv_color_hex(0xf5c518)
#define UI_COLOR_LINK    lv_color_hex(0x2f7df6)
#define UI_COLOR_GO      lv_color_hex(0x1f9d55)
#define UI_COLOR_GO_LIT  lv_color_hex(0x35d07f)
#define UI_COLOR_STOP    lv_color_hex(0xd23c3c)
#define UI_COLOR_WARN    lv_color_hex(0xe0a526)

// The one-line Zello status Home shows ("In <channel> - N listening",
// "Connecting...", the last error), and the colour it is drawn in.
void ui_zello_describe(const zello_status_t *st, char *out, size_t size);
lv_color_t ui_zello_color(const zello_status_t *st);

// SD card backup, with the result in a modal. A restore asks first, and calls
// `done` (may be NULL) once its result is dismissed, if it worked.
void ui_backup_save(void);
void ui_backup_restore(void (*done)(void));

// The screensaver over everything (ui_saver.c). Started by ui_start().
void ui_saver_init(void);

// ---- screens ----
void ui_wifi_show(void);
void ui_wifi_destroy(void);
// The scan list as its own screen: picking a network (or Back) returns to
// `back_to`, and `picked` hears which one.
void ui_wifi_scan(lv_obj_t *back_to, void (*picked)(const net_wifi_ap_t *ap));
void ui_wifi_scan_destroy(void);
// Clears `pass` and, for a secured network, focuses it for typing.
void ui_wifi_prompt_password(lv_obj_t *pass, bool secure);
// Joins in the background behind a busy modal. Success saves the network and
// restarts; failure says why, and with `keep_old` rejoins the saved network.
void ui_wifi_join(const char *ssid, const char *pass, bool keep_old);
// Account form during onboarding; after it, Settings: Wi-Fi and the account
// on one screen behind one Save.
void ui_account_onboard(void);
void ui_account_edit(void);
void ui_account_destroy(void);
// Channel picker: full screen during onboarding, an overlay afterwards.
void ui_channels_onboard(void);
void ui_channels_show(void);
void ui_channels_destroy(void);
void ui_home_show(void);
// Redraws the username header after the account changed.
void ui_home_refresh_account(void);
// Fills `label` with how to reach the web config right now (setup hotspot
// and/or the device's IP); empty when neither is up.
void ui_web_hint_update(lv_obj_t *label);
// A web-config hint label under `parent` that keeps itself current as the
// hotspot comes and goes and the station gets an address.
lv_obj_t *ui_web_hint(lv_obj_t *parent);
// Release notes for this build, full screen over whatever is showing.
void ui_release_notes_show(void);

// ---- building blocks ----

// A screen laid out as a scrolling content column above an on-screen keyboard
// that appears while a text field has focus. Returns the content column.
lv_obj_t *ui_screen_create(lv_obj_t **out_screen, lv_obj_t **out_keyboard);
// The same layout as a full-size child of `parent` (e.g. lv_layer_top() for a
// full-screen form). Delete *out_root to close it.
lv_obj_t *ui_layout_create(lv_obj_t *parent, lv_obj_t **out_root, lv_obj_t **out_keyboard);
lv_obj_t *ui_title(lv_obj_t *parent, const char *text);
lv_obj_t *ui_label(lv_obj_t *parent, const char *text, const lv_font_t *font, lv_color_t color);
lv_obj_t *ui_button(lv_obj_t *parent, const char *text, lv_color_t color, lv_event_cb_t cb, void *user);
// Labelled one-line text field; shows `kb` while focused.
lv_obj_t *ui_field(lv_obj_t *parent, const char *label, const char *placeholder, lv_obj_t *kb);
// Sizes a one-line text field to `h` and centres its text and cursor in it.
// Call after setting the field's font.
void ui_field_fit(lv_obj_t *ta, int32_t h);
void ui_field_attach_keyboard(lv_obj_t *ta, lv_obj_t *kb);
// A flexible transparent filler that pushes what follows to the bottom.
lv_obj_t *ui_spacer(lv_obj_t *parent);

// ---- temporary status modal (one at a time, on the top layer) ----
void ui_modal_busy(const char *text);
// Replaces the modal with `text`. With `ok`, adds an OK button that closes it
// and calls `on_close`; without, the caller closes it (ui_modal_close_after).
void ui_modal_message(const char *text, lv_color_t color, bool ok, void (*on_close)(void));
void ui_modal_close(void);
// A choice: `title`, one stacked button per item, then Cancel. Tapping an item
// closes the modal and calls `cb` with its index; Cancel just closes it.
void ui_modal_menu(const char *title, const char *const *items, const lv_color_t *colors, int count,
                   void (*cb)(int index));
// Closes the modal after `ms`, then calls `then` (may be NULL).
void ui_modal_close_after(uint32_t ms, void (*then)(void));

// Runs `fn(arg)` on a short-lived worker task, for blocking work (scan, join,
// connect) that must not stall LVGL. `fn` takes display_lock() itself before
// touching the UI.
void ui_run_async(const char *name, void (*fn)(void *), void *arg);
