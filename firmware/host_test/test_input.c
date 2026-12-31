#include "input.h"
#include "unity.h"

#include <arpa/inet.h>
#include <stdio.h>
#include <string.h>

/* A Stream Deck + as far as input goes */
static const db_device_info_t plus = {
    .key_count = 8, .encoder_count = 4, .touch_count = 1, .touch = {{.rect = {0, 380, 800, 100}}}};
static input_t in;
static char err[96];

void setUp(void)
{
}

void tearDown(void)
{
}

static const char *parse(const char *body)
{
    cJSON *root = cJSON_Parse(body);
    TEST_ASSERT_NOT_NULL_MESSAGE(root, body);
    const char *why = input_parse(root, &plus, &in, err, sizeof(err));
    cJSON_Delete(root);
    return why;
}

static void test_input_stays_on_the_board_unless_it_names_a_side(void)
{
    TEST_ASSERT_NULL(parse("{\"key\":3}"));
    TEST_ASSERT_EQUAL(DB_TO_BOARD, in.to);
    TEST_ASSERT_EQUAL(DB_INPUT_KEY_DOWN, in.ev.kind);
    TEST_ASSERT_EQUAL(DB_INPUT_KEY_UP, in.then.kind);
    TEST_ASSERT_EQUAL(0, in.count);
    TEST_ASSERT_EQUAL_STRING("real is gone: use to and host", parse("{\"key\":3,\"real\":true}"));
    TEST_ASSERT_EQUAL(DB_TO_BOARD, in.to);
    TEST_ASSERT_NULL(parse("{\"key\":3,\"to\":\"board\"}"));
    TEST_ASSERT_EQUAL(DB_TO_BOARD, in.to);
    TEST_ASSERT_NULL(parse("{\"key\":3,\"to\":\"matter\"}"));
    TEST_ASSERT_EQUAL(DB_TO_MATTER, in.to);
    TEST_ASSERT_NULL(parse("{\"key\":3,\"to\":\"app\"}"));
    TEST_ASSERT_EQUAL(DB_TO_APP, in.to);
    TEST_ASSERT_NULL(parse("{\"key\":3,\"to\":\"all\"}"));
    TEST_ASSERT_EQUAL(DB_TO_ALL, in.to);
    for (int i = 0; i < 4; i++) {
        static const char *const bad[] = {"\"App\"", "true", "null", "\"\""};
        char body[64];
        snprintf(body, sizeof(body), "{\"key\":3,\"to\":%s}", bad[i]);
        TEST_ASSERT_EQUAL_STRING("to: board, matter, app or all", parse(body));
    }
}

static void test_a_host_binds_only_what_goes_to_an_app(void)
{
    TEST_ASSERT_NULL(parse("{\"key\":3,\"to\":\"app\",\"host\":\"192.0.2.1\"}"));
    TEST_ASSERT_EQUAL_UINT32(inet_addr("192.0.2.1"), in.only_ip);
    TEST_ASSERT_NULL(parse("{\"key\":3,\"to\":\"app\"}"));
    TEST_ASSERT_EQUAL_UINT32(0, in.only_ip);
    TEST_ASSERT_NOT_NULL(parse("{\"key\":3,\"host\":\"192.0.2.1\"}"));
    TEST_ASSERT_NOT_NULL(parse("{\"key\":3,\"to\":\"matter\",\"host\":\"192.0.2.1\"}"));
    TEST_ASSERT_NOT_NULL(parse("{\"key\":3,\"to\":\"app\",\"host\":\"studio.lan\"}"));
    TEST_ASSERT_NOT_NULL(parse("{\"key\":3,\"to\":\"app\",\"host\":\"0.0.0.0\"}"));
    TEST_ASSERT_NOT_NULL(parse("{\"key\":3,\"to\":\"app\",\"host\":true}"));
}

static void test_a_pin_digit_goes_to_an_app(void)
{
    TEST_ASSERT_NULL(parse("{\"pin\":4,\"to\":\"app\"}"));
    TEST_ASSERT_EQUAL(4, in.pin);
    TEST_ASSERT_NOT_NULL(parse("{\"pin\":4}"));
    TEST_ASSERT_NOT_NULL(parse("{\"pin\":4,\"to\":\"matter\"}"));
    TEST_ASSERT_NOT_NULL(parse("{\"pin\":10,\"to\":\"app\"}"));
    TEST_ASSERT_NOT_NULL(parse("{\"pin\":1.5,\"to\":\"app\"}"));
    TEST_ASSERT_NOT_NULL(parse("{\"pin\":\"4\",\"to\":\"app\"}"));
}

