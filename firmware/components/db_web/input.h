#pragma once

#include "cJSON.h"
#include "db_steps.h"

/* The body of POST /api/input, without "deck". */
typedef struct {
    db_to_t to;
    uint32_t only_ip; /* network byte order, 0: any host */
    int pin;          /* -1: none */
    int count;        /* of `step`, 0: one input, `ev` and for a press `then` */
    db_input_t ev, then;
    db_step_t step[DB_STEPS_MAX];
    uint32_t runs, ms;
} input_t;

/* Returns an error text, in `err` or a literal, or NULL. */
const char *input_parse(const cJSON *root, const db_device_info_t *dev, input_t *in, char *err, size_t cap);
