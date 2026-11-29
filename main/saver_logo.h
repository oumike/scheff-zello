#pragma once

// The logo the screensaver carries (saver_logo.c, made by
// scripts/make_saver_logo.py), at the size each board's screensaver uses.

#include "lvgl.h"
#include "sdkconfig.h"

#if CONFIG_ZELLO_BOARD_TANMATSU
#define SAVER_LOGO_150 1
#elif CONFIG_ZELLO_BOARD_CARDPUTER_ZERO
// The LCD's size, or the Tanmatsu's in a desktop window.
#define SAVER_LOGO_150 1
#define SAVER_LOGO_72  1
#elif CONFIG_IDF_TARGET_ESP32S3
#define SAVER_LOGO_72  1
#else
#define SAVER_LOGO_220 1
#endif

extern const lv_image_dsc_t saver_logo_220, saver_logo_150, saver_logo_72;
