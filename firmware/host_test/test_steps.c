#include "db_lines.h"
#include "db_steps.h"
#include "unity.h"

#include <string.h>

/* A host that logs what it gets; the clock jumps to when the sequence wants to go on. */
static struct {
    db_input_t ev;
    int64_t at;
} got[1100];
static int count;
static int held[64]; /* per key and, from 32, per dial */
static db_send_t answer;
static int answers; /* `answer` for so many sends, then OK */
static int64_t now;
static db_steps_t q;
static db_run_t runs[DB_STEPS_RUNS_MAX];
static char json[200000];

static db_send_t host(const db_input_t *ev, void *arg)
{
    (void)arg;
    if (answers) {
        answers--;
        return answer;
    }
    got[count].ev = *ev;
    got[count++].at = now;
    int slot = ev->index + (ev->kind >= DB_INPUT_ENCODER_DOWN ? 32 : 0);
    if (ev->kind == DB_INPUT_KEY_DOWN || ev->kind == DB_INPUT_ENCODER_DOWN) {
        TEST_ASSERT_EQUAL_MESSAGE(0, held[slot]++, "pressed while held");
    } else if (ev->kind == DB_INPUT_KEY_UP || ev->kind == DB_INPUT_ENCODER_UP) {
        TEST_ASSERT_EQUAL_MESSAGE(1, held[slot]--, "let go without a press");
    }
    return DB_SEND_OK;
}

void setUp(void)
{
    count = 0;
    answers = 0;
    memset(held, 0, sizeof(held));
    now = 5000000;
    q = (db_steps_t){0};
}

void tearDown(void)
{
    for (int i = 0; i < 64; i++) {
        TEST_ASSERT_EQUAL_MESSAGE(0, held[i], "a key or dial stayed held");
    }
}

static void add(db_step_t s)
{
    s.repeat = s.repeat ? s.repeat : 1;
    q.step[q.count++] = s;
}

static db_input_t key(int index)
{
    return (db_input_t){.kind = DB_INPUT_KEY_DOWN, .index = (uint8_t)index};
}

static void begin(void)
{
    q.due = now;
    db_run_begin(runs, 1, now);
}

/* Until it ends or `until`; each call comes `late` µs after the time it asked for. */
static bool play(int64_t until, int64_t late)
{
    int64_t next = now;
    while (now < until) {
        if (!db_steps_tick(&q, now, host, NULL, &next)) {
            return false;
        }
        now = next > now ? next + late : now;
    }
    return true;
}

static void expect(int i, db_input_kind_t kind, int index, int ms)
{
    TEST_ASSERT_EQUAL(kind, got[i].ev.kind);
    TEST_ASSERT_EQUAL(index, got[i].ev.index);
    TEST_ASSERT_EQUAL_INT64(ms, (got[i].at - 5000000) / 1000);
}

static const char *result(void)
{
    db_json_t j;
    db_json_begin(&j, json, sizeof(json));
    db_json_obj_open(&j, NULL);
    db_run_json(&j);
    db_json_obj_close(&j);
    TEST_ASSERT_TRUE(db_json_end(&j) > 0);
    return json;
}

static void test_a_side_gets_only_what_is_sent_to_it(void)
{
    TEST_ASSERT_TRUE(db_to_reaches(DB_TO_BOARD, DB_TO_BOARD));
    TEST_ASSERT_FALSE(db_to_reaches(DB_TO_BOARD, DB_TO_APP));
    TEST_ASSERT_FALSE(db_to_reaches(DB_TO_BOARD, DB_TO_MATTER));
    TEST_ASSERT_TRUE(db_to_reaches(DB_TO_APP, DB_TO_APP));
    TEST_ASSERT_FALSE(db_to_reaches(DB_TO_APP, DB_TO_MATTER));
    TEST_ASSERT_TRUE(db_to_reaches(DB_TO_MATTER, DB_TO_MATTER));
    TEST_ASSERT_FALSE(db_to_reaches(DB_TO_MATTER, DB_TO_APP));
    TEST_ASSERT_TRUE(db_to_reaches(DB_TO_ALL, DB_TO_APP));
    TEST_ASSERT_TRUE(db_to_reaches(DB_TO_ALL, DB_TO_MATTER));
}

static void test_steps_play_in_order_on_time(void)
{
    add((db_step_t){.ev = key(3), .hold_ms = 80, .wait_ms = 200});
    add((db_step_t){.ev = {.kind = DB_INPUT_ENCODER_TURN, .index = 1, .value = -2}, .wait_ms = 20});
    add((db_step_t){.ev = {.kind = DB_INPUT_ENCODER_DOWN, .index = 1}, .hold_ms = 700});
    begin();
    TEST_ASSERT_FALSE(play(INT64_MAX, 0));
    TEST_ASSERT_EQUAL(5, count);
    expect(0, DB_INPUT_KEY_DOWN, 3, 0);
    expect(1, DB_INPUT_KEY_UP, 3, 80);
    expect(2, DB_INPUT_ENCODER_TURN, 1, 280);
    TEST_ASSERT_EQUAL(-2, got[2].ev.value);
    expect(3, DB_INPUT_ENCODER_DOWN, 1, 300);
    expect(4, DB_INPUT_ENCODER_UP, 1, 1000);
}