static void test_steps_take_keys_dials_and_the_strip(void)
{
    TEST_ASSERT_NULL(parse("{\"to\":\"matter\",\"steps\":["
                           "{\"key\":2,\"hold_ms\":700,\"wait_ms\":300,\"repeat\":4,\"every_ms\":1000},"
                           "{\"dial\":1,\"ticks\":-3},{\"dial\":3,\"press\":true},"
                           "{\"strip\":\"tap\",\"x\":10,\"y\":400},"
                           "{\"strip\":\"swipe\",\"x\":700,\"y\":400,\"x2\":100,\"y2\":410}]}"));
    TEST_ASSERT_EQUAL(DB_TO_MATTER, in.to);
    TEST_ASSERT_EQUAL(5, in.count);
    const db_step_t *s = in.step;
    TEST_ASSERT_EQUAL(DB_INPUT_KEY_DOWN, s[0].ev.kind);
    TEST_ASSERT_EQUAL(2, s[0].ev.index);
    TEST_ASSERT_EQUAL(700, s[0].hold_ms);
    TEST_ASSERT_EQUAL(300, s[0].wait_ms);
    TEST_ASSERT_EQUAL(4, s[0].repeat);
    TEST_ASSERT_EQUAL(1000, s[0].every_ms);
    TEST_ASSERT_EQUAL(DB_INPUT_ENCODER_TURN, s[1].ev.kind);
    TEST_ASSERT_EQUAL(-3, s[1].ev.value);
    TEST_ASSERT_EQUAL(1, s[1].repeat);
    TEST_ASSERT_EQUAL(0, s[1].hold_ms);
    TEST_ASSERT_EQUAL(DB_INPUT_ENCODER_DOWN, s[2].ev.kind);
    TEST_ASSERT_EQUAL(50, s[2].hold_ms);
    TEST_ASSERT_EQUAL(DB_INPUT_TOUCH_TAP, s[3].ev.kind);
    TEST_ASSERT_EQUAL(DB_INPUT_TOUCH_SWIPE, s[4].ev.kind);
    TEST_ASSERT_EQUAL(100, s[4].ev.x2);
    TEST_ASSERT_EQUAL(8, in.runs);
    TEST_ASSERT_EQUAL(3 * 1000 + 700 + 300 + 50, in.ms);
}

static void test_a_bad_step_is_named(void)
{
    static const struct {
        const char *step, *why;
    } bad[] = {
        {"{}", "step 1: key, dial or strip expected"},
        {"5", "step 1: key, dial or strip expected"},
        {"{\"key\":1,\"dial\":1,\"ticks\":1}", "step 1: key, dial or strip expected"},
        {"{\"key\":8}", "step 1: no such key"},
        {"{\"key\":-1}", "step 1: no such key"},
        {"{\"key\":\"1\"}", "step 1: no such key"},
        {"{\"dial\":4,\"press\":true}", "step 1: no such dial"},
        {"{\"dial\":1}", "step 1: dial: ticks or press: true expected"},
        {"{\"dial\":1,\"ticks\":1,\"press\":true}", "step 1: dial: ticks or press: true expected"},
        {"{\"dial\":1,\"ticks\":0}", "step 1: ticks: -127 to 127, not 0"},
        {"{\"dial\":1,\"ticks\":128}", "step 1: ticks: -127 to 127, not 0"},
        {"{\"strip\":\"tap\",\"x\":1,\"y\":1}",
         "step 1: x and y (and x2, y2 for a swipe) must lie on the touch strip"},
        {"{\"strip\":true,\"x\":1,\"y\":400}", "step 1: tap, long or swipe expected"},
        {"{\"key\":1,\"hold_ms\":10001}", "step 1: hold_ms: 0 to 10000"},
        {"{\"key\":1,\"hold_ms\":-1}", "step 1: hold_ms: 0 to 10000"},
        {"{\"key\":1,\"wait_ms\":60001}", "step 1: wait_ms and every_ms: 0 to 60000"},
        {"{\"key\":1,\"wait_ms\":4294967396}", "step 1: wait_ms and every_ms: 0 to 60000"},
        {"{\"key\":1,\"repeat\":0}", "step 1: repeat: 1 to 500"},
        {"{\"key\":1,\"repeat\":501}", "step 1: repeat: 1 to 500"},
        {"{\"key\":1,\"repeat\":2}", "repeat needs every_ms, longer than hold_ms"},
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        char body[160];
        snprintf(body, sizeof(body), "{\"steps\":[{\"key\":0},%s]}", bad[i].step);
        TEST_ASSERT_EQUAL_STRING_MESSAGE(bad[i].why, parse(body), body);
    }
}

static void test_the_number_of_steps_is_limited(void)
{
    char body[1024] = "{\"steps\":[{\"key\":0}";
    for (int i = 1; i < DB_STEPS_MAX; i++) {
        strcat(body, ",{\"key\":0}");
    }
    size_t n = strlen(body);
    strcpy(body + n, "]}");
    TEST_ASSERT_NULL(parse(body));
    TEST_ASSERT_EQUAL(DB_STEPS_MAX, in.count);
    strcpy(body + n, ",{\"key\":0}]}");
    TEST_ASSERT_EQUAL_STRING("steps: a list of 1 to 32 steps", parse(body));
    TEST_ASSERT_NOT_NULL(parse("{\"steps\":[]}"));
    TEST_ASSERT_NOT_NULL(parse("{\"steps\":{\"key\":1}}"));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_input_stays_on_the_board_unless_it_names_a_side);
    RUN_TEST(test_a_host_binds_only_what_goes_to_an_app);
    RUN_TEST(test_a_pin_digit_goes_to_an_app);
    RUN_TEST(test_steps_take_keys_dials_and_the_strip);
    RUN_TEST(test_a_bad_step_is_named);
    RUN_TEST(test_the_number_of_steps_is_limited);
    return UNITY_END();
}
