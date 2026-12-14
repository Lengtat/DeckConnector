#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

/*
 * Web UI and JSON API on port 80 and, with a certificate made on the device, on 443. The password (a session
 * cookie, or basic auth for scripts) or an API token opens it, see auth.h.
 */

/* Version of the API a page in the `www` partition may ask for (api_min in its .dbfw header). Raise it when a
 * route or field the page relies on changes. */
#define DB_WEB_API 2 /* 2: slots count from 1, a pairing accept names its "ip" */

/* `status_json` writes the body of /api/status; `state_json` the web socket's state message, which leaves out
 * what changes all the time. */
esp_err_t db_web_start(size_t (*status_json)(char *buf, size_t cap),
                       size_t (*state_json)(char *buf, size_t cap));

/* SHA-256 of the HTTPS certificate, "AB:CD:…"; empty without HTTPS. */
const char *db_web_fingerprint(void);
/* The chip's temperature in °C from the last 5 s sample, 0 before the first. */
int db_web_temp_c(void);
/* HTTPS serves an uploaded certificate, not its own. */
bool db_web_cert_custom(void);
/* The device CA's short fingerprint, "1A2B 3C4D 5E6F 7A8B", which the deck shows when it is downloaded. */
const char *db_web_ca_short(void);
/* An uploaded certificate is kept but could not be read at this start (memory, flash): the own one serves. */
bool db_web_cert_unread(void);

/* Each web server ran a job since the start: it serves. */
bool db_web_alive(void);

/* The web wizard's step, 1 to 6, kept over restarts; 0 when it does not run. */
int db_web_setup_step(void);

/* The "code" a page translates for an error text it shows to users, or NULL. */
const char *db_web_error_code(const char *msg);

/* PUT /api/config with the password's rights, for setup that does not come over HTTP (Improv on the serial
 * console). Returns the HTTP status and writes the JSON reply. */
int db_web_config(const char *json, char *reply, size_t cap);

/* Send one JSON message to every listener of /api/ws. */
void db_web_broadcast(const char *json);

/* One listener of /api/ws: its slot (1 to DB_WEB_LISTENERS) in the top byte. A later client in the same slot
 * is another listener. 0: none. */
typedef uint32_t db_web_listener_t;
#define DB_WEB_LISTENERS 8

/* A component that talks over /api/ws with messages of its own "t" (the Bluetooth proxy). `message` gets each
 * of them from a listener with full rights, in the web server's task, and answers with db_web_send(); `gone`
 * hears of every listener that closed or was dropped; it runs under the listener lock and must not call back
 * into db_web. One channel. */
struct cJSON;
typedef struct {
    const char *type;
    bool (*message)(db_web_listener_t from, const struct cJSON *msg); /* false: close that listener */
    void (*gone)(db_web_listener_t who);
} db_web_channel_t;
void db_web_channel(const db_web_channel_t *c);

/* The listener is still there. */
bool db_web_listener_alive(db_web_listener_t id);

/* Queue `json` for one listener, copied to PSRAM. It waits up to 200 ms for room in the queue, leaving the
 * last places to presses and events, and a listener whose socket stays full for 50 ms is closed, so it starts
 * over with the whole state. `if_room` is for data that may be lost (adverts, notifications): sent only while
 * half the queue is free, never waiting, and dropped when the socket is full. False: not queued. */
bool db_web_send(db_web_listener_t to, const char *json, bool if_room);
