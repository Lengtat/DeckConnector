#include "db_steps.h"

#include <stddef.h>

#define RETRY_US 20000

static bool is_press(const db_input_t *ev)
{
    return ev->kind == DB_INPUT_KEY_DOWN || ev->kind == DB_INPUT_ENCODER_DOWN;
}

const char *db_steps_check(const db_step_t *step, int count, uint32_t *runs, uint32_t *ms)
{
    *runs = 0;
    *ms = 0;
    for (int i = 0; i < count; i++) {
        const db_step_t *s = &step[i];
        if (s->repeat > 1 && s->every_ms <= s->hold_ms) {
            return "repeat needs every_ms, longer than hold_ms";
        }
        *runs += s->repeat;
        *ms += (s->repeat - 1) * s->every_ms + s->hold_ms + s->wait_ms;
        if (*runs > DB_STEPS_RUNS_MAX) {
            return "more than 500 inputs, repeats included";
        }
        if (*ms > DB_STEPS_MS_MAX) {
            return "longer than 300 s";
        }
    }
    return NULL;
}

bool db_steps_tick(db_steps_t *q, int64_t now, db_send_fn_t send, void *arg, int64_t *next)
{
    *next = now;
    bool stop = __atomic_load_n(&q->stop, __ATOMIC_RELAXED);
    if (q->held) {
        if (!stop && now < q->up_at) {
            *next = q->up_at;
            return true;
        }
        db_send_t sent = send(&q->up, arg);
        if (sent == DB_SEND_BUSY) {
            *next = now + RETRY_US;
            return true;
        }
        q->held = false; /* a deck that is gone holds nothing */
        if (sent == DB_SEND_GONE) {
            __atomic_store_n(&q->stop, true, __ATOMIC_RELAXED);
        }
        return true;
    }
    if (stop || q->at >= q->count) {
        return false;
    }
    if (now < q->due) {
        *next = q->due;
        return true;
    }
    const db_step_t *s = &q->step[q->at];
    uint32_t tag = db_run_start(q->at, q->n, now);
    db_send_t sent = send(&s->ev, arg);
    if (sent == DB_SEND_OK && is_press(&s->ev)) {
        q->held = true;
        q->up = (db_input_t){.kind = (db_input_kind_t)(s->ev.kind + 1), .index = s->ev.index};
        q->up_at = now + s->hold_ms * 1000LL;
    } else if (sent == DB_SEND_BUSY) {
        db_run_error(tag, "input queue full");
    } else if (sent == DB_SEND_GONE) {
        db_run_error(tag, "the deck is gone or locked, or Matter is off");
        __atomic_store_n(&q->stop, true, __ATOMIC_RELAXED);
    }
    if (++q->n < s->repeat) {
        q->due += s->every_ms * 1000LL;
    } else {
        q->due += (s->hold_ms + s->wait_ms) * 1000LL;
        q->n = 0;
        q->at++;
    }
    return true;
}

static struct {
    db_run_t *v;
    int deck;
    int64_t t0;
    uint32_t base;  /* the tag of the first run */
    uint32_t count; /* started */
    uint32_t tag;   /* the run going on; atomic */
    uint32_t waiting;
} r = {.base = 1};

static int32_t since_start(int64_t now)
{
    return (int32_t)((now - r.t0) / 1000);
}

static db_run_t *run_of(uint32_t tag)
{
    return tag && tag - r.base < db_run_count() ? &r.v[tag - r.base] : NULL;
}

void db_run_begin(db_run_t *runs, int deck, int64_t now)
{
    r.base += r.count;
    r.count = 0;
    r.waiting = 0;
    r.v = runs;
    r.deck = deck;
    r.t0 = now;
}

uint32_t db_run_start(int step, uint32_t n, int64_t now)
{
    r.v[r.count] = (db_run_t){.step = (uint8_t)step,
                              .n = n,
                              .sent = since_start(now),
                              .acked = -1,
                              .first_image = -1,
                              .last_image = -1};
    uint32_t tag = r.base + r.count;
    __atomic_store_n(&r.count, r.count + 1, __ATOMIC_RELEASE); /* after the run is filled in */
    __atomic_store_n(&r.tag, tag, __ATOMIC_RELEASE);
    return tag;
}

void db_run_end(void)
{
    __atomic_store_n(&r.tag, 0, __ATOMIC_RELEASE);
}

uint32_t db_run_tag(void)
{
    return __atomic_load_n(&r.tag, __ATOMIC_ACQUIRE);
}

void db_run_error(uint32_t tag, const char *error)
{
    db_run_t *run = run_of(tag);
    if (run && !run->error) {
        run->error = error;
    }
}

void db_run_image(int deck, int64_t now)
{
    uint32_t tag = db_run_tag();
    db_run_t *run = tag && deck == r.deck ? run_of(tag) : NULL;
    if (run) {
        run->last_image = since_start(now);
        run->first_image = run->images++ ? run->first_image : run->last_image;
    }
}

void db_run_emitted(uint32_t tag, uint64_t event)
{
    db_run_t *run = run_of(tag);
    if (run && !run->confirm) {
        run->confirm = 1;
        run->event = event;
        r.waiting++;
    }
}

void db_run_confirmed(uint64_t next, int64_t now)
{
    uint32_t n = db_run_count();
    for (uint32_t i = 0; r.waiting && i < n; i++) {
        db_run_t *run = &r.v[i];
        if (run->confirm == 1 && run->event < next) {
            run->acked = since_start(now);
            run->confirm = 2;
            r.waiting--;
        }
    }
}

void db_run_lost(const char *error)
{
    uint32_t n = db_run_count();
    for (uint32_t i = 0; r.waiting && i < n; i++) {
        if (r.v[i].confirm == 1) {
            db_run_error(r.base + i, error);
            r.v[i].confirm = 2;
            r.waiting--;
        }
    }
}

bool db_run_waiting(void)
{
    return r.waiting;
}

uint32_t db_run_count(void)
{
    return __atomic_load_n(&r.count, __ATOMIC_ACQUIRE);
}

static void time_json(db_json_t *j, const char *key, int32_t ms)
{
    if (ms >= 0) {
        db_json_int(j, key, ms);
    }
}

void db_run_json(db_json_t *j)
{
    uint32_t n = db_run_count();
    db_json_arr_open(j, "runs");
    for (uint32_t i = 0; i < n; i++) {
        const db_run_t *run = &r.v[i];
        db_json_obj_open(j, NULL);
        db_json_int(j, "step", run->step);
        db_json_int(j, "n", run->n);
        time_json(j, "sent_ms", run->sent);
        time_json(j, "acked_ms", run->acked);
        time_json(j, "first_image_ms", run->first_image);
        time_json(j, "last_image_ms", run->last_image);
        db_json_int(j, "images", run->images);
        if (run->error) {
            db_json_str(j, "error", run->error);
        }
        db_json_obj_close(j);
    }
    db_json_arr_close(j);
}
