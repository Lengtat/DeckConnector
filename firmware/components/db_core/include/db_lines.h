#pragma once

#include <stddef.h>

/* Keeps the lines of `buf` that contain `text`, in place, and returns their length. `buf` holds one byte more
 * than `len`. */
size_t db_lines_match(char *buf, size_t len, const char *text);
