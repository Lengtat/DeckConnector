#include "db_arena.h"

#include <stdlib.h>
#include <string.h>

static const db_span_t *sorting; /* qsort has no context argument; callers hold the cache's lock */

static int by_offset(const void *x, const void *y)
{
    uint32_t a = sorting[*(const uint16_t *)x].off;
    uint32_t b = sorting[*(const uint16_t *)y].off;
    return a < b ? -1 : a > b;
}

/* The used spans into a->order, lowest offset first. */
static uint16_t sort(db_arena_t *a)
{
    uint16_t n = 0;
    for (uint16_t i = 0; i < a->count; i++) {
        if (a->spans[i].used) {
            a->order[n++] = i;
        }
    }
    sorting = a->spans;
    qsort(a->order, n, sizeof(a->order[0]), by_offset);
    return n;
}

/* The offset of the lowest hole of at least `len` bytes, UINT32_MAX when none is. */
static uint32_t hole(db_arena_t *a, uint32_t len)
{
    uint16_t n = sort(a);
    uint32_t end = 0;
    for (uint16_t k = 0; k < n; k++) {
        const db_span_t *s = &a->spans[a->order[k]];
        if (s->off - end >= len) {
            return end;
        }
        end = s->off + s->len;
    }
    return a->size - end >= len ? end : UINT32_MAX;
}

static void compact(db_arena_t *a)
{
    uint16_t n = sort(a);
    uint32_t at = 0;
    for (uint16_t k = 0; k < n; k++) {
        db_span_t *s = &a->spans[a->order[k]];
        if (s->off != at) {
            memmove(a->base + at, a->base + s->off, s->len);
            a->moved += s->len;
            s->off = at;
        }
        at += s->len;
    }
    a->top = at;
}

uint8_t *db_arena_alloc(db_arena_t *a, uint16_t slot, uint32_t len)
{
    if (len == 0 ||
        len > a->size - a->used) { /* a 0-byte span would show the hole search a gap inside a picture */
        return NULL;
    }
    uint32_t at = a->top;
    if (len > a->size - a->top && (at = hole(a, len)) == UINT32_MAX) {
        compact(a);
        at = a->top;
    }
    if (at + len > a->top) {
        a->top = at + len;
    }
    a->spans[slot] = (db_span_t){.off = at, .len = len, .used = true};
    a->used += len;
    return a->base + at;
}

void db_arena_free(db_arena_t *a, uint16_t slot)
{
    db_span_t *s = &a->spans[slot];
    if (s->used) {
        a->used -= s->len;
        s->used = false;
    }
    if (a->used == 0) {
        a->top = 0;
    }
}

void db_arena_clear(db_arena_t *a)
{
    memset(a->spans, 0, a->count * sizeof(db_span_t));
    a->top = a->used = 0;
}
