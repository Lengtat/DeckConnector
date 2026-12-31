#pragma once

#include "db_device.h"
#include "db_json.h"

/* Where input goes, as bits. The board's own screens get all but what is for Matter alone. */
typedef enum { DB_TO_BOARD = 0, DB_TO_MATTER = 1, DB_TO_APP = 2, DB_TO_ALL = 3 } db_to_t;

/* Whether a listener on the `at` side gets input sent `to`. */
static inline bool db_to_reaches(db_to_t to, db_to_t at)
{
    return (to & at) == at;
}

/*
 * A sequence of inputs the board plays by itself (POST /api/input with "steps"). Starts are planned from the
 * first one, so waits do not add up. Whatever ends it, a held key or dial is let go first.
 */
#define DB_STEPS_MAX      32
#define DB_STEPS_RUNS_MAX 500 /* repeats included */
#define DB_STEPS_MS_MAX   300000
#define DB_STEP_HOLD_MAX  10000
#define DB_STEP_WAIT_MAX  60000

typedef struct {
    db_input_t ev; /* the press, or a whole turn, tap or swipe */
    uint32_t hold_ms;
    uint32_t wait_ms; /* after the last repeat */
    uint32_t repeat;
    uint32_t every_ms; /* from start to start */
} db_step_t;

/* An error text or NULL, then with the number of runs and the length. */
const char *db_steps_check(const db_step_t *step, int count, uint32_t *runs, uint32_t *ms);

typedef struct {
    db_step_t step[DB_STEPS_MAX];
    int count;
    int at; /* the step and repeat that come next */
    uint32_t n;
    int64_t due;
    bool held;
    db_input_t up;
    int64_t up_at;
    bool stop; /* set from any task, atomic */
} db_steps_t;

typedef enum { DB_SEND_OK, DB_SEND_BUSY, DB_SEND_GONE } db_send_t;
typedef db_send_t (*db_send_fn_t)(const db_input_t *ev, void *arg);

/* Sends at most one input. False when all is done and nothing is held; else call again at `*next`. */
bool db_steps_tick(db_steps_t *q, int64_t now, db_send_fn_t send, void *arg, int64_t *next);

/*
 * What the board saw of each run. The deck, link and Matter tasks report here while a sequence runs; with
 * none running each call ends after one read. A run is named by its tag, 0: none, so a late report never
 * lands in the next sequence. Times are in ms after the start, -1: did not happen.
 */
typedef struct {
    int32_t sent, acked, first_image, last_image;
    uint32_t images;
    const char *error; /* the first one, a literal */
    uint32_t n;
    uint8_t step;
    uint8_t confirm; /* 0: not at a controller, 1: waits for its answer, 2: settled */
    uint64_t event;  /* Matter's number of it */
} db_run_t;

/* `runs` must stay for good. */
void db_run_begin(db_run_t *runs, int deck, int64_t now);
uint32_t db_run_start(int step, uint32_t n, int64_t now);
/* Later pictures no longer count; a controller's answer still does. */
void db_run_end(void);
uint32_t db_run_tag(void);
void db_run_error(uint32_t tag, const char *error);
void db_run_image(int deck, int64_t now);
/* Matter, all under its stack lock: the press went to the stack as `event`; a controller has every event
 * before `next`; no controller is subscribed any more. */
void db_run_emitted(uint32_t tag, uint64_t event);
void db_run_confirmed(uint64_t next, int64_t now);
void db_run_lost(const char *error);
bool db_run_waiting(void);
uint32_t db_run_count(void);
void db_run_json(db_json_t *j);