static void test_repeats_keep_their_rhythm_when_each_wait_is_late(void)
{
    add((db_step_t){.ev = key(0), .hold_ms = 50, .repeat = 100, .every_ms = 200, .wait_ms = 100});
    add((db_step_t){.ev = key(1), .hold_ms = 0});
    begin();
    TEST_ASSERT_FALSE(play(INT64_MAX, 3000));
    TEST_ASSERT_EQUAL(202, count);
    expect(198, DB_INPUT_KEY_DOWN, 0, 99 * 200 + 3);
    expect(200, DB_INPUT_KEY_DOWN, 1, 99 * 200 + 50 + 100 + 3);
    TEST_ASSERT_EQUAL(101, db_run_count());
}

static void test_a_late_press_is_still_held_as_long(void)
{
    add((db_step_t){.ev = key(0), .hold_ms = 50, .repeat = 2, .every_ms = 60});
    begin();
    now += 40000;
    TEST_ASSERT_FALSE(play(INT64_MAX, 0));
    expect(0, DB_INPUT_KEY_DOWN, 0, 40);
    expect(1, DB_INPUT_KEY_UP, 0, 90);
    expect(2, DB_INPUT_KEY_DOWN, 0, 90);
    expect(3, DB_INPUT_KEY_UP, 0, 140);
}

static void test_a_stop_lets_the_key_go_at_once(void)
{
    add((db_step_t){.ev = key(2), .hold_ms = 5000, .repeat = 3, .every_ms = 6000});
    begin();
    TEST_ASSERT_TRUE(play(now + 1000, 0));
    now = 5100000;
    q.stop = true;
    TEST_ASSERT_FALSE(play(INT64_MAX, 0));
    TEST_ASSERT_EQUAL(2, count);
    expect(1, DB_INPUT_KEY_UP, 2, 100);
}

static void test_a_release_is_sent_until_it_is_taken(void)
{
    add((db_step_t){.ev = key(2), .hold_ms = 50});
    begin();
    TEST_ASSERT_TRUE(play(now + 1, 0));
    answer = DB_SEND_BUSY;
    answers = 30;
    q.stop = true;
    TEST_ASSERT_FALSE(play(INT64_MAX, 0));
    expect(1, DB_INPUT_KEY_UP, 2, 50 + 30 * 20);
}

static void test_a_press_that_was_not_taken_needs_no_release(void)
{
    add((db_step_t){.ev = key(2), .hold_ms = 50, .repeat = 2, .every_ms = 100});
    begin();
    answer = DB_SEND_BUSY;
    answers = 1;
    TEST_ASSERT_FALSE(play(INT64_MAX, 0));
    TEST_ASSERT_EQUAL(2, count);
    TEST_ASSERT_EQUAL_STRING("input queue full", runs[0].error);
    TEST_ASSERT_NULL(runs[1].error);
}

static void test_a_deck_that_is_gone_ends_the_sequence(void)
{
    add((db_step_t){.ev = key(2), .hold_ms = 50, .repeat = 5, .every_ms = 100});
    begin();
    TEST_ASSERT_TRUE(play(now + 1, 0));
    answer = DB_SEND_GONE;
    answers = 1;
    TEST_ASSERT_FALSE(play(INT64_MAX, 0));
    TEST_ASSERT_EQUAL(1, count);
    TEST_ASSERT_TRUE(q.stop);
    held[2] = 0; /* it went with the deck */
}

static void test_the_limits_are_checked_before_the_start(void)
{
    uint32_t n, ms;
    db_step_t s[DB_STEPS_MAX] = {{.ev = key(0), .hold_ms = 50, .repeat = 500, .every_ms = 599, .wait_ms = 9}};
    TEST_ASSERT_NULL(db_steps_check(s, 1, &n, &ms));
    TEST_ASSERT_EQUAL(500, n);
    TEST_ASSERT_EQUAL(499 * 599 + 50 + 9, ms);
    s[1] = (db_step_t){.ev = key(0), .repeat = 1};
    TEST_ASSERT_EQUAL_STRING("more than 500 inputs, repeats included", db_steps_check(s, 2, &n, &ms));
    s[0].every_ms = 602;
    TEST_ASSERT_EQUAL_STRING("longer than 300 s", db_steps_check(s, 1, &n, &ms));
    s[0].every_ms = 50;
    TEST_ASSERT_EQUAL_STRING("repeat needs every_ms, longer than hold_ms", db_steps_check(s, 1, &n, &ms));
    for (int i = 0; i < DB_STEPS_MAX; i++) { /* the largest values do not wrap around */
        s[i] = (db_step_t){.repeat = 500, .every_ms = 60000, .hold_ms = 10000, .wait_ms = 60000};
    }
    TEST_ASSERT_NOT_NULL(db_steps_check(s, DB_STEPS_MAX, &n, &ms));
}

