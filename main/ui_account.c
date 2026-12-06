// Zello account: the network (consumer or Zello Work), username, password and
// the developer token the consumer network needs. Part of onboarding after
// Wi-Fi. Afterwards the same form is the lower half of Settings, under the
// Wi-Fi network, with one Save for both, and the microphone gain below.

#include <stdio.h>
#include <string.h>
#include "audio.h"
#include "net_wifi.h"
#include "onboard.h"
#include "ota.h"
#include "sdcard.h"
#include "settings.h"
#include "ui_internal.h"

static lv_obj_t *s_root, *s_network, *s_user, *s_pass, *s_token, *s_work;
static lv_obj_t *s_token_label, *s_work_label;
static lv_obj_t *s_wifi_ssid, *s_wifi_pass;  // Settings only
static bool s_onboarding;

static void lower_focused(lv_event_t *e)
{
    lv_keyboard_set_mode(lv_event_get_user_data(e), LV_KEYBOARD_MODE_TEXT_LOWER);
}

// The consumer network needs the token; Zello Work needs the network name.
// Only ever show the one that applies, so neither looks optional.
static void show_relevant_fields(void)
{
    bool work = lv_dropdown_get_selected(s_network) == ZELLO_NET_WORK;
    lv_obj_t *const token_row[] = {s_token_label, s_token};
    lv_obj_t *const work_row[] = {s_work_label, s_work};
    for (int i = 0; i < 2; i++) {
        if (work) {
            lv_obj_add_flag(token_row[i], LV_OBJ_FLAG_HIDDEN);
            lv_obj_remove_flag(work_row[i], LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_remove_flag(token_row[i], LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(work_row[i], LV_OBJ_FLAG_HIDDEN);
        }
    }
}

static void network_changed(lv_event_t *e)
{
    show_relevant_fields();
}

// ui_field() makes its own caption label, which the caller can't reach. These
// two fields have to be hidden caption and all, so build them by hand.
static lv_obj_t *labelled_field(lv_obj_t *col, const char *caption, const char *placeholder, lv_obj_t *kb,
                                lv_obj_t **out_label)
{
    *out_label = ui_label(col, caption, UI_FONT_SMALL, UI_COLOR_MUTED);
    lv_obj_t *ta = lv_textarea_create(col);
    lv_textarea_set_one_line(ta, true);
    lv_textarea_set_placeholder_text(ta, placeholder);
    lv_obj_set_width(ta, LV_PCT(100));
    lv_obj_set_style_text_font(ta, UI_FONT, 0);
    lv_obj_set_style_radius(ta, UI_RADIUS, 0);
    ui_field_fit(ta, UI_FIELD_H);
    ui_field_attach_keyboard(ta, kb);
    lv_obj_add_event_cb(ta, lower_focused, LV_EVENT_FOCUSED, kb);
    return ta;
}

static void build_fields(lv_obj_t *col, lv_obj_t *kb)
{
    ui_label(col, "Network", UI_FONT_SMALL, UI_COLOR_MUTED);
    s_network = lv_dropdown_create(col);
    lv_dropdown_set_options(s_network, "Zello (zello.io)\nZello Work");
    lv_dropdown_set_selected(s_network, g_settings.network == ZELLO_NET_WORK ? 1 : 0);
    lv_obj_set_width(s_network, LV_PCT(100));
    lv_obj_set_style_text_font(s_network, UI_FONT, 0);
    lv_obj_set_style_radius(s_network, UI_RADIUS, 0);
    lv_obj_set_style_text_font(lv_dropdown_get_list(s_network), UI_FONT, 0);
    lv_obj_add_event_cb(s_network, network_changed, LV_EVENT_VALUE_CHANGED, NULL);

    s_user = ui_field(col, "Username", "Your Zello username", kb);
    lv_textarea_set_max_length(s_user, sizeof(g_settings.username) - 1);
    lv_obj_add_event_cb(s_user, lower_focused, LV_EVENT_FOCUSED, kb);

    s_pass = ui_field(col, "Password", g_settings.password[0] ? "Saved - leave blank to keep" : "Password", kb);
    lv_textarea_set_password_mode(s_pass, true);
    lv_textarea_set_max_length(s_pass, sizeof(g_settings.password) - 1);
    lv_obj_add_event_cb(s_pass, lower_focused, LV_EVENT_FOCUSED, kb);

    // A JWT is far too long to type on a touch keyboard; the web config is the
    // way in. Say so rather than letting someone start typing it here.
    s_token = labelled_field(col, "Developer token", g_settings.auth_token[0] ? "Saved" : "Paste from the web config",
                             kb, &s_token_label);
    lv_textarea_set_max_length(s_token, SETTINGS_TOKEN_MAX - 1);

    s_work = labelled_field(col, "Zello Work network", "Your network name", kb, &s_work_label);
    lv_textarea_set_max_length(s_work, sizeof(g_settings.work_network) - 1);

    lv_textarea_set_text(s_user, g_settings.username);
    lv_textarea_set_text(s_work, g_settings.work_network);
    show_relevant_fields();
}

// Validates and saves the account fields. Returns false (with a message up)
// if the form needs fixing.
static bool save_account(void)
{
    const char *err = NULL;
    const char *network = lv_dropdown_get_selected(s_network) == ZELLO_NET_WORK ? "work" : "consumer";
    esp_err_t e = onboard_save_account(network, lv_textarea_get_text(s_user), lv_textarea_get_text(s_pass),
                                       lv_textarea_get_text(s_token), lv_textarea_get_text(s_work), &err);
    if (e != ESP_OK) {
        ui_modal_message(err ? err : "Couldn't save.", UI_COLOR_WARN, true, NULL);
        return false;
    }
    return true;
}

#if OTA_SUPPORTED
// Firmware update under About: the version, what the last check found, and
// one button that checks or, once a newer release is known, installs it.
static lv_obj_t *s_ota_status, *s_ota_btn;
static lv_timer_t *s_ota_timer;

static void ota_refresh(lv_timer_t *t)
{
    if (!s_ota_status) return;
    ota_status_t st;
    ota_get_status(&st);
    char text[128];
    if (!st.layout_ok) {
        snprintf(text, sizeof(text), "v%s. Flash a release over USB once to get updates here.", st.current);
    } else {
        switch (st.state) {
        case OTA_CHECKING: snprintf(text, sizeof(text), "v%s. Checking for updates...", st.current); break;
        case OTA_UP_TO_DATE: snprintf(text, sizeof(text), "v%s is the latest.", st.current); break;
        case OTA_AVAILABLE: snprintf(text, sizeof(text), "v%s. %s is available.", st.current, st.latest); break;
        case OTA_INSTALLING: {
            int pct = ota_percent(&st);
            if (pct >= 0) snprintf(text, sizeof(text), "Installing %s: %d%%", st.latest, pct);
            else snprintf(text, sizeof(text), "Installing %s...", st.latest);
            break;
        }
        case OTA_DONE: snprintf(text, sizeof(text), "Installed %s. Restarting...", st.latest); break;
        case OTA_FAILED: snprintf(text, sizeof(text), "v%s. Update failed: %s", st.current, st.error); break;
        default: snprintf(text, sizeof(text), "v%s", st.current); break;
        }
    }
    if (strcmp(lv_label_get_text(s_ota_status), text)) lv_label_set_text(s_ota_status, text);

    bool busy = st.state == OTA_CHECKING || st.state == OTA_INSTALLING || st.state == OTA_DONE;
    if (!st.layout_ok || busy) lv_obj_add_state(s_ota_btn, LV_STATE_DISABLED);
    else lv_obj_remove_state(s_ota_btn, LV_STATE_DISABLED);
    char btn[48];
    if (st.state == OTA_AVAILABLE) snprintf(btn, sizeof(btn), LV_SYMBOL_DOWNLOAD "  Install %s", st.latest);
    else strlcpy(btn, LV_SYMBOL_REFRESH "  Check for updates", sizeof(btn));
    lv_obj_t *l = lv_obj_get_child(s_ota_btn, 0);
    if (strcmp(lv_label_get_text(l), btn)) lv_label_set_text(l, btn);
    lv_obj_set_style_bg_color(s_ota_btn, st.state == OTA_AVAILABLE ? UI_COLOR_GO : UI_COLOR_PANEL, 0);
}

static void ota_confirmed(int index)
{
    if (!ota_install()) ui_modal_message("Couldn't start the update.\nCheck again first.", UI_COLOR_WARN, true, NULL);
    ota_refresh(NULL);
}

static void ota_clicked(lv_event_t *e)
{
    ota_status_t st;
    ota_get_status(&st);
    if (st.state == OTA_AVAILABLE) {
        static char title[64];
        snprintf(title, sizeof(title), "Install %s?\nThe device restarts when done.", st.latest);
        static const char *const items[] = {LV_SYMBOL_DOWNLOAD "  Install"};
        const lv_color_t go = UI_COLOR_GO;
        ui_modal_menu(title, items, &go, 1, ota_confirmed);
        return;
    }
    if (!ota_check()) ui_modal_message(net_wifi_has_ip() ? "Busy, try again shortly." : "Not connected to Wi-Fi.",
                                       UI_COLOR_WARN, true, NULL);
    ota_refresh(NULL);
}

static void build_ota(lv_obj_t *col)
{
    s_ota_status = ui_label(col, "", UI_FONT_SMALL, UI_COLOR_MUTED);
    lv_obj_set_width(s_ota_status, LV_PCT(100));
    lv_label_set_long_mode(s_ota_status, LV_LABEL_LONG_WRAP);
    s_ota_btn = ui_button(col, "", UI_COLOR_PANEL, ota_clicked, NULL);
    ota_refresh(NULL);
    s_ota_timer = lv_timer_create(ota_refresh, 500, NULL);
}
#endif

void ui_account_destroy(void)
{
    lv_obj_t *root = s_root;
    s_root = NULL;
#if OTA_SUPPORTED
    if (s_ota_timer) lv_timer_delete(s_ota_timer);
    s_ota_timer = NULL;
    s_ota_status = s_ota_btn = NULL;
#endif
    s_wifi_ssid = s_wifi_pass = NULL;
    if (!s_onboarding) ui_wifi_scan_destroy();
    if (root) lv_obj_delete_async(root);  // a screen: deleted once the next one is up
}

static void close_settings(void)
{
    ui_home_show();
    ui_account_destroy();
}

// Onboarding moves on by itself once the account is saved (ui.c).
static void continue_clicked(lv_event_t *e)
{
    save_account();
}

// One Save for everything on Settings. The account applies straight away; a
// changed network is joined first and only saved (then the device restarts)
// if the join works. A failed join keeps the old network and this screen.
static void save_clicked(lv_event_t *e)
{
    if (UI_OS_WIFI) {
        if (save_account()) close_settings();
        return;
    }
    const char *ssid = lv_textarea_get_text(s_wifi_ssid);
    const char *pass = lv_textarea_get_text(s_wifi_pass);
    if (!ssid[0]) {
        ui_modal_message("Enter a Wi-Fi network name,\nor tap Scan.", UI_COLOR_WARN, true, NULL);
        return;
    }
    bool same_network = !strcmp(ssid, g_settings.wifi_ssid);
    bool wifi_changed = !same_network || pass[0];

    if (!save_account()) return;
    if (!wifi_changed) {
        close_settings();
        return;
    }
    // Blank keeps the saved password on the same network; on a new one it
    // means an open network, as in setup.
    ui_wifi_join(ssid, pass[0] || !same_network ? pass : g_settings.wifi_pass, true);
}

static void cancel_clicked(lv_event_t *e)
{
    close_settings();
}

// Esc on the keyboard: back to Home, as Cancel. A long Esc still quits the
// app (the CardputerZero's HAL holds back the short one then).
static void settings_escape(lv_event_t *e)
{
    if (s_root && lv_screen_active() == s_root) close_settings();
}

static void notes_clicked(lv_event_t *e)
{
    ui_release_notes_show();
}

static void backup_clicked(lv_event_t *e)
{
    ui_backup_save();
}

// A restore replaces what this screen was showing, so it closes after.
static void restore_clicked(lv_event_t *e)
{
    ui_backup_restore(close_settings);
}

// Two buttons side by side, sharing the width.
static void button_pair(lv_obj_t *col, lv_obj_t *(*make)(lv_obj_t *row, int i))
{
    lv_obj_t *row = lv_obj_create(col);
    lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_all(row, 0, 0);
    lv_obj_set_style_pad_column(row, UI_PAD * 4, 0);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    for (int i = 0; i < 2; i++) {
        lv_obj_t *b = make(row, i);
        lv_obj_set_width(b, 0);
        lv_obj_set_flex_grow(b, 1);
    }
}

static lv_obj_t *backup_button(lv_obj_t *row, int i)
{
    return i ? ui_button(row, LV_SYMBOL_DOWNLOAD "  Restore", UI_COLOR_PANEL, restore_clicked, NULL)
             : ui_button(row, LV_SYMBOL_SD_CARD "  Back up", UI_COLOR_ACCENT, backup_clicked, NULL);
}

#if UI_LANDSCAPE
static lv_obj_t *save_button(lv_obj_t *row, int i)
{
    return i ? ui_button(row, "Cancel", UI_COLOR_PANEL, cancel_clicked, NULL)
             : ui_button(row, LV_SYMBOL_SAVE "  Save", UI_COLOR_GO, save_clicked, NULL);
}
#endif

// The saved Wi-Fi password is kept when the field is left blank, but only
// while the network is still the saved one.
static void wifi_ssid_changed(lv_event_t *e)
{
    bool same = !strcmp(lv_textarea_get_text(s_wifi_ssid), g_settings.wifi_ssid);
    lv_textarea_set_placeholder_text(s_wifi_pass, same && g_settings.wifi_pass[0] ? "Saved - leave blank to keep"
                                                                                   : "Blank for an open network");
}

static void wifi_picked(const net_wifi_ap_t *ap)
{
    lv_textarea_set_text(s_wifi_ssid, ap->ssid);  // fires wifi_ssid_changed
    ui_wifi_prompt_password(s_wifi_pass, ap->secure);
}

static void wifi_scan_clicked(lv_event_t *e)
{
    lv_obj_add_flag(lv_event_get_user_data(e), LV_OBJ_FLAG_HIDDEN);  // the keyboard
    ui_wifi_scan(s_root, wifi_picked);
}

// The web config's limit: the codecs top out around 37-42 dB.
#define MIC_GAIN_MAX_DB 42

// Mic gain applies as the slider moves and is saved when it is let go, as
// the home screen's volume is; Save and Cancel don't touch it.
static void mic_gain_event(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_VALUE_CHANGED) {
        int db = lv_slider_get_value(lv_event_get_target(e));
        audio_set_mic_gain(db);
        lv_label_set_text_fmt(lv_event_get_user_data(e), "%d dB", db);
    } else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST || code == LV_EVENT_DEFOCUSED) {
        char value[4];
        snprintf(value, sizeof(value), "%u", (unsigned)lv_slider_get_value(lv_event_get_target(e)));
        if (settings_store("mic_gain", value) != ESP_OK) {
            audio_set_mic_gain(g_settings.mic_gain);
            lv_slider_set_value(lv_event_get_target(e), g_settings.mic_gain, LV_ANIM_OFF);
            lv_label_set_text_fmt(lv_event_get_user_data(e), "%u dB", g_settings.mic_gain);
        }
    }
}

