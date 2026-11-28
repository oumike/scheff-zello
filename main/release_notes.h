#pragma once

#include <stddef.h>

// RELEASE_NOTES.md, embedded at build time, so the device shows the notes the
// GitHub release published. Cleaned for the screen: markdown heading markers
// dropped, typographic punctuation folded to ASCII, anything else outside
// ASCII removed (the fonts have nothing else). "" when the file was empty.
const char *release_notes_text(void);

// The cleaning above, from `in` (`len` bytes) into `out`, which needs `len` + 1
// bytes: the result is never longer than the input. Returns its length.
size_t release_notes_clean(const char *in, size_t len, char *out);
