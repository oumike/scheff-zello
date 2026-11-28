# Writes OUT, a C file holding IN's bytes as NAME_start[] (NUL-ended) and
# NAME_size (the NUL included), as ESP-IDF's EMBED_TXTFILES gives.
file(READ ${IN} hex HEX)
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," bytes "${hex}")
string(REGEX REPLACE "((0x..,){32})" "\\1\n" bytes "${bytes}")
file(WRITE ${OUT} "// Generated from ${IN} by linux/embed.cmake.\n"
  "const char ${NAME}_start[] = {\n${bytes}0x00};\n"
  "const unsigned long ${NAME}_size = sizeof(${NAME}_start);\n")
