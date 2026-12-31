#include "input.h"

#include <stdio.h>
#include <string.h>

#include <arpa/inet.h>

static int json_int(const cJSON *root, const char *key, int fallback)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(root, key);
    return cJSON_IsNumber(v) ? v->valueint : fallback;
}

static bool in_touch_area(const db_device_info_t *dev, int x, int y)
{
    for (uint8_t t = 0; t < dev->touch_count; t++) {
        db_rect_t r = dev->touch[t].rect;
        if (x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h) {
            return true;
        }
    }
    return false;
}

static const char *parse_touch(const cJSON *root, const char *kind, const db_device_info_t *dev,
                               db_input_t *ev)
{
    db_input_kind_t k = strcmp(kind, "tap") == 0     ? DB_INPUT_TOUCH_TAP
                        : strcmp(kind, "long") == 0  ? DB_INPUT_TOUCH_LONG
                        : strcmp(kind, "swipe") == 0 ? DB_INPUT_TOUCH_SWIPE
                                                     : 0;
    if (!k) {
        return "tap, long or swipe expected";
    }
    int x = json_int(root, "x", -1);
    int y = json_int(root, "y", -1);
    int x2 = json_int(root, "x2", -1);
    int y2 = json_int(root, "y2", -1);
    if (!in_touch_area(dev, x, y) || (k == DB_INPUT_TOUCH_SWIPE && !in_touch_area(dev, x2, y2))) {
        return "x and y (and x2, y2 for a swipe) must lie on the touch strip";
    }
    *ev = (db_input_t){.kind = k, .x = (uint16_t)x, .y = (uint16_t)y};
    if (k == DB_INPUT_TOUCH_SWIPE) {
        ev->x2 = (uint16_t)x2;
        ev->y2 = (uint16_t)y2;
    }
    return NULL;
}

/* One input: fills `ev` (and `then` for a press: down, then up). Returns an error text or NULL. */
static const char *read_input(const cJSON *root, const db_device_info_t *dev, db_input_t *ev,
                              db_input_t *then)
{
    const cJSON *touch = cJSON_GetObjectItemCaseSensitive(root, "touch");
    if (cJSON_IsString(touch)) {
        return parse_touch(root, touch->valuestring, dev, ev);
    }
    const cJSON *action = cJSON_GetObjectItemCaseSensitive(root, "action");
    const char *a = cJSON_IsString(action) ? action->valuestring : "press";
    bool key = cJSON_GetObjectItemCaseSensitive(root, "key") != NULL;
    if (!key && !cJSON_GetObjectItemCaseSensitive(root, "encoder")) {
        return "key, encoder or touch expected";
    }
    int index = json_int(root, key ? "key" : "encoder", -1);
    if (index < 0 || index >= (key ? dev->key_count : dev->encoder_count)) {
        return key ? "no such key" : "no such encoder";
    }
    db_input_kind_t down = key ? DB_INPUT_KEY_DOWN : DB_INPUT_ENCODER_DOWN;
    *ev = (db_input_t){.kind = down, .index = (uint8_t)index};
    if (strcmp(a, "turn") == 0 && !key) {
        int ticks = json_int(root, "ticks", 0);
        if (ticks == 0 || ticks < -127 || ticks > 127) {
            return "ticks: -127 to 127, not 0";
        }
        ev->kind = DB_INPUT_ENCODER_TURN;
        ev->value = (int16_t)ticks;
    } else if (strcmp(a, "up") == 0) {
        ev->kind = (db_input_kind_t)(down + 1);
    } else if (strcmp(a, "press") == 0) {
        *then = (db_input_t){.kind = (db_input_kind_t)(down + 1), .index = (uint8_t)index};
    } else if (strcmp(a, "down") != 0) {
        return key ? "action: press, down or up expected" : "action: press, down, up or turn expected";
    }
    return NULL;
}

/* `key` as a whole number from `min` to `max`, `fallback` when it is not there. False: another value. */
static bool number(const cJSON *o, const char *key, uint32_t min, uint32_t max, uint32_t fallback,
                   uint32_t *out)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, key);
    *out = v ? (uint32_t)v->valueint : fallback;
    return !v || (cJSON_IsNumber(v) && v->valuedouble == v->valueint && v->valueint >= (int)min &&
                  v->valueint <= (int)max);
}

static bool has(const cJSON *o, const char *key)
{
    return cJSON_GetObjectItemCaseSensitive(o, key) != NULL;
}