static void build_audio_fields(lv_obj_t *col)
{
    lv_obj_t *row = lv_obj_create(col);
    lv_obj_set_size(row, LV_PCT(100), UI_FIELD_H);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_all(row, 0, 0);
    lv_obj_set_style_pad_column(row, UI_GAP, 0);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *icon = lv_label_create(row);
    lv_label_set_text(icon, LV_SYMBOL_AUDIO);
    lv_obj_set_style_text_font(icon, UI_FONT, 0);
    lv_obj_set_style_text_color(icon, UI_COLOR_MUTED, 0);
    lv_obj_t *slider = lv_slider_create(row);
    lv_slider_set_range(slider, 0, MIC_GAIN_MAX_DB);
    lv_slider_set_value(slider, g_settings.mic_gain, LV_ANIM_OFF);
    lv_obj_set_height(slider, UI_SLIDER_H);
    lv_obj_set_flex_grow(slider, 1);
    lv_obj_t *value = lv_label_create(row);
    lv_label_set_text_fmt(value, "%u dB", g_settings.mic_gain);
    lv_obj_set_width(value, UI_VOLUME_VALUE_W * 3 / 2);  // "42 dB" is wider than "100%"
    lv_obj_set_style_text_font(value, UI_FONT_SMALL, 0);
    lv_obj_set_style_text_color(value, UI_COLOR_MUTED, 0);
    lv_obj_set_style_text_align(value, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_add_event_cb(slider, mic_gain_event, LV_EVENT_ALL, value);
}

static void build_wifi_fields(lv_obj_t *col, lv_obj_t *kb)
{
    char ip[16], status[96];
    if (UI_OS_WIFI) {
        // The OS joins networks; this only says whether there is one.
        if (net_wifi_sta_ip(ip, sizeof(ip))) {
            snprintf(status, sizeof(status), LV_SYMBOL_WIFI "  Connected (%s)", ip);
        } else {
            snprintf(status, sizeof(status), LV_SYMBOL_WIFI "  Not connected: join a network in the system settings");
        }
        ui_label(col, status, UI_FONT_SMALL, UI_COLOR_MUTED);
        return;
    }
    if (net_wifi_sta_ip(ip, sizeof(ip))) {
        snprintf(status, sizeof(status), LV_SYMBOL_WIFI "  Connected to \"%s\" (%s)", g_settings.wifi_ssid, ip);
    } else {
        snprintf(status, sizeof(status), LV_SYMBOL_WIFI "  Not connected");
    }
    ui_label(col, status, UI_FONT_SMALL, UI_COLOR_MUTED);
    ui_button(col, LV_SYMBOL_WIFI "  Scan for networks", UI_COLOR_ACCENT, wifi_scan_clicked, kb);

    s_wifi_ssid = ui_field(col, "Network name (SSID)", "e.g. HomeWiFi", kb);
    lv_textarea_set_max_length(s_wifi_ssid, sizeof(g_settings.wifi_ssid) - 1);
    // Plain text on purpose, as in setup: easier to get right on a touch keyboard.
    s_wifi_pass = ui_field(col, "Wi-Fi password", "", kb);
    lv_textarea_set_max_length(s_wifi_pass, sizeof(g_settings.wifi_pass) - 1);
    lv_obj_add_event_cb(s_wifi_ssid, wifi_ssid_changed, LV_EVENT_VALUE_CHANGED, NULL);
    lv_textarea_set_text(s_wifi_ssid, g_settings.wifi_ssid);
}

void ui_account_onboard(void)
{
    lv_obj_t *kb;
    lv_obj_t *col = ui_screen_create(&s_root, &kb);
    s_onboarding = true;

    ui_title(col, "Zello Account");
    ui_label(col,
             "Sign in with your Zello username and password. The public zello.io network also needs a developer "
             "token from developers.zello.com - paste it in from the web config.",
             UI_FONT_SMALL, UI_COLOR_MUTED);
    build_fields(col, kb);
    ui_spacer(col);
    ui_button(col, "Continue", UI_COLOR_GO, continue_clicked, NULL);
    ui_web_hint(col);
    lv_screen_load(s_root);
}

// A screen rather than an overlay, so the Wi-Fi scan list can come and go on
// top of it.
void ui_account_edit(void)
{
    if (s_root) return;
    lv_obj_t *kb;
    lv_obj_t *col = ui_screen_create(&s_root, &kb);
    s_onboarding = false;

    ui_title(col, "Settings");
    ui_web_hint(col);
    ui_label(col, UI_OS_WIFI ? "Network" : "Wi-Fi", UI_FONT, UI_COLOR_ACCENT);
    build_wifi_fields(col, kb);
    ui_label(col, "Zello account", UI_FONT, UI_COLOR_ACCENT);
    build_fields(col, kb);
    ui_label(col,
             UI_OS_WIFI ? "The account applies right away."
                        : "The account applies right away. A new Wi-Fi network is tried first, then the device "
                          "restarts on it.",
             UI_FONT_SMALL, UI_COLOR_MUTED);
    ui_label(col, "Microphone gain", UI_FONT, UI_COLOR_ACCENT);
    build_audio_fields(col);
    ui_label(col, "Applies and saves as you move it.", UI_FONT_SMALL, UI_COLOR_MUTED);
    ui_label(col, "Backup", UI_FONT, UI_COLOR_ACCENT);
    button_pair(col, backup_button);
    ui_label(col,
#if CONFIG_ZELLO_BOARD_CARDPUTER_ZERO
             "The account, the channels and every setting, to scheff-zello-backup.yaml " SDCARD_ON
             ". Restore reads the newest backup there and replaces them.",
#else
             "Wi-Fi, the account, the channels and every setting, to scheff-zello-backup.yaml on the microSD "
             "card. Restore reads the newest backup there and replaces them.",
#endif
             UI_FONT_SMALL, UI_COLOR_MUTED);
    ui_label(col, "About", UI_FONT, UI_COLOR_ACCENT);
    ui_button(col, LV_SYMBOL_LIST "  Release notes", UI_COLOR_PANEL, notes_clicked, NULL);
#if OTA_SUPPORTED
    build_ota(col);
#endif
    ui_spacer(col);
#if UI_LANDSCAPE
    // Side by side: stacked full-width buttons cost a wide screen too much height.
    button_pair(col, save_button);
#else
    ui_button(col, LV_SYMBOL_SAVE "  Save", UI_COLOR_GO, save_clicked, NULL);
    ui_button(col, "Cancel", UI_COLOR_PANEL, cancel_clicked, NULL);
#endif
    lv_obj_add_event_cb(s_root, settings_escape, LV_EVENT_CANCEL, NULL);
    lv_screen_load(s_root);
}
