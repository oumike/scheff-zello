#pragma once

// LVGL's assert handler on boards without PSRAM (CONFIG_ZELLO_LOW_MEMORY):
// sdkconfig.pio.cardputer-adv.defaults names this file as
// LV_ASSERT_HANDLER_INCLUDE, which lv_assert.h includes after setting its
// default. A failed assert (LVGL out of memory, say) then aborts, leaving a
// backtrace, a core dump for crash_report.c and a reboot, instead of spinning
// in while(1) as a task-watchdog hang in whichever task called LVGL.

#include <stdlib.h>

#undef LV_ASSERT_HANDLER
#define LV_ASSERT_HANDLER abort();
