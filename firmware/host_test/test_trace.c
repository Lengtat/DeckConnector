#include <pthread.h>
#include <stdlib.h>

#include "db_trace.h"
#include "unity.h"

static _Thread_local int64_t now;

int64_t esp_timer_get_time(void)
{
    return now;
}

/* Event `seq`: its time and id are seq, so a record torn between two writes shows two numbers. */
static void put(uint32_t seq)
{
    now = seq;
    db_trace_put(DB_TP_BENCH, (uint8_t)(seq >> 16), seq, (uint16_t)seq);
}

static void check(const db_trace_ev_t *e, uint32_t seq)
{
    TEST_ASSERT_EQUAL_UINT32(seq, e->id);
    TEST_ASSERT_EQUAL_UINT64(seq, e->t_us);
    TEST_ASSERT_EQUAL_UINT16((uint16_t)seq, e->aux);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)(seq >> 16), e->deck);
}

/* Everything kept, as GET /api/trace?events reads it; returns how many and checks they are in order. */
static uint32_t read_all(uint32_t *first)
{
    static db_trace_ev_t buf[256];
    uint32_t end = db_trace_written();
    uint32_t at = end > DB_TRACE_EVENTS ? end - DB_TRACE_EVENTS : 0;
    uint32_t got = 0;
    int64_t last = -1;
    while (at < end) {
        size_t n = db_trace_copy(&at, end, buf, 256);
        for (size_t i = 0; i < n; i++) {
            check(&buf[i], buf[i].id);
            TEST_ASSERT_GREATER_THAN_INT64(last, (int64_t)buf[i].id);
            TEST_ASSERT_LESS_THAN_UINT32(end, buf[i].id);
            last = buf[i].id;
            if (!got++) {
                *first = buf[i].id;
            }
        }
    }
    return got;
}

void setUp(void)
{
    TEST_ASSERT_TRUE(db_trace_on());
}

void tearDown(void)
{
    db_trace_off();
}

void test_a_short_run_reads_back_whole(void)
{
    for (uint32_t i = 0; i < 1000; i++) {
        put(i);
    }
    uint32_t first = 99;
    TEST_ASSERT_EQUAL_UINT32(1000, read_all(&first));
    TEST_ASSERT_EQUAL_UINT32(0, first);
}

void test_a_wrapped_ring_keeps_the_newest_oldest_first(void)
{
    for (uint32_t i = 0; i < DB_TRACE_EVENTS + 1234; i++) {
        put(i);
    }
    uint32_t first = 0;
    TEST_ASSERT_EQUAL_UINT32(DB_TRACE_EVENTS, read_all(&first));
    TEST_ASSERT_EQUAL_UINT32(1234, first);
}

void test_events_written_over_during_a_read_are_left_out(void)
{
    for (uint32_t i = 0; i < DB_TRACE_EVENTS; i++) {
        put(i);
    }
    uint32_t end = db_trace_written(), at = 0;
    for (uint32_t i = DB_TRACE_EVENTS; i < DB_TRACE_EVENTS + 300; i++) {
        put(i); /* overwrite events 0 to 299 after the read began */
    }
    static db_trace_ev_t buf[256];
    TEST_ASSERT_EQUAL_size_t(0, db_trace_copy(&at, end, buf, 256));
    TEST_ASSERT_EQUAL_size_t(212, db_trace_copy(&at, end, buf, 256));
    check(&buf[0], 300);
    TEST_ASSERT_EQUAL_UINT32(512, at);
}

void test_a_new_recording_ends_the_read(void)
{
    for (uint32_t i = 0; i < 100; i++) {
        put(i);
    }
    uint32_t end = db_trace_written(), at = 0;
    TEST_ASSERT_TRUE(db_trace_on());
    put(0);
    static db_trace_ev_t buf[256];
    TEST_ASSERT_EQUAL_size_t(0, db_trace_copy(&at, end, buf, 256));
    TEST_ASSERT_EQUAL_UINT32(end, at);
}

static volatile int writing;

static void *writer(void *arg)
{
    for (uint32_t i = 0; writing; i++) {
        put(i);
    }
    return arg;
}

void test_a_read_while_recording_has_no_torn_or_newer_events(void)
{
    pthread_t t;
    writing = 1;
    TEST_ASSERT_EQUAL_INT(0, pthread_create(&t, NULL, writer, NULL));
    while (db_trace_written() < 3 * DB_TRACE_EVENTS) {
    }
    uint32_t first;
    for (int run = 0; run < 20; run++) {
        read_all(&first);
    }
    writing = 0;
    pthread_join(t, NULL);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_a_short_run_reads_back_whole);
    RUN_TEST(test_a_wrapped_ring_keeps_the_newest_oldest_first);
    RUN_TEST(test_events_written_over_during_a_read_are_left_out);
    RUN_TEST(test_a_new_recording_ends_the_read);
    RUN_TEST(test_a_read_while_recording_has_no_torn_or_newer_events);
    return UNITY_END();
}
