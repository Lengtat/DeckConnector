#include "db_lines.h"

#include <stdbool.h>
#include <string.h>

size_t db_lines_match(char *buf, size_t len, const char *text)
{
    size_t kept = 0;
    for (size_t at = 0; at < len;) {
        char *line = buf + at;
        char *end = memchr(line, '\n', len - at);
        size_t n = end ? (size_t)(end - line) : len - at;
        line[n] = '\0';
        bool found = strstr(line, text);
        if (end) {
            line[n++] = '\n';
        }
        at += n;
        if (found) {
            memmove(buf + kept, line, n);
            kept += n;
        }
    }
    return kept;
}
