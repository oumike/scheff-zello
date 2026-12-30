#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "sdkconfig.h"
#include "esp_err.h"

#if CONFIG_ZELLO_BOARD_TDISPLAY_P4
// RM69A10 4.1" AMOLED (568x1232 portrait, MIPI-DSI).
#define DISPLAY_H_RES 568
#define DISPLAY_V_RES 1232
#elif CONFIG_ZELLO_BOARD_TANMATSU
// ST7701 4" LCD (480x800 portrait, MIPI-DSI), turned to 800x480 landscape.
#define DISPLAY_H_RES 800
#define DISPLAY_V_RES 480
#elif CONFIG_ZELLO_BOARD_CARDPUTER_ZERO
// The 320x170 panel less the 2 px its bezel covers on the left, right and top;
// in a desktop window, the window's size, which changes as it is resized.
#define DISPLAY_LCD_H_RES 316
#define DISPLAY_LCD_V_RES 168
int32_t display_h_res(void);
int32_t display_v_res(void);
// True when drawing into a desktop window rather than onto the LCD.
bool display_windowed(void);
#define DISPLAY_H_RES display_h_res()
#define DISPLAY_V_RES display_v_res()
#elif CONFIG_ZELLO_BOARD_TAB5
// 5" LCD (720x1280 portrait, MIPI-DSI): ST7123, ST7121 or ILI9881C.
#define DISPLAY_H_RES 720
#define DISPLAY_V_RES 1280
#elif CONFIG_ZELLO_BOARD_WAVESHARE_LR1121
// SSD1309 1.54" OLED (I2C), 128x64, one bit per pixel.
#define DISPLAY_H_RES 128
#define DISPLAY_V_RES 64
#elif CONFIG_ZELLO_BOARD_CARDPUTER_ADV
// ST7789V2 1.14" LCD (SPI), turned to 240x135 landscape.
#define DISPLAY_H_RES 240
#define DISPLAY_V_RES 135
#else
// T-Deck ST7789 2.8" LCD (SPI) or Wio Tracker L2 NV3031B LCD (QSPI), both
// turned to 320x240 landscape.
#define DISPLAY_H_RES 320
#define DISPLAY_V_RES 240
#endif

esp_err_t display_init(void);
// Draws the first UI frame and turns the panel up; display_init() leaves it
// dark so nothing shows before there is a UI to show.
void display_reveal(void);

// LVGL is not thread safe: hold this around any lv_* call made outside LVGL's
// own callbacks (which already run with it held).
bool display_lock(void);
void display_unlock(void);

// Colour bars made by the DSI controller itself, with no frame buffer read
// from PSRAM: for telling display-link trouble from memory trouble.
// T-Display-P4 and Tab5 only; the other boards return ESP_ERR_NOT_SUPPORTED.
esp_err_t display_set_test_pattern(bool on);
bool display_test_pattern(void);

// Panel brightness, normalized to 0-255 (the OLED's contrast on the Waveshare
// LR1121).
void display_set_brightness(uint8_t level);

// The backlight off (a dark panel; LVGL keeps running) or back at the level
// display_reveal() lit it to.
void display_backlight(bool on);
