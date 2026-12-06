#include "ota_logic.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

static bool parse_version(const char *s, long v[3])
{
    if (!s) return false;
    if (*s == 'v' || *s == 'V') s++;
    for (int i = 0; i < 3; i++) {
        if (!isdigit((unsigned char)*s)) return false;
        char *end;
        v[i] = strtol(s, &end, 10);
        s = end;
        if (i < 2) {
            if (*s != '.') return false;
            s++;
        }
    }
    return *s == 0;
}

bool ota_tag_is_newer(const char *running, const char *tag)
{
    long a[3], b[3];
    if (!parse_version(running, a) || !parse_version(tag, b)) return false;
    for (int i = 0; i < 3; i++) {
        if (b[i] != a[i]) return b[i] > a[i];
    }
    return false;
}

bool ota_tag_from_location(const char *location, char *out, size_t size)
{
    if (size) out[0] = 0;
    const char *at = location ? strstr(location, "/releases/tag/") : NULL;
    if (!at) return false;
    at += strlen("/releases/tag/");
    size_t n = strcspn(at, "/?#");
    long v[3];
    if (!n || n >= size) return false;
    memcpy(out, at, n);
    out[n] = 0;
    if (!parse_version(out, v)) {
        out[0] = 0;
        return false;
    }
    return true;
}
