#pragma once

#include "db_types.h"

/*
 * What one source has drawn: the newest image per area. A new image drops every older one it covers
 * completely, so the list is what the deck shows once all of it is drawn again in order.
 */

#define DB_SCREEN_MAX       48
#define DB_SCREEN_IMAGE_MAX ((size_t)512 * 1024) /* one JPEG; a full 800x480 screen is under 100 KB */
/* all images of one source: a host on the open dock ports must not fill the memory with 48 large ones */
#define DB_SCREEN_BYTES_MAX ((size_t)2 * 1024 * 1024)
/* all screens together, past it each keeps only its newest image: each deck has one per source, and 2 MB for
 * each deck of each dock host alone would fill PSRAM */
#define DB_SCREEN_TOTAL_MAX ((size_t)8 * 1024 * 1024)

typedef struct {
    uint32_t id; /* unique for the life of the bridge, changes with every new image */
    uint8_t display;
    db_rect_t rect;
    uint8_t *data;
    size_t len;
    bool hidden; /* shows a password or a login code: not for an API key */
} db_shot_t;

/* One image arriving in pieces, as a Network Dock host sends it. */
typedef struct {
    uint8_t display;
    db_rect_t rect;
    uint16_t part; /* 0 for the first piece */
    bool last;
    const uint8_t *data;
    size_t len;
} db_chunk_t;

typedef struct {
    db_shot_t shots[DB_SCREEN_MAX];
    int count;
    void *(*realloc_fn)(void *ptr, size_t size);
    void (*free_fn)(void *ptr);
    struct {
        uint8_t display;
        db_rect_t rect;
        uint32_t next_part; /* NO_PART: none expected; above any uint16_t part */
        uint8_t *data;
        size_t len;
        size_t cap;
    } pending;
} db_screen_t;

/* Ids name images in cached URLs: a random start per boot keeps one from naming an image of an earlier boot.
 */
void db_screen_seed_ids(uint32_t first);
void db_screen_init(db_screen_t *s, void *(*realloc_fn)(void *, size_t), void (*free_fn)(void *));
/* Takes ownership of `data`. */
void db_screen_put(db_screen_t *s, uint8_t display, db_rect_t rect, uint8_t *data, size_t len);
/* Collects pieces; the last one turns them into a shot. Pieces out of order are dropped with their image. */
db_err_t db_screen_feed(db_screen_t *s, const db_chunk_t *c);
void db_screen_clear(db_screen_t *s);
/* Copy w x h RGB888 pixels (rows `stride` bytes apart) into the dw x dh picture `dst` at x, y, cut at its
 * edges. DB_ERR_PROTO when x, y lies outside it. */
db_err_t db_screen_blit(uint8_t *dst, uint16_t dw, uint16_t dh, uint16_t x, uint16_t y, const uint8_t *src,
                        size_t stride, uint32_t w, uint32_t h);
