#pragma once

#include <stdbool.h>
#include <stdint.h>

/*
 * Where each image of the host's cache lies in one fixed block. A new image goes past `top`, else into the
 * first hole it fits, and only when no hole fits are all images moved down.
 */

typedef struct {
    uint32_t off;
    uint32_t len;
    bool used;
} db_span_t;

typedef struct {
    uint8_t *base;
    uint32_t size;
    db_span_t *spans; /* one per slot */
    uint16_t *order;  /* room for one index per slot */
    uint16_t count;
    uint32_t top; /* free from here to the end */
    uint32_t used;
    uint64_t moved; /* bytes moved down since the start */
} db_arena_t;

/* `slot` must be free. NULL when `len` is 0 or more than the free bytes. */
uint8_t *db_arena_alloc(db_arena_t *a, uint16_t slot, uint32_t len);
void db_arena_free(db_arena_t *a, uint16_t slot);
void db_arena_clear(db_arena_t *a);