static const char *read_step(const cJSON *o, const db_device_info_t *dev, db_step_t *s)
{
    const cJSON *strip = cJSON_GetObjectItemCaseSensitive(o, "strip");
    bool key = has(o, "key");
    bool dial = has(o, "dial");
    if (key + dial + (strip != NULL) != 1) {
        return "key, dial or strip expected";
    }
    if (!number(o, "wait_ms", 0, DB_STEP_WAIT_MAX, 0, &s->wait_ms) ||
        !number(o, "every_ms", 0, DB_STEP_WAIT_MAX, 0, &s->every_ms)) {
        return "wait_ms and every_ms: 0 to 60000";
    }
    if (!number(o, "repeat", 1, DB_STEPS_RUNS_MAX, 1, &s->repeat)) {
        return "repeat: 1 to 500";
    }
    s->hold_ms = 0;
    if (strip) {
        return parse_touch(o, cJSON_IsString(strip) ? strip->valuestring : "", dev, &s->ev);
    }
    uint32_t index;
    if (!number(o, key ? "key" : "dial", 0, (key ? dev->key_count : dev->encoder_count) - 1U, 0, &index)) {
        return key ? "no such key" : "no such dial";
    }
    bool turn = dial && has(o, "ticks");
    if (dial && turn == cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(o, "press"))) {
        return "dial: ticks or press: true expected";
    }
    s->ev = (db_input_t){.kind = key ? DB_INPUT_KEY_DOWN : DB_INPUT_ENCODER_DOWN, .index = (uint8_t)index};
    if (turn) {
        int ticks = json_int(o, "ticks", 0);
        s->ev.kind = DB_INPUT_ENCODER_TURN;
        s->ev.value = (int16_t)ticks;
        return ticks == 0 || ticks < -127 || ticks > 127 ? "ticks: -127 to 127, not 0" : NULL;
    }
    return number(o, "hold_ms", 0, DB_STEP_HOLD_MAX, 50, &s->hold_ms) ? NULL : "hold_ms: 0 to 10000";
}

static const char *read_steps(const cJSON *steps, const db_device_info_t *dev, input_t *in, char *err,
                              size_t cap)
{
    int n = cJSON_IsArray(steps) ? cJSON_GetArraySize(steps) : 0;
    if (n < 1 || n > DB_STEPS_MAX) {
        return "steps: a list of 1 to 32 steps";
    }
    const cJSON *o;
    cJSON_ArrayForEach(o, steps)
    {
        const char *why = read_step(o, dev, &in->step[in->count++]);
        if (why) {
            snprintf(err, cap, "step %d: %s", in->count - 1, why);
            return err;
        }
    }
    return db_steps_check(in->step, n, &in->runs, &in->ms);
}

const char *input_parse(const cJSON *root, const db_device_info_t *dev, input_t *in, char *err, size_t cap)
{
    static const char *const names[] = {
        [DB_TO_BOARD] = "board", [DB_TO_MATTER] = "matter", [DB_TO_APP] = "app", [DB_TO_ALL] = "all"};
    const cJSON *to = cJSON_GetObjectItemCaseSensitive(root, "to");
    const cJSON *host = cJSON_GetObjectItemCaseSensitive(root, "host");
    const cJSON *steps = cJSON_GetObjectItemCaseSensitive(root, "steps");
    int t = 0;
    while (to && t <= DB_TO_ALL && (!cJSON_IsString(to) || strcmp(to->valuestring, names[t]) != 0)) {
        t++;
    }
    if (has(root, "real")) { /* a page or script from before "to": its press would go nowhere unseen */
        return "real is gone: use to and host";
    }
    if (t > DB_TO_ALL) {
        return "to: board, matter, app or all";
    }
    *in = (input_t){.to = (db_to_t)t, .pin = -1};
    if (host) {
        in->only_ip = cJSON_IsString(host) ? inet_addr(host->valuestring) : 0;
        if (!in->only_ip || in->only_ip == INADDR_NONE || !db_to_reaches(in->to, DB_TO_APP)) {
            return "host: the IPv4 address of the host that draws, with to app or all";
        }
    }
    if (has(root, "pin")) {
        uint32_t digit;
        if (!number(root, "pin", 0, 9, 0, &digit)) {
            return "pin: a digit 0 to 9";
        }
        in->pin = (int)digit;
        return db_to_reaches(in->to, DB_TO_APP) ? NULL : "pin needs to app or all";
    }
    return steps ? read_steps(steps, dev, in, err, cap) : read_input(root, dev, &in->ev, &in->then);
}
