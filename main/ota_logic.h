#pragma once

// The pure parts of ota.c, kept apart so the host tests can run them.

#include <stdbool.h>
#include <stddef.h>

// True when release tag `tag` ("v3.4.0" or "3.4.0") is a newer MAJOR.MINOR.PATCH
// than `running` ("3.3.1"). Anything that doesn't parse is never newer.
bool ota_tag_is_newer(const char *running, const char *tag);

// The tag from /releases/latest's redirect Location, ".../releases/tag/v1.2.3",
// into `out`. False (and `out` empty) when there is none, e.g. the redirect
// to /releases that GitHub answers with before the first release.
bool ota_tag_from_location(const char *location, char *out, size_t size);
