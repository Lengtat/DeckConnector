/* The shared vectors of the deck protocol, copied from deckassistant crates/proto/tests/vectors (`just
 * proto-vectors` writes them there): what the server sends decodes to the values in index.txt, and what the
 * board sends matches them, byte for byte or as the same CBOR values. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unity.h>

#include "db_proto.h"

void setUp(void)
{
}

void tearDown(void)
{
}

static uint8_t vec[4096];
static size_t vec_len;

static void load(const char *name)
{
    char path[512];
    snprintf(path, sizeof(path), "%s/%s.bin", VECTORS, name);
    FILE *f = fopen(path, "rb");
    TEST_ASSERT_NOT_NULL_MESSAGE(f, path);
    vec_len = fread(vec, 1, sizeof(vec), f);
    fclose(f);
}

static void hash_is(uint8_t b, const uint8_t *hash)
{
    for (int i = 0; i < DB_PROTO_HASH; i++) {
        TEST_ASSERT_EQUAL_HEX8(b, hash[i]);
    }
}

/* Test only: a CBOR item as text, map keys sorted and lengths definite, so two encoders of the same values
 * read the same. Returns the end of the item. */
static size_t canon(const uint8_t *b, size_t n, size_t p, char *out, size_t cap);

static int cmp_str(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

static uint64_t arg_at(const uint8_t *b, size_t *p, uint8_t ai)
{
    uint64_t v = ai;
    if (ai >= 24 && ai <= 27) {
        v = 0;
        for (int i = 0; i < 1 << (ai - 24); i++) {
            v = v << 8 | b[(*p)++];
        }
    }
    return v;
}

static size_t canon(const uint8_t *b, size_t n, size_t p, char *out, size_t cap)
{
    TEST_ASSERT_TRUE(p < n);
    uint8_t m = b[p] >> 5;
    uint8_t ai = b[p++] & 31;
    bool indef = ai == 31;
    uint64_t a = indef ? 0 : arg_at(b, &p, ai);
    size_t o = strlen(out);
    if (m == 0) {
        snprintf(out + o, cap - o, "%llu", (unsigned long long)a);
    } else if (m == 2 || m == 3) {
        TEST_ASSERT_FALSE(indef);
        if (m == 3) {
            snprintf(out + o, cap - o, "\"%.*s\"", (int)a, (const char *)b + p);
        } else {
            for (uint64_t i = 0; i < a; i++) {
                snprintf(out + strlen(out), cap - strlen(out), "%02x", b[p + i]);
            }
        }
        p += (size_t)a;
    } else if (m == 4 || m == 5) {
        char *items[128];
        int count = 0;
        for (uint64_t i = 0; indef ? b[p] != 0xff : i < a; i++) {
            TEST_ASSERT_TRUE(count < 128);
            char *it = calloc(1, 4096);
            p = canon(b, n, p, it, 4096);
            if (m == 5) {
                strcat(it, ":");
                p = canon(b, n, p, it, 4096);
            }
            items[count++] = it;
        }
        p += indef;
        if (m == 5) {
            qsort(items, (size_t)count, sizeof(items[0]), cmp_str);
        }
        strncat(out, m == 5 ? "{" : "[", cap - strlen(out) - 1);
        for (int i = 0; i < count; i++) {
            strncat(out, items[i], cap - strlen(out) - 1);
            strncat(out, i + 1 < count ? "," : "", cap - strlen(out) - 1);
            free(items[i]);
        }
        strncat(out, m == 5 ? "}" : "]", cap - strlen(out) - 1);
    } else {
        TEST_ASSERT_TRUE_MESSAGE(m == 7 && (ai == 20 || ai == 21), "only true and false here");
        strncat(out, ai == 21 ? "true" : "false", cap - o - 1);
    }
    return p;
}

static char *canon_of(const uint8_t *b, size_t n)
{
    char *out = calloc(1, 8192);
    TEST_ASSERT_EQUAL_size_t(n, canon(b, n, 0, out, 8192));
    return out;
}

static void same_cbor(const uint8_t *msg, size_t n)
{
    TEST_ASSERT_EQUAL_HEX8_ARRAY(vec, msg, DB_PROTO_HDR);
    char *want = canon_of(vec + DB_PROTO_HDR, vec_len - DB_PROTO_HDR);
    char *got = canon_of(msg + DB_PROTO_HDR, n - DB_PROTO_HDR);
    TEST_ASSERT_EQUAL_STRING(want, got);
    free(want);
    free(got);
}

static void test_server_messages_decode(void)
{
    load("role");
    TEST_ASSERT_EQUAL_HEX8_ARRAY(((uint8_t[]){DB_MSG_ROLE, DB_PROTO_BOARD, 0, 0, 1}), vec, 5);

    load("put_jpeg");
    TEST_ASSERT_EQUAL_HEX8(DB_MSG_PUT, vec[0]);
    TEST_ASSERT_EQUAL_HEX8(DB_PROTO_BOARD, vec[1]);
    TEST_ASSERT_EQUAL_UINT8(DB_IMG_JPEG, vec[4]);
    hash_is(0xaa, vec + 5);
    TEST_ASSERT_EQUAL_size_t(DB_PROTO_HDR + DB_PUT_HEAD + 4, vec_len);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(((uint8_t[]){0xff, 0xd8, 0xff, 0xd9}), vec + DB_PROTO_HDR + DB_PUT_HEAD, 4);
    load("put_bmp");
    TEST_ASSERT_EQUAL_UINT8(DB_IMG_BMP, vec[4]);
    hash_is(0xbb, vec + 5);
    load("put_png"); /* a kind the decks take not: refused with bad_format */
    TEST_ASSERT_TRUE(vec[4] != DB_IMG_JPEG && vec[4] != DB_IMG_BMP);

    load("evict");
    TEST_ASSERT_EQUAL_HEX8(DB_MSG_EVICT, vec[0]);
    TEST_ASSERT_EQUAL_UINT16(1, db_get_u16(vec + 4));
    TEST_ASSERT_EQUAL_size_t(DB_PROTO_HDR + 2 + DB_PROTO_HASH, vec_len);
    hash_is(0xaa, vec + 6);
    load("evict_all");
    TEST_ASSERT_EQUAL_UINT16(0xffff, db_get_u16(vec + 4));

    load("draw");
    TEST_ASSERT_EQUAL_HEX8_ARRAY(((uint8_t[]){DB_MSG_DRAW, 0, 0, 0}), vec, 4);
    TEST_ASSERT_EQUAL_UINT32(42, db_get_u32(vec + 4));
    TEST_ASSERT_EQUAL_UINT16(2, db_get_u16(vec + 8));
    TEST_ASSERT_EQUAL_size_t(DB_PROTO_HDR + DB_DRAW_HEAD + 2 * DB_DRAW_ITEM, vec_len);
    const uint8_t *item = vec + DB_PROTO_HDR + DB_DRAW_HEAD;
    TEST_ASSERT_EQUAL_UINT8(0, item[0]);
    hash_is(0xaa, item + 1);
    TEST_ASSERT_EQUAL_UINT8(8, item[DB_DRAW_ITEM]);
    hash_is(0xbb, item + DB_DRAW_ITEM + 1);

    load("stream");
    TEST_ASSERT_EQUAL_HEX8(DB_MSG_STREAM, vec[0]);
    TEST_ASSERT_EQUAL_UINT8(8, vec[4]);
    TEST_ASSERT_EQUAL_UINT32(43, db_get_u32(vec + 5));
    TEST_ASSERT_EQUAL_UINT8(DB_IMG_JPEG, vec[9]);
    TEST_ASSERT_EQUAL_size_t(DB_PROTO_HDR + DB_STREAM_HEAD + 4, vec_len);

    char text[64];
    load("paired");
    TEST_ASSERT_EQUAL_HEX8(DB_MSG_PAIRED, vec[0]);
    TEST_ASSERT_TRUE(db_cbor_text(vec + 4, vec_len - 4, "token", text, sizeof(text)));
    TEST_ASSERT_EQUAL_STRING("0123456789abcdef0123456789abcdef", text);
    TEST_ASSERT_TRUE(db_cbor_text(vec + 4, vec_len - 4, "code", text, sizeof(text)));
    TEST_ASSERT_EQUAL_STRING("123456", text);

    uint64_t v = 0;
    load("display_board");
    TEST_ASSERT_EQUAL_HEX8(DB_MSG_DISPLAY, vec[0]);
    TEST_ASSERT_TRUE(db_cbor_uint_of(vec + 4, vec_len - 4, "brightness", &v));
    TEST_ASSERT_EQUAL_UINT64(70, v);
    load("display");
    TEST_ASSERT_TRUE(db_cbor_uint_of(vec + 4, vec_len - 4, "brightness", &v));
    TEST_ASSERT_EQUAL_UINT64(60, v);
    TEST_ASSERT_FALSE(db_cbor_uint_of(vec + 4, vec_len - 4, "asleep", &v)); /* a bool, no number */

    load("pong");
    TEST_ASSERT_EQUAL_HEX8_ARRAY(((uint8_t[]){DB_MSG_PONG, DB_PROTO_BOARD, 0, 0, 7, 0, 0, 0}), vec, 8);
    load("error"); /* the server's ERROR: a type the board skips */
    TEST_ASSERT_EQUAL_HEX8(0x7f, vec[0]);
}

static void test_board_messages_are_byte_identical(void)
{
    uint8_t out[DB_INPUT_LEN];
    db_input_t down = {.kind = DB_INPUT_KEY_DOWN, .index = 3};
    load("input_down");
    TEST_ASSERT_EQUAL_size_t(vec_len, db_proto_input(out, 0, 1, 1000000, &down));
    TEST_ASSERT_EQUAL_HEX8_ARRAY(vec, out, vec_len);
    db_input_t turn = {.kind = DB_INPUT_ENCODER_TURN, .index = 0, .value = -2};
    load("input_turn");
    TEST_ASSERT_EQUAL_size_t(vec_len, db_proto_input(out, 0, 2, 1000500, &turn));
    TEST_ASSERT_EQUAL_HEX8_ARRAY(vec, out, vec_len);

    uint8_t shown[DB_SHOWN_LEN];
    load("shown");
    db_proto_shown(shown, 0, 42, 1800);
    TEST_ASSERT_EQUAL_size_t(vec_len, sizeof(shown));
    TEST_ASSERT_EQUAL_HEX8_ARRAY(vec, shown, vec_len);

    uint8_t ping[DB_PING_LEN];
    load("ping");
    db_proto_ping(ping, 7);
    TEST_ASSERT_EQUAL_size_t(vec_len, sizeof(ping));
    TEST_ASSERT_EQUAL_HEX8_ARRAY(vec, ping, vec_len);

    uint8_t credit[DB_CREDIT_LEN];
    load("credit");
    db_proto_credit(credit, 0, 0, 6 << 20);
    TEST_ASSERT_EQUAL_size_t(vec_len, sizeof(credit));
    TEST_ASSERT_EQUAL_HEX8_ARRAY(vec, credit, vec_len);

    uint8_t removed[DB_PROTO_HDR];
    load("deck_removed");
    db_proto_hdr(removed, DB_MSG_DECK_REMOVED, 1);
    TEST_ASSERT_EQUAL_size_t(vec_len, sizeof(removed));
    TEST_ASSERT_EQUAL_HEX8_ARRAY(vec, removed, vec_len);
}

static void test_board_cbor_has_the_same_values(void)
{
    uint8_t buf[512];
    load("state");
    same_cbor(buf, db_proto_state(buf, sizeof(buf), 0, 70, true));
    load("error_refused");
    same_cbor(buf, db_proto_error(buf, sizeof(buf), 0, "not_cached",
                                  "a DRAW names a picture the board does not hold", 42));
}

/* A Stream Deck + as the vector names it. Its targets there are a sample (one key, the strip, a segment the
 * board never reports), so they are compared one by one below. */
static void plus(db_device_info_t *i)
{
    memset(i, 0, sizeof(*i));
    i->model = "Stream Deck +";
    strcpy(i->serial, "EL27L1A09857");
    i->key_count = 8;
    i->encoder_count = 4;
    i->display_count = 1;
    db_display_t *d = &i->displays[0];
    *d = (db_display_t){.width = 800, .height = 480, .format = DB_FORMAT_JPEG};
    for (uint8_t k = 0; k < 8; k++) {
        d->targets[d->target_count++] =
            (db_target_t){.kind = DB_TARGET_KEY, .index = k, .rect = {0, 0, 120, 120}};
    }
    d->targets[d->target_count++] = (db_target_t){.kind = DB_TARGET_STRIP, .rect = {0, 380, 800, 100}};
    i->touch_count = 1;
    i->touch[0].rect = (db_rect_t){0, 380, 800, 100};
}

/* `text` without the `"targets":[…]` entry, and that entry's items in `items`. */
static void split_targets(char *text, char items[][256], int *n)
{
    char *at = strstr(text, "\"targets\":[");
    TEST_ASSERT_NOT_NULL(at);
    char *p = at + strlen("\"targets\":[");
    *n = 0;
    while (*p == '{') {
        char *end = strchr(p, '}');
        snprintf(items[(*n)++], 256, "%.*s", (int)(end - p + 1), p);
        p = end + 1 + (end[1] == ',');
    }
    TEST_ASSERT_EQUAL_CHAR(']', *p);
    p += 1 + (p[1] == ',');
    memmove(at, p, strlen(p) + 1);
}

static void test_hello_and_deck_have_the_same_values(void)
{
    db_device_info_t info;
    plus(&info);
    static uint8_t buf[4096];
    char want_targets[8][256];
    char got_targets[16][256];
    int nw = 0;
    int ng = 0;
    const char *names[] = {"hello_board", "hello_board_pairing", "deck_added"};
    for (int k = 0; k < 3; k++) {
        load(names[k]);
        db_cbor_t c;
        db_cbor_begin(&c, buf + DB_PROTO_HDR, sizeof(buf) - DB_PROTO_HDR);
        if (k < 2) {
            db_proto_hdr(buf, DB_MSG_HELLO, DB_PROTO_BOARD);
            db_proto_hello(&c, "1.2.0", "DB80F1B2D68B", "Desk", k == 1, 6 << 20, 1024);
            db_proto_deck(&c, NULL, 0, &info);
            db_cbor_close(&c);
            db_cbor_close(&c);
        } else {
            db_proto_hdr(buf, DB_MSG_DECK_ADDED, 1);
            db_proto_deck(&c, NULL, 1, &info);
        }
        size_t n = db_cbor_end(&c);
        TEST_ASSERT_NOT_EQUAL(0, n);
        TEST_ASSERT_EQUAL_HEX8_ARRAY(vec, buf, DB_PROTO_HDR);
        char *want = canon_of(vec + DB_PROTO_HDR, vec_len - DB_PROTO_HDR);
        char *got = canon_of(buf + DB_PROTO_HDR, n);
        split_targets(want, want_targets, &nw);
        split_targets(got, got_targets, &ng);
        if (k == 2) {
            /* the vector's body says deck 0 under a deck 1 header; the board always sends one number */
            char *d = strstr(want, "\"deck\":0");
            TEST_ASSERT_NOT_NULL(d);
            d[7] = '1';
        }
        TEST_ASSERT_EQUAL_STRING(want, got);
        TEST_ASSERT_EQUAL_INT(9, ng); /* 8 keys and the strip */
        TEST_ASSERT_EQUAL_STRING(want_targets[0], got_targets[0]);
        TEST_ASSERT_EQUAL_STRING(want_targets[1], got_targets[8]);
        free(want);
        free(got);
    }
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_server_messages_decode);
    RUN_TEST(test_board_messages_are_byte_identical);
    RUN_TEST(test_board_cbor_has_the_same_values);
    RUN_TEST(test_hello_and_deck_have_the_same_values);
    return UNITY_END();
}
