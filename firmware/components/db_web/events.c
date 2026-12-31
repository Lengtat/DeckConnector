#include "events.h"
#include "db_web.h"
#include "web.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "api.h"
#include "auth.h"
#include "cJSON.h"
#include "db_deck.h"
#include "db_json.h"
#include "db_log.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#define CLIENTS    DB_WEB_LISTENERS
#define STATE_MAX  STATUS_JSON_MAX /* a bigger state would stop going out */
#define POLL_MS    200
#define SCREEN_MS  50 /* how soon a changed deck picture reaches the page */
#define SCREEN_MAX 8192
#define FRAME_MAX  512
#define FRAME_BIG  8192 /* an input with 32 steps, as over HTTP; read into PSRAM */
#define INPUT_MAX  224
#define LOG_CHUNK  4096 /* per listener and poll: a full log backlog goes out in about 1 s */
/* a listener hears something this often, so it can tell a dead link from a quiet deck */
#define PING_MS 5000
/* httpd_queue_work posts to a UDP socket that holds 6 messages and silently drops a 7th. So messages wait in
 * our own queue, and httpd only gets a "drain" request that owns nothing; one lost is asked again after
 * DRAIN_RETRY_MS. */
#define OUTBOX         8
#define OUTBOX_KEEP    2 /* places a message for one listener leaves free for presses and events */
#define DRAIN_RETRY_MS 1000

static const char *TAG = "events";

static struct {
    size_t (*state_json)(char *buf, size_t cap);
    size_t (*screen_json)(int deck, char *buf, size_t cap);
    SemaphoreHandle_t lock; /* the client list, and one frame on the wire at a time */
    QueueHandle_t inputs;   /* presses go out from our task: a stuck client must not stall the deck */
    QueueHandle_t events; /* numbers of new events: a stuck client must not stall the task that logged one */
    int fds[CLIENTS];
    httpd_handle_t servers[CLIENTS]; /* HTTP or HTTPS: each fd belongs to one of them */
    bool by_token[CLIENTS];          /* an integration: no simulated presses are sent to it */
    bool limited[CLIENTS]; /* a control token: may press, but not for Matter, change settings or read the log
                            */
    bool log[CLIENTS];     /* asked for the log with {"t":"log"} */
    char login[CLIENTS][AUTH_KEY_LEN]; /* checked again per message; empty: none */
    uint32_t opened[CLIENTS];          /* how often the slot was taken: part of db_web_listener_t */
    const db_web_channel_t *channel;
    uint64_t log_pos[CLIENTS];
    char *state; /* the last state sent, to send only changes */
    uint32_t screen[DB_MAX_DECKS];
    char serial[DB_MAX_DECKS][32]; /* of each attached deck, "" for none; the deck's event task writes it */
    unsigned evict;
    struct outbox {
        httpd_handle_t server;
        QueueHandle_t jobs;
        uint32_t asked_ms; /* a drain is pending since then; 0: none */
    } out[2];              /* HTTP and HTTPS */
} e;

/* A listener that stopped reading fills its socket, and the next send would block the sender for the send
 * timeout while it holds the lock the web server waits for. Such a listener is closed instead. */
static bool writable(int fd, int wait_ms)
{
    fd_set w;
    FD_ZERO(&w);
    FD_SET(fd, &w);
    struct timeval t = {.tv_sec = 0, .tv_usec = wait_ms * 1000};
    return select(fd + 1, NULL, &w, NULL, &t) > 0;
}

/* false: the listener is being closed */
static bool send_to(httpd_handle_t server, int fd, const char *json, int wait_ms)
{
    if (!writable(fd, wait_ms)) {
        ESP_LOGW(TAG, "listener %d does not read, closing it", fd);
        httpd_sess_trigger_close(server, fd);
        return false;
    }
    httpd_ws_frame_t f = {.type = HTTPD_WS_TYPE_TEXT, .payload = (uint8_t *)json, .len = strlen(json)};
    if (httpd_ws_send_frame_async(server, fd, &f) != ESP_OK) { /* it reconnects and gets the whole state */
        ESP_LOGW(TAG, "send to listener %d failed, closing it", fd);
        httpd_sess_trigger_close(server, fd);
        return false;
    }
    return true;
}

