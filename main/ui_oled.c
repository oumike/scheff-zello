// The Waveshare ESP32-S3-LR1121-OLED-1.54's UI: a 128x64 one-bit OLED and
// four buttons, built instead of the touch UI (ui*.c).

#include "ui.h"

#include "lvgl.h"
#include "display.h"

void ui_start(void)
{
    if (!display_lock()) return;
    lv_obj_t *scr = lv_screen_active();
    // esp_lvgl_port lights the OLED's pixels where LVGL draws dark: a white
    // screen is a dark panel.
    lv_obj_set_style_bg_color(scr, lv_color_white(), 0);
    lv_obj_t *title = lv_label_create(scr);
    lv_obj_set_style_text_font(title, &lv_font_unscii_16, 0);
    lv_obj_set_style_text_color(title, lv_color_black(), 0);
    lv_label_set_text(title, "Scheff");
    lv_obj_center(title);
    display_unlock();
    display_reveal();
}

bool ui_saver_active(void)
{
    return false;
}

bool ui_saver_key(void)
{
    return false;
}
