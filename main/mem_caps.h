#pragma once

// Where large, rarely touched buffers go: PSRAM on boards that have it, the
// ordinary heap on those that don't (the Cardputer-Adv).

#include "sdkconfig.h"
#include "esp_heap_caps.h"

#if CONFIG_SPIRAM
#define MALLOC_CAP_LARGE MALLOC_CAP_SPIRAM
#else
#define MALLOC_CAP_LARGE MALLOC_CAP_DEFAULT
#endif