static void send_locked(httpd_handle_t server, int fd, const char *json)
{
    xSemaphoreTake(e.lock, portMAX_DELAY);
    send_to(server, fd, json, 0);
    xSemaphoreGive(e.lock);
}

typedef enum {
    TO_ALL,
    TO_SESSIONS, /* not to tokens: simulated presses, which an integration must not act on, and deck pictures
                  */
    TO_TOKENS,
} audience_t;

typedef struct {
    httpd_handle_t server;
    int fd;               /* -1: every listener of this server */
    db_web_listener_t id; /* 0: any listener on fd; else only this one, not a newer client that got its fd */
    bool soft;            /* dropped when the listener's socket is full, instead of closing the socket */
    audience_t to;
    char json[];
} job_t;

static db_web_listener_t listener_id(int i)
{
    return (uint32_t)(i + 1) << 24 | (e.opened[i] & 0xffffff);
}

/* Under e.lock: the slot's listener is gone. */
static void forget(int i)
{
    if (e.fds[i] >= 0 && e.channel) {
        e.channel->gone(listener_id(i));
    }
    e.fds[i] = -1;
}

/* In the server's own task: a socket checked here cannot close and come back as another connection before the
 * send, and a TLS session is never written while the server reads it. */
static void send_job(job_t *job)
{
    struct {
        int fd, slot;
        db_web_listener_t id;
    } to[CLIENTS];
    int n = 0;
    xSemaphoreTake(e.lock, portMAX_DELAY);
    for (int i = 0; i < CLIENTS; i++) {
        int fd = e.fds[i];
        if (fd < 0 || e.servers[i] != job->server || (job->fd >= 0 && fd != job->fd) ||
            (job->id && job->id != listener_id(i)) || (job->to == TO_SESSIONS && e.by_token[i]) ||
            (job->to == TO_TOKENS && !e.by_token[i])) {
            continue;
        }
        if (httpd_ws_get_fd_info(job->server, fd) != HTTPD_WS_CLIENT_WEBSOCKET) {
            forget(i);
            continue;
        }
        if (!auth_login_alive(e.login[i])) {
            httpd_sess_trigger_close(job->server, fd);
            forget(i);
            continue;
        }
        to[n].fd = fd;
        to[n].slot = i;
        to[n++].id = listener_id(i);
    }
    xSemaphoreGive(e.lock);
    /* Sent without the lock: only this server's task writes to or closes its sockets, so none of them goes
     * away meanwhile, and a slow listener must not hold up the poll task, the other server or the Bluetooth
     * host. */
    for (int k = 0; k < n; k++) {
        if (job->soft && !writable(to[k].fd, 0)) {
            continue;
        }
        /* Bluetooth traffic can fill a socket for a moment, so a listener gets a little time to take some
         * before it counts as gone, and is dropped right away so it costs that once. Not more: meanwhile this
         * server reads no socket, and a client flooding it fills the receive window in internal RAM (500 ms
         * let one take 33 KB). */
        if (!send_to(job->server, to[k].fd, job->json, job->id ? 50 : 20)) {
            xSemaphoreTake(e.lock, portMAX_DELAY);
            if (e.fds[to[k].slot] == to[k].fd && listener_id(to[k].slot) == to[k].id) {
                forget(to[k].slot); /* the close comes later: no more waiting on it meanwhile */
            }
            xSemaphoreGive(e.lock);
        }
    }
    free(job);
}

static void drain(void *arg)
{
    struct outbox *o = arg;
    __atomic_store_n(&o->asked_ms, 0, __ATOMIC_RELAXED); /* before the queue: a job added now asks again */
    job_t *job;
    while (xQueueReceive(o->jobs, (void *)&job, 0) == pdTRUE) {
        send_job(job);
    }
}

