// The release notes this firmware was built with (RELEASE_NOTES.md), opened
// from Settings.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "release_notes.h"
#include "sdkconfig.h"
#include "ui_internal.h"
#if !CONFIG_ZELLO_BOARD_CARDPUTER_ZERO
#include "esp_app_desc.h"
#endif

#define NOTES_MAX_ROWS 60

static lv_obj_t *s_root;

static const char *app_version(void)
{
#if CONFIG_ZELLO_BOARD_CARDPUTER_ZERO
    return SCHEFF_VERSION;
#else
    return esp_app_get_description()->version;
#endif
}

static void close_clicked(lv_event_t *e)
{
    if (!s_root) return;
    lv_obj_delete_async(s_root);
    s_root = NULL;
}

// Each line is a flat, focusable row, so a keyboard can step through the
// notes and the focus scrolls them along. Touch scrolls them as usual.
static void notes_line(lv_obj_t *parent, const char *text, size_t len)
{
    char *line = malloc(len + 1);
    if (!line) return;
    memcpy(line, text, len);
    line[len] = 0;
    bool bullet = len >= 2 && (line[0] == '-' || line[0] == '*') && line[1] == ' ';
    if (bullet) line[0] = '-';

    lv_obj_t *row = lv_button_create(parent);
    lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_shadow_width(row, 0, 0);
    lv_obj_set_style_pad_all(row, 0, 0);
    lv_obj_set_style_radius(row, 0, 0);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_CLICKABLE);
    ui_label(row, line, bullet ? UI_FONT_SMALL : UI_FONT, bullet ? lv_color_white() : UI_COLOR_ACCENT);
    free(line);
}

void ui_release_notes_show(void)
{
    if (s_root) return;
    lv_obj_t *col = ui_layout_create(lv_layer_top(), &s_root, NULL);
    ui_title(col, "Release notes");
    char version[48];
    snprintf(version, sizeof(version), "Version %s", app_version());
    ui_label(col, version, UI_FONT_SMALL, UI_COLOR_MUTED);

    const char *text = release_notes_text();
    if (!*text) ui_label(col, "This build has no release notes.", UI_FONT_SMALL, UI_COLOR_MUTED);
    // Capped well under the keyboard's focus list, so Back stays reachable.
    int rows = 0;
    while (*text) {
        const char *end = strchr(text, '\n');
        size_t len = end ? (size_t)(end - text) : strlen(text);
        if (len && rows++ == NOTES_MAX_ROWS) {
            ui_label(col, "More in the release on GitHub.", UI_FONT_SMALL, UI_COLOR_MUTED);
            break;
        }
        if (len) notes_line(col, text, len);
        text += len + (end ? 1 : 0);
    }

    ui_spacer(col);
    ui_button(col, LV_SYMBOL_LEFT "  Back", UI_COLOR_PANEL, close_clicked, NULL);
    lv_obj_add_event_cb(s_root, close_clicked, LV_EVENT_CANCEL, NULL);
}
