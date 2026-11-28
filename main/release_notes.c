#include "release_notes.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

// UTF-8 punctuation a writer (or a model) reaches for, and the ASCII it reads
// as. Each replacement is no longer than what it replaces.
static const struct {
    const char *utf8, *ascii;
} kFold[] = {
    {"\xe2\x80\x94", "-"},   {"\xe2\x80\x93", "-"},   {"\xe2\x80\x98", "'"},  {"\xe2\x80\x99", "'"},
    {"\xe2\x80\x9c", "\""},  {"\xe2\x80\x9d", "\""},  {"\xe2\x80\xa6", "..."}, {"\xc2\xa0", " "},
    {"\xe2\x80\xa2", "-"},   {"\xe2\x86\x92", "->"},
};

size_t release_notes_clean(const char *in, size_t len, char *out)
{
    size_t n = 0, i = 0;
    bool line_start = true;
    while (i < len) {
        if (line_start) {
            // "### Fixed" reads as noise on a small screen: keep the words.
            size_t j = i;
            while (j < len && (in[j] == ' ' || in[j] == '\t')) j++;
            if (j < len && in[j] == '#') {
                while (j < len && in[j] == '#') j++;
                while (j < len && (in[j] == ' ' || in[j] == '\t')) j++;
                i = j;
            }
            line_start = false;
            continue;
        }
        unsigned char c = (unsigned char)in[i];
        if (c == '\r') {
            i++;
            continue;
        }
        if (c == '\n') {
            while (n && out[n - 1] == ' ') n--;
            // At most one blank line in a row, and none at the start.
            if (n && !(n >= 2 && out[n - 1] == '\n' && out[n - 2] == '\n')) out[n++] = '\n';
            i++;
            line_start = true;
            continue;
        }
        if (c < 0x80) {
            if (c >= 0x20 || c == '\t') out[n++] = (char)c;
            i++;
            continue;
        }
        bool folded = false;
        for (size_t k = 0; k < sizeof(kFold) / sizeof(kFold[0]); k++) {
            size_t ulen = strlen(kFold[k].utf8);
            if (ulen <= len - i && !memcmp(in + i, kFold[k].utf8, ulen)) {
                size_t alen = strlen(kFold[k].ascii);
                memcpy(out + n, kFold[k].ascii, alen);
                n += alen;
                i += ulen;
                folded = true;
                break;
            }
        }
        if (folded) continue;
        // Any other character: skip its lead byte and continuation bytes.
        i++;
        while (i < len && ((unsigned char)in[i] & 0xC0) == 0x80) i++;
    }
    while (n && (out[n - 1] == '\n' || out[n - 1] == ' ')) n--;
    out[n] = 0;
    return n;
}

#ifndef RELEASE_NOTES_HOST_TEST
#include "sdkconfig.h"

#if CONFIG_ZELLO_BOARD_CARDPUTER_ZERO
// The Linux build generates these from RELEASE_NOTES.md (linux/embed.cmake).
extern const char release_notes_md_start[];
extern const unsigned long release_notes_md_size;  // with the terminating NUL
#define notes_start release_notes_md_start
#define notes_end   (release_notes_md_start + release_notes_md_size)
#else
extern const char notes_start[] asm("_binary_RELEASE_NOTES_md_start");
extern const char notes_end[] asm("_binary_RELEASE_NOTES_md_end");
#endif

const char *release_notes_text(void)
{
    static char *s_text;
    if (!s_text) {
        size_t len = (size_t)(notes_end - notes_start) - 1;  // without the NUL
        s_text = malloc(len + 1);
        if (!s_text) return "";
        release_notes_clean(notes_start, len, s_text);
    }
    return s_text;
}
#endif