static void ask_drain(struct outbox *o)
{
    uint32_t now = (uint32_t)(esp_timer_get_time() / 1000) | 1;
    uint32_t asked = __atomic_load_n(&o->asked_ms, __ATOMIC_RELAXED);
    if ((asked && now - asked < DRAIN_RETRY_MS) ||
        !__atomic_compare_exchange_n(&o->asked_ms, &asked, now, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
        return;
    }
    if (httpd_queue_work(o->server, drain, o) != ESP_OK) {
        __atomic_store_n(&o->asked_ms, 0, __ATOMIC_RELAXED);
    }
}

/* Under e.lock. */
static struct outbox *outbox(httpd_handle_t server)
{
    for (int k = 0; k < 2; k++) {
        if (!e.out[k].server) {
            e.out[k].server = server;
        }
        if (e.out[k].server == server) {
            return &e.out[k];
        }
    }
    return NULL;
}

static bool post(struct outbox *o, int fd, db_web_listener_t id, const char *json, audience_t to,
                 uint32_t caps, TickType_t wait, bool soft)
{
    size_t len = strlen(json) + 1;
    job_t *job = o ? heap_caps_malloc(sizeof(*job) + len, caps) : NULL;
    if (!job) {
        return false;
    }
    job->server = o->server;
    job->fd = fd;
    job->id = id;
    job->soft = soft;
    job->to = to;
    memcpy(job->json, json, len);
    bool queued = xQueueSend(o->jobs, (const void *)&job, wait) == pdTRUE;
    if (!queued) {
        free(job);
    }
    ask_drain(o);
    return queued;
}

static bool queue_job(httpd_handle_t server, int fd, const char *json, audience_t to)
{
    xSemaphoreTake(e.lock, portMAX_DELAY);
    struct outbox *o = outbox(server);
    xSemaphoreGive(e.lock);
    return post(o, fd, 0, json, to, MALLOC_CAP_DEFAULT, 0, false);
}

bool db_web_send(db_web_listener_t to, const char *json, bool if_room)
{
    int i = (int)(to >> 24) - 1;
    if (i < 0 || i >= CLIENTS || !e.lock) {
        return false;
    }
    xSemaphoreTake(e.lock, portMAX_DELAY);
    int fd = e.fds[i];
    struct outbox *o = fd >= 0 && listener_id(i) == to ? outbox(e.servers[i]) : NULL;
    xSemaphoreGive(e.lock);
    if (!o || (if_room && uxQueueSpacesAvailable(o->jobs) < OUTBOX / 2)) {
        return false; /* half the queue stays for presses, state and replies */
    }
    /* A reply waits a little for room, as the client would wait for it until its timeout, but leaves the last
     * places to the deck's presses and events. */
    for (TickType_t t0 = xTaskGetTickCount(); !if_room && uxQueueSpacesAvailable(o->jobs) <= OUTBOX_KEEP &&
                                              xTaskGetTickCount() - t0 < pdMS_TO_TICKS(200);) {
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    if (!if_room && uxQueueSpacesAvailable(o->jobs) <= OUTBOX_KEEP) {
        return false;
    }
    return post(o, fd, to, json, TO_ALL, MALLOC_CAP_SPIRAM, 0, if_room);
}

bool db_web_listener_alive(db_web_listener_t id)
{
    int i = (int)(id >> 24) - 1;
    if (i < 0 || i >= CLIENTS || !e.lock) {
        return false;
    }
    xSemaphoreTake(e.lock, portMAX_DELAY);
    bool alive = e.fds[i] >= 0 && listener_id(i) == id;
    xSemaphoreGive(e.lock);
    return alive;
}

void db_web_channel(const db_web_channel_t *c)
{
    e.channel = c;
}

/* false: not every server got it, so a change should be sent again at the next poll */
static bool broadcast_to(const char *json, audience_t to)
{
    if (!e.lock) {
        return true; /* before db_web_start */
    }
    httpd_handle_t servers[2] = {0};
    xSemaphoreTake(e.lock, portMAX_DELAY);
    for (int i = 0; i < CLIENTS; i++) {
        if (e.fds[i] >= 0 && servers[0] != e.servers[i]) {
            servers[servers[0] != NULL] = e.servers[i];
        }
    }
    xSemaphoreGive(e.lock);
    bool all = true;
    for (int k = 0; k < 2 && servers[k]; k++) {
        all &= queue_job(servers[k], -1, json, to);
    }
    return all;
}

static bool broadcast(const char *json)
{
    return broadcast_to(json, TO_ALL);
}

/* New log text to each listener that asked for it, from where it left off. */
static void send_log(char *chunk)
{
    for (int i = 0; i < CLIENTS; i++) {
        xSemaphoreTake(e.lock, portMAX_DELAY);
        bool on = e.log[i] && e.fds[i] >= 0;
        uint64_t pos = e.log_pos[i];
        int fd = e.fds[i];
        httpd_handle_t server = e.servers[i];
        xSemaphoreGive(e.lock);
        size_t n = on ? db_log_since(&pos, chunk, LOG_CHUNK) : 0;
        if (!n) {
            continue;
        }
        chunk[n] = '\0';
        cJSON *msg = cJSON_CreateObject();
        cJSON_AddStringToObject(msg, "t", "log");
        cJSON_AddStringToObject(msg, "text", chunk);
        char *json = cJSON_PrintUnformatted(msg);
        cJSON_Delete(msg);
        if (json) {
            queue_job(server, fd, json, TO_ALL);
            free(json);
        }
        xSemaphoreTake(e.lock, portMAX_DELAY);
        if (e.fds[i] == fd) {
            e.log_pos[i] = pos;
        }
        xSemaphoreGive(e.lock);
    }
}

static bool anyone(void)
{
    for (int i = 0; i < CLIENTS; i++) {
        if (e.fds[i] >= 0) {
            return true;
        }
    }
    return false;
}

static const char *const kinds[] = {"",           "key_down",     "key_up",    "encoder_down",
                                    "encoder_up", "encoder_turn", "touch_tap", "touch_long",
                                    "touch_swipe"};

/* The last inputs for GET /api/input/log: a fixed ring in PSRAM, the oldest overwritten, gone at a restart.
 */
typedef struct {
    uint32_t at_ms;
    uint8_t kind;
    uint8_t index;
    uint8_t origin; /* 0 the deck, 1 a person over the network, 2 a tool or script */
    uint8_t writer;
    int16_t value;
    uint16_t x, y;
    char deck[16]; /* its serial */
} logged_t;
static logged_t *input_log;
static uint32_t input_seq; /* inputs ever logged; entry n is at n % INPUT_LOG */

static void log_input(int deck, const db_input_t *ev)
{
    if (input_log) {
        input_log[input_seq % INPUT_LOG] = (logged_t){.at_ms = (uint32_t)(esp_timer_get_time() / 1000),
                                                      .kind = (uint8_t)ev->kind,
                                                      .index = ev->index,
                                                      .origin = db_deck_input_from_deck()   ? 0
                                                                : db_deck_input_real_for(0) ? 1
                                                                                            : 2,
                                                      .writer = (uint8_t)db_deck_writer(deck),
                                                      .value = ev->value,
                                                      .x = ev->x,
                                                      .y = ev->y};
        strlcpy(input_log[input_seq % INPUT_LOG].deck, e.serial[deck], sizeof(input_log[0].deck));
        input_seq++;
    }
}

size_t events_input_log(char *buf, size_t cap, uint32_t since, uint32_t before)
{
    static const char *const origins[] = {"deck", "web", "tool"};
    db_json_t j;
    db_json_begin(&j, buf, cap);
    db_json_arr_open(&j, NULL);
    uint32_t total = input_seq; /* entries written meanwhile show next time */
    uint32_t end = before && before - 1 < total ? before - 1 : total;
    uint32_t from = total > INPUT_LOG ? total - INPUT_LOG : 0;
    uint32_t first = since > from ? since : from;
    first = end > first && end - first > INPUT_PAGE ? end - INPUT_PAGE : first;
    for (uint32_t n = first; input_log && n < end; n++) {
        const logged_t *l = &input_log[n % INPUT_LOG];
        db_json_obj_open(&j, NULL);
        db_json_int(&j, "seq", n + 1);
        db_json_int(&j, "at_ms", l->at_ms);
        db_json_str(&j, "origin", origins[l->origin]);
        db_json_str(&j, "kind", l->kind < sizeof(kinds) / sizeof(kinds[0]) ? kinds[l->kind] : "?");
        db_json_int(&j, "index", l->index);
        db_json_int(&j, "value", l->value);
        db_json_int(&j, "x", l->x);
        db_json_int(&j, "y", l->y);
        db_json_str(&j, "writer", db_deck_source_name((db_source_t)l->writer));
        db_json_str(&j, "deck", l->deck);
        db_json_obj_close(&j);
    }
    db_json_arr_close(&j);
    return db_json_end(&j);
}

static void on_device(int deck, const db_device_info_t *info)
{
    strlcpy(e.serial[deck], info ? info->serial : "", sizeof(e.serial[deck]));
}

static void on_input(int deck, const db_input_t *ev)
{
    log_input(deck, ev);
    if (!anyone() || ev->kind >= sizeof(kinds) / sizeof(kinds[0])) {
        return;
    }
    char json[INPUT_MAX];
    snprintf(
        json, sizeof(json),
        "{\"t\":\"input\",\"kind\":\"%s\",\"index\":%u,\"value\":%d,\"x\":%u,\"y\":%u,\"x2\":%u,\"y2\":%u,"
        "\"writer\":\"%s\",\"simulated\":%s,\"deck\":\"%s\"}",
        kinds[ev->kind], ev->index, ev->value, ev->x, ev->y, ev->x2, ev->y2,
        db_deck_source_name(db_deck_writer(deck)),
        db_deck_input_real_for(0) ? "false" : "true", /* a person's */
        e.serial[deck]);
    xQueueSend(e.inputs, json, 0); /* full: the press is dropped for listeners, never for the deck */
}

static void on_event(uint32_t seq)
{
    if (e.events && anyone()) {
        xQueueSend(e.events, &seq, 0);
    }
}

static void send_event(uint32_t seq, char *buf, size_t cap)
{
    db_event_t ev;
    if (!db_log_event_get(seq, &ev)) {
        return;
    }
    db_json_t j;
    db_json_begin(&j, buf, cap);
    db_json_obj_open(&j, NULL);
    db_json_str(&j, "t", "event");
    db_log_event_json(&j, "event", &ev);
    db_json_obj_close(&j);
    if (db_json_end(&j)) {
        broadcast(buf);
    }
}

/* State and screen changes, checked a few times a second while someone listens. */
static void poll_task(void *arg)
{
    char *buf = heap_caps_malloc(STATE_MAX, MALLOC_CAP_SPIRAM);
    char *chunk = heap_caps_malloc(LOG_CHUNK + 1, MALLOC_CAP_SPIRAM);
    char *scr = heap_caps_malloc(SCREEN_MAX + 96, MALLOC_CAP_SPIRAM);
    static db_shot_t shots[DB_SCREEN_MAX];
    char input[INPUT_MAX];
    /* differences only: the tick count wraps after 49.7 days, and a plain comparison would stop the updates
     */
    TickType_t polled = xTaskGetTickCount();
    TickType_t ping = polled;
    for (;;) {
        if (xQueueReceive(e.inputs, input, pdMS_TO_TICKS(SCREEN_MS)) == pdTRUE) {
            broadcast_to(input, strstr(input, "\"simulated\":true") ? TO_SESSIONS : TO_ALL);
        }
        uint32_t seq;
        while (scr && xQueueReceive(e.events, &seq, 0) == pdTRUE) {
            send_event(seq, scr, SCREEN_MAX);
        }
        if (xTaskGetTickCount() - ping >= pdMS_TO_TICKS(PING_MS) && anyone()) {
            ping = xTaskGetTickCount();
            broadcast("{\"t\":\"ping\"}");
        }
        if (!anyone()) {
            continue;
        }
        for (int d = 0; d < DB_MAX_DECKS; d++) {
            if (!e.serial[d][0]) {
                continue;
            }
            db_source_t writer;
            size_t count = db_deck_shots(d, &writer, shots, DB_SCREEN_MAX);
            uint32_t key = db_deck_shots_key(writer, shots, count);
            if (key == e.screen[d]) {
                continue;
            }
            char json[128];
            int k = snprintf(json, sizeof(json),
                             "{\"t\":\"screen\",\"deck\":\"%s\",\"writer\":\"%s\",\"images\":%u", e.serial[d],
                             db_deck_source_name(writer), (unsigned)count);
            /* a page with a login gets the picture list along and saves a request; tokens fetch it, so the
             * deck's login code stays hidden from them */
            size_t m = 0;
            if (scr) {
                memcpy(scr, json, (size_t)k);
                /* NOLINTNEXTLINE(bugprone-not-null-terminated-result): the JSON goes on */
                memcpy(scr + k, ",\"screen\":", 10);
                m = e.screen_json(d, scr + k + 10, SCREEN_MAX);
            }
            strcpy(json + k, "}");
            if (m) {
                strcpy(scr + k + 10 + m, "}");
                bool sessions = broadcast_to(scr, TO_SESSIONS);
                if (broadcast_to(json, TO_TOKENS) && sessions) {
                    e.screen[d] = key;
                }
            } else if (broadcast(json)) {
                e.screen[d] = key;
            }
        }
        if (xTaskGetTickCount() - polled < pdMS_TO_TICKS(POLL_MS) || !buf) {
            continue;
        }
        polled = xTaskGetTickCount();
        if (chunk) {
            send_log(chunk);
        }
        size_t n = e.state_json(buf, STATE_MAX);
        static bool warned;
        if (!n && !warned) {
            warned = true;
            ESP_LOGW(TAG, "state does not fit %d bytes, listeners stop getting it", STATE_MAX);
        }
        if (n && strcmp(buf, e.state) != 0 && broadcast(buf)) {
            memcpy(e.state, buf, n + 1);
        }
    }
}

/* A page on another site may open a socket with the browser's login; only our own page may. */
static bool same_origin(httpd_req_t *req)
{
    char origin[128] = {0};
    char host[128] = {0};
    esp_err_t got = httpd_req_get_hdr_value_str(req, "Origin", origin, sizeof(origin));
    if (got == ESP_ERR_NOT_FOUND) {
        return true; /* not a browser: scripts and Home Assistant */
    }
    if (got != ESP_OK) {
        return false; /* too long to compare: not let through as if it were missing */
    }
    httpd_req_get_hdr_value_str(req, "Host", host, sizeof(host));
    const char *o = strstr(origin, "://");
    return o && strcmp(o + 3, host) == 0;
}

/* NTP-style: t2 when the message arrived, t3 just before the reply goes out, both on esp_timer. */
static void clock_reply(httpd_handle_t server, int fd, double t1, int64_t t2)
{
    char out[128];
    xSemaphoreTake(e.lock, portMAX_DELAY);
    snprintf(out, sizeof(out), "{\"t\":\"clock\",\"t1\":%.0f,\"t2\":%lld,\"t3\":%lld}", t1, (long long)t2,
             (long long)esp_timer_get_time());
    send_to(server, fd, out, 0);
    xSemaphoreGive(e.lock);
}

static void command(httpd_handle_t server, int fd, const char *text, int64_t arrived)
{
    cJSON *root = cJSON_Parse(text);
    const cJSON *t = cJSON_GetObjectItemCaseSensitive(root, "t");
    const cJSON *t1 = cJSON_GetObjectItemCaseSensitive(root, "t1");
    if (cJSON_IsString(t) && strcmp(t->valuestring, "clock") == 0 && cJSON_IsNumber(t1)) {
        clock_reply(server, fd, t1->valuedouble, arrived);
        cJSON_Delete(root);
        return;
    }
    const cJSON *id_item = cJSON_GetObjectItemCaseSensitive(root, "id");
    int id = cJSON_IsNumber(id_item) ? id_item->valueint : 0; /* read before the item is deleted below */
    char reply[320] = "{\"ok\":false,\"error\":\"t: set, input, log or clock expected\"}";
    int code = 400;
    if (cJSON_IsString(t) && strcmp(t->valuestring, "log") == 0) {
        code = 403;
        snprintf(reply, sizeof(reply),
                 "{\"ok\":false,\"error\":\"needs the password, not a token\",\"code\":\"needs_password\"}");
        xSemaphoreTake(e.lock, portMAX_DELAY);
        for (int i = 0; i < CLIENTS; i++) {
            if (e.fds[i] == fd && e.servers[i] == server && !e.limited[i]) {
                e.log[i] = true; /* from the oldest line still kept: a new listener sees the boot too */
                e.log_pos[i] = 0;
                code = 200;
                snprintf(reply, sizeof(reply), "{\"ok\":true}");
            }
        }
        xSemaphoreGive(e.lock);
    } else if (cJSON_IsString(t) && e.channel && strcmp(t->valuestring, e.channel->type) == 0) {
        db_web_listener_t from = 0;
        char login[AUTH_KEY_LEN] = "";
        xSemaphoreTake(e.lock, portMAX_DELAY);
        for (int i = 0; i < CLIENTS; i++) {
            if (e.fds[i] == fd && e.servers[i] == server && !e.limited[i]) {
                from = listener_id(i);
                strcpy(login, e.login[i]);
            }
        }
        xSemaphoreGive(e.lock);
        if (from && auth_login_alive(login)) {
            bool keep = e.channel->message(from, root); /* it answers itself, without a result */
            cJSON_Delete(root);
            if (!keep) {
                httpd_sess_trigger_close(server, fd);
            }
            return;
        }
        code = 403;
        snprintf(reply, sizeof(reply),
                 "{\"ok\":false,\"error\":\"needs the password, not a token\",\"code\":\"needs_password\"}");
    } else if (cJSON_IsString(t) &&
               (strcmp(t->valuestring, "set") == 0 || strcmp(t->valuestring, "input") == 0)) {
        bool set = t->valuestring[0] == 's';
        bool token = false;
        bool any_token = false;
        bool listed = false;
        char login[AUTH_KEY_LEN] = "";
        xSemaphoreTake(e.lock, portMAX_DELAY);
        for (int i = 0; i < CLIENTS; i++) {
            if (e.fds[i] == fd && e.servers[i] == server) {
                listed = true;
                token |= e.limited[i];
                any_token |= e.by_token[i];
                strcpy(login, e.login[i]);
            }
        }
        xSemaphoreGive(e.lock);
        cJSON_DeleteItemFromObjectCaseSensitive(root, "t");
        cJSON_DeleteItemFromObjectCaseSensitive(root, "id");
        char *body = cJSON_PrintUnformatted(root);
        /* off the list (evicted, or its login ended) but not closed yet: its rights are gone with its slot */
        if (!listed || !auth_login_alive(login)) {
            snprintf(reply, sizeof(reply), "{\"ok\":false,\"error\":\"login required\"}");
            code = 401;
        } else if (set && token) {
            snprintf(
                reply, sizeof(reply),
                "{\"ok\":false,\"error\":\"needs the password, not a token\",\"code\":\"needs_password\"}");
            code = 403;
        } else if (!web_lock_for(
                       10000)) { /* as in http.c timed(): a hung handler must not hold this server */
            snprintf(reply, sizeof(reply), "{\"ok\":false,\"error\":\"busy\",\"code\":\"busy\"}");
            code = 503;
        } else {
            code = body ? (set ? (any_token ? api_config_token : api_config)(body, reply, sizeof(reply))
                               : api_input(-1, !token, body, reply, sizeof(reply)))
                        : 500;
            web_unlock();
        }
        free(body);
    }
    char out[384];
    snprintf(out, sizeof(out), "{\"t\":\"result\",\"id\":%d,\"status\":%d,\"reply\":%s}", id, code, reply);
    cJSON_Delete(root);
    send_locked(server, fd, out);
    if (code == 401) {
        httpd_sess_trigger_close(server, fd); /* the page opens a new one with its next login */
    }
}

/* Before the upgrade, so a refused socket gets a plain 401 or 403 and never opens. */
esp_err_t events_check(httpd_req_t *req)
{
    if (web_plain_refused(req)) {
        httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, "HTTPS only");
        return ESP_FAIL;
    }
    if (!same_origin(req)) {
        httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, "other origin");
        return ESP_FAIL;
    }
    return auth_check(req, WEB_CONTROL) ? ESP_OK : ESP_FAIL;
}

