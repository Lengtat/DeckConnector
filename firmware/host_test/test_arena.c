#include <stdlib.h>
#include <string.h>

#include "db_arena.h"
#include "unity.h"

#define SIZE  (1u << 20)
#define SLOTS 128

static uint8_t base[SIZE];
static db_span_t spans[SLOTS];
static uint16_t order[SLOTS];
static db_arena_t a;
static uint8_t mark[SLOTS];

void setUp(void)
{
    a = (db_arena_t){.base = base, .size = SIZE, .spans = spans, .order = order, .count = SLOTS};
    db_arena_clear(&a);
    srand(1);
}

void tearDown(void)
{
}

/* Every image still holds its own bytes and none overlaps another. */
static void check(void)
{
    static uint8_t owner[SIZE];
    memset(owner, 0xff, sizeof(owner));
    for (uint16_t i = 0; i < SLOTS; i++) {
        if (!spans[i].used) {
            continue;
        }
        TEST_ASSERT_LESS_OR_EQUAL_UINT32(a.top, spans[i].off + spans[i].len);
        for (uint32_t k = spans[i].off; k < spans[i].off + spans[i].len; k++) {
            TEST_ASSERT_EQUAL_HEX8(0xff, owner[k]);
            owner[k] = (uint8_t)i;
            TEST_ASSERT_EQUAL_HEX8(mark[i], base[k]);
        }
    }
}

/* The host's side, as Deck Assistant runs it: evict the least recently used images until the new one fits its
 * budget and a slot is free. Returns the bytes put. */
static uint64_t churn(uint32_t budget, int puts)
{
    uint16_t lru[SLOTS];
    int n = 0;
    uint32_t used = 0;
    uint64_t put = 0;
    for (int p = 0; p < puts; p++) {
        uint32_t len = rand() % 4 ? 2000 + rand() % 4000 : 12000 + rand() % 9000; /* keys and strips */
        while (n == SLOTS || used + len > budget) {
            uint16_t old = lru[0];
            memmove(lru, lru + 1, --n * sizeof(lru[0]));
            used -= spans[old].len;
            db_arena_free(&a, old);
        }
        uint16_t slot = 0;
        while (spans[slot].used) {
            slot++;
        }
        uint8_t *dst = db_arena_alloc(&a, slot, len);
        TEST_ASSERT_NOT_NULL(dst);
        mark[slot] = (uint8_t)p;
        memset(dst, mark[slot], len);
        lru[n++] = slot;
        used += len;
        put += len;
        if (p % 100 == 99) {
            check();
        }
    }
    check();
    return put;
}

static void test_a_host_within_three_quarters_rarely_moves_anything(void)
{
    uint64_t put = churn(SIZE / 4 * 3, 20000);
    TEST_ASSERT_LESS_THAN_UINT64(put / 100, a.moved);
}

static void test_a_full_arena_still_keeps_every_image(void)
{
    churn(SIZE, 3000);
    TEST_ASSERT_GREATER_THAN_UINT64(0, a.moved);
}

static void test_more_than_the_free_bytes_is_refused(void)
{
    TEST_ASSERT_NOT_NULL(db_arena_alloc(&a, 0, SIZE - 10));
    TEST_ASSERT_NULL(db_arena_alloc(&a, 1, 11));
    TEST_ASSERT_NOT_NULL(db_arena_alloc(&a, 1, 10));
}

static void test_a_zero_byte_image_is_refused(void)
{
    TEST_ASSERT_NULL(db_arena_alloc(&a, 0, 0));
}

static void test_a_slot_put_again_bigger_keeps_the_other_images(void)
{
    churn(SIZE, 3000);
    uint16_t top = 0;
    for (uint16_t i = 0; i < SLOTS; i++) {
        if (spans[i].used && spans[i].off + spans[i].len == a.top) {
            top = i;
        }
    }
    uint32_t len = spans[top].len * 2;
    db_arena_free(&a, top);
    while (len > a.size - a.used) {
        uint16_t i = 0;
        while (i == top || !spans[i].used) {
            i++;
        }
        db_arena_free(&a, i);
    }
    uint8_t *dst = db_arena_alloc(&a, top, len);
    TEST_ASSERT_NOT_NULL(dst);
    memset(dst, mark[top], len);
    check();
}

static void test_an_empty_arena_starts_at_the_bottom(void)
{
    db_arena_alloc(&a, 0, 100);
    db_arena_alloc(&a, 1, 100);
    db_arena_free(&a, 0);
    db_arena_free(&a, 1);
    TEST_ASSERT_EQUAL_UINT32(0, a.top);
    TEST_ASSERT_EQUAL_PTR(base, db_arena_alloc(&a, 2, 50));
}

static void test_a_hole_is_filled_before_anything_moves(void)
{
    for (uint16_t i = 0; i < 4; i++) {
        db_arena_alloc(&a, i, SIZE / 4);
    }
    db_arena_free(&a, 1);
    TEST_ASSERT_EQUAL_PTR(base + SIZE / 4, db_arena_alloc(&a, 1, 1000));
    TEST_ASSERT_EQUAL_UINT64(0, a.moved);
}

static void test_the_room_past_the_highest_image_is_used_again(void)
{
    db_arena_alloc(&a, 0, SIZE / 2);
    db_arena_alloc(&a, 1, SIZE / 16);
    db_arena_alloc(&a, 2, SIZE / 4);
    db_arena_alloc(&a, 3, SIZE - a.top);
    db_arena_free(&a, 1);
    db_arena_free(&a, 3);
    TEST_ASSERT_EQUAL_PTR(base + SIZE / 16 * 13, db_arena_alloc(&a, 3, SIZE / 8));
    TEST_ASSERT_EQUAL_UINT64(0, a.moved);
}

static void test_an_exact_hole_and_a_double_free(void)
{
    for (uint16_t i = 0; i < 4; i++) {
        db_arena_alloc(&a, i, SIZE / 4);
    }
    db_arena_free(&a, 1);
    db_arena_free(&a, 1);
    TEST_ASSERT_EQUAL_UINT32(SIZE / 4 * 3, a.used);
    TEST_ASSERT_EQUAL_PTR(base + SIZE / 4, db_arena_alloc(&a, 1, SIZE / 4));
    TEST_ASSERT_EQUAL_UINT64(0, a.moved);
}

static void test_a_cleared_arena_is_empty(void)
{
    db_arena_alloc(&a, 0, SIZE / 2);
    db_arena_clear(&a);
    TEST_ASSERT_EQUAL_PTR(base, db_arena_alloc(&a, 1, SIZE));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_a_host_within_three_quarters_rarely_moves_anything);
    RUN_TEST(test_a_full_arena_still_keeps_every_image);
    RUN_TEST(test_more_than_the_free_bytes_is_refused);
    RUN_TEST(test_a_zero_byte_image_is_refused);
    RUN_TEST(test_a_slot_put_again_bigger_keeps_the_other_images);
    RUN_TEST(test_an_empty_arena_starts_at_the_bottom);
    RUN_TEST(test_a_hole_is_filled_before_anything_moves);
    RUN_TEST(test_the_room_past_the_highest_image_is_used_again);
    RUN_TEST(test_an_exact_hole_and_a_double_free);
    RUN_TEST(test_a_cleared_arena_is_empty);
    return UNITY_END();
}