static void test_pictures_belong_to_the_input_before_them(void)
{
    begin();
    db_run_image(1, now); /* none started */
    db_run_start(0, 0, now);
    db_run_image(1, now + 40000);
    db_run_image(0, now + 50000); /* another deck */
    db_run_image(1, now + 90000);
    db_run_start(0, 1, now + 100000);
    db_run_image(1, now + 130000);
    db_run_end();
    db_run_image(1, now + 200000);
    TEST_ASSERT_EQUAL_STRING(
        "{\"runs\":[{\"step\":0,\"n\":0,\"sent_ms\":0,\"first_image_ms\":40,"
        "\"last_image_ms\":90,\"images\":2},"
        "{\"step\":0,\"n\":1,\"sent_ms\":100,\"first_image_ms\":130,\"last_image_ms\":130,"
        "\"images\":1}]}",
        result());
}

static void test_a_controllers_answer_lands_on_the_press_it_is_for(void)
{
    begin();
    uint32_t a = db_run_start(0, 0, now);
    db_run_emitted(a, 7);
    db_run_confirmed(7, now + 5000); /* it has the events before */
    TEST_ASSERT_EQUAL(-1, runs[0].acked);
    uint32_t b = db_run_start(0, 1, now + 10000);
    db_run_emitted(a, 8); /* its release */
    db_run_emitted(b, 9);
    db_run_confirmed(9, now + 20000);
    TEST_ASSERT_EQUAL(-1, runs[1].acked);
    db_run_end();
    db_run_confirmed(10, now + 30000); /* after the end it still counts */
    db_run_confirmed(10, now + 40000); /* another controller */
    TEST_ASSERT_EQUAL(20, runs[0].acked);
    TEST_ASSERT_EQUAL(30, runs[1].acked);
}

static void test_an_ended_subscription_is_an_error_and_no_answer(void)
{
    begin();
    db_run_emitted(db_run_start(0, 0, now), 7);
    db_run_lost("gone");
    db_run_confirmed(8, now + 1000);
    TEST_ASSERT_EQUAL_STRING(
        "{\"runs\":[{\"step\":0,\"n\":0,\"sent_ms\":0,\"images\":0,\"error\":\"gone\"}]}", result());
}

static void test_a_late_report_stays_out_of_the_next_sequence(void)
{
    begin();
    uint32_t old = db_run_start(0, 0, now);
    begin();
    db_run_start(0, 0, now);
    db_run_error(old, "late");
    db_run_emitted(old, 7);
    db_run_error(0, "at the deck");
    TEST_ASSERT_NULL(runs[0].error);
    TEST_ASSERT_EQUAL(0, runs[0].confirm);
}

static void test_the_log_keeps_the_lines_with_the_text(void)
{
    char log[] = "I (1) link: up\nI (2) matter: on\n\nE (3) matter: lost\nI (4) deck";
    size_t n = db_lines_match(log, strlen(log), "matter");
    TEST_ASSERT_EQUAL_STRING_LEN("I (2) matter: on\nE (3) matter: lost\n", log, n);
    TEST_ASSERT_EQUAL(36, n);
    char last[] = "a\nb cut";
    TEST_ASSERT_EQUAL(5, db_lines_match(last, 7, "cut"));
    TEST_ASSERT_EQUAL_STRING_LEN("b cut", last, 5);
    TEST_ASSERT_EQUAL(0, db_lines_match(last, 0, "a"));
    char split[] = "matt\ner\n";
    TEST_ASSERT_EQUAL(0, db_lines_match(split, 8, "matter"));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_a_side_gets_only_what_is_sent_to_it);
    RUN_TEST(test_steps_play_in_order_on_time);
    RUN_TEST(test_repeats_keep_their_rhythm_when_each_wait_is_late);
    RUN_TEST(test_a_late_press_is_still_held_as_long);
    RUN_TEST(test_a_stop_lets_the_key_go_at_once);
    RUN_TEST(test_a_release_is_sent_until_it_is_taken);
    RUN_TEST(test_a_press_that_was_not_taken_needs_no_release);
    RUN_TEST(test_a_deck_that_is_gone_ends_the_sequence);
    RUN_TEST(test_the_limits_are_checked_before_the_start);
    RUN_TEST(test_pictures_belong_to_the_input_before_them);
    RUN_TEST(test_a_controllers_answer_lands_on_the_press_it_is_for);
    RUN_TEST(test_an_ended_subscription_is_an_error_and_no_answer);
    RUN_TEST(test_a_late_report_stays_out_of_the_next_sequence);
    RUN_TEST(test_the_log_keeps_the_lines_with_the_text);
    return UNITY_END();
}