/* After the upgrade: the new listener gets the current state at once, then only changes. */
esp_err_t events_open(httpd_req_t *req)
{
    int fd = httpd_req_to_sockfd(req);
    int slot = -1;
    xSemaphoreTake(e.lock, portMAX_DELAY);
    for (int i = 0; i < CLIENTS; i++) {
        /* a closed listener's fd number comes back with a new socket: it must not hold a second slot */
        if (e.fds[i] == fd || e.fds[i] < 0 ||
            httpd_ws_get_fd_info(e.servers[i], e.fds[i]) != HTTPD_WS_CLIENT_WEBSOCKET) {
            forget(i);
            if (slot < 0) {
                slot = i;
            }
        }
    }
    if (slot < 0) { /* full: a client that vanished without closing must not lock out the next one */
        slot = (int)(e.evict++ % CLIENTS);
        ESP_LOGW(TAG, "%d listeners already, dropping one", CLIENTS);
        httpd_sess_trigger_close(e.servers[slot], e.fds[slot]);
        forget(slot);
    }
    e.opened[slot]++;
    e.fds[slot] = fd;
    e.servers[slot] = req->handle;
    e.by_token[slot] = auth_by_token(req);
    e.limited[slot] = !auth_full(req);
    e.log[slot] = false;
    auth_login_of(req, e.login[slot]);
    char *buf = heap_caps_malloc(STATE_MAX, MALLOC_CAP_SPIRAM);
    if (buf && e.state_json(buf, STATE_MAX)) {
        send_to(req->handle, fd, buf, 0); /* under the lock: the current state comes before any change */
    }
    xSemaphoreGive(e.lock);
    free(buf);
    return ESP_OK;
}

