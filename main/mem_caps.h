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

// CONFIG_ZELLO_LOW_MEMORY (Kconfig.projbuild) is set where there is no PSRAM:
// lists, logs, queues and codec tasks are then sized for internal RAM alone.
// The host and Linux builds don't define it.
#if CONFIG_ZELLO_LOW_MEMORY
#define ZELLO_LOW_MEMORY 1
#else
#define ZELLO_LOW_MEMORY 0
#endif