esp_err_t events_handler(httpd_req_t *req)
{
    int64_t arrived = esp_timer_get_time();
    httpd_ws_frame_t f = {0};
    if (httpd_ws_recv_frame(req, &f, 0) != ESP_OK || f.len > FRAME_BIG) {
        return ESP_FAIL;
    }
    if (f.len == 0) {
        return ESP_OK;
    }
    char small[FRAME_MAX + 1];
    char *text = f.len <= FRAME_MAX ? small : heap_caps_malloc(f.len + 1, MALLOC_CAP_SPIRAM);
    if (!text) {
        return ESP_FAIL;
    }
    f.payload = (uint8_t *)text;
    /* also for frames we ignore: the next one starts after it */
    esp_err_t err = httpd_ws_recv_frame(req, &f, f.len);
    if (err == ESP_OK && f.type == HTTPD_WS_TYPE_TEXT) {
        text[f.len] = '\0';
        command(req->handle, httpd_req_to_sockfd(req), text, arrived);
    }
    if (text != small) {
        free(text);
    }
    return err;
}

void db_web_broadcast(const char *json)
{
    broadcast(json);
}

esp_err_t events_start(size_t (*state_json)(char *buf, size_t cap),
                       size_t (*screen_json)(int deck, char *buf, size_t cap))
{
    e.state_json = state_json;
    e.screen_json = screen_json;
    e.lock = xSemaphoreCreateMutex();
    e.inputs = xQueueCreate(16, INPUT_MAX);
    e.events = xQueueCreate(16, sizeof(uint32_t));
    input_log = heap_caps_calloc(INPUT_LOG, sizeof(logged_t), MALLOC_CAP_SPIRAM);
    e.state = heap_caps_calloc(1, STATE_MAX, MALLOC_CAP_SPIRAM);
    e.out[0].jobs = xQueueCreate(OUTBOX, sizeof(job_t *));
    e.out[1].jobs = xQueueCreate(OUTBOX, sizeof(job_t *));
    for (int i = 0; i < CLIENTS; i++) {
        e.fds[i] = -1;
    }
    if (!e.lock || !e.inputs || !e.events || !e.state || !e.out[0].jobs || !e.out[1].jobs) {
        return ESP_ERR_NO_MEM;
    }
    db_deck_listener_t l = {.input = on_input, .device_changed = on_device};
    db_deck_add_listener(&l);
    db_log_on_event(on_event);
    static db_device_info_t info; /* decks that came before the listener */
    for (int d = 0; d < DB_MAX_DECKS; d++) {
        if (db_deck_info(d, &info)) {
            on_device(d, &info);
        }
    }
    return xTaskCreatePinnedToCore(poll_task, "events", 3072, NULL, 3, NULL, 0) == pdPASS ? ESP_OK
                                                                                          : ESP_ERR_NO_MEM;
}
