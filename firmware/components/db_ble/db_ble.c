#include "db_ble.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "db_config.h"
#include "db_net.h"
#include "db_web.h"
#include "eh_common_caps.h"
#include "eh_host_mcu_transport_init_event.h"
#include "esp_heap_caps.h"
#include "esp_hosted_bt_host_stack.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "host/ble_hs.h"
#include "host/ble_store.h"
#include "mbedtls/base64.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"

#define LISTENERS  4  /* Home Assistants at once */
#define ADV_BATCH  16 /* ESPHome's batch: 16 reports or 100 ms, whichever comes first */
#define ADV_MS     100
#define ADV_MAX    2048  /* a full batch takes about 1.2 KB */
#define NOTIFY_MAX 16    /* handles with notifications on, per connection */
#define DATA_MAX   512   /* the longest attribute value ATT allows */
#define MSG_MAX    32768 /* one service with CHR_MAX characteristics, 128-bit UUIDs and descriptors */
#define REQUESTS   16
#define RATE       50 /* requests a second one listener may send; Home Assistant sends a few */
#define CONNECT_MS 10000
#define SVC_MAX    32
#define CHR_MAX    128
#define DSC_MAX    192

static const char *TAG = "ble";

void ble_store_config_init(void); /* NimBLE's NVS bond store; IDF has no header for it */

typedef enum { ST_OFF, ST_STARTING, ST_ON, ST_NO_BT, ST_ERROR } state_t;
static const char *const state_names[] = {"off", "starting", "on", "no_bt", "error"};

/* Discovered services, kept in PSRAM from the discovery until they are sent. */
typedef struct {
    struct {
        ble_uuid_any_t uuid;
        uint16_t start, end;
    } svc[SVC_MAX];
    struct {
        ble_uuid_any_t uuid;
        uint16_t def, val;
        uint8_t props, svc;
    } chr[CHR_MAX];
    struct {
        ble_uuid_any_t uuid;
        uint16_t handle;
        uint8_t chr;
    } dsc[DSC_MAX];
    int nsvc, nchr, ndsc;
    bool over; /* more than the limits above: Home Assistant would cache half a table */
    int step;  /* the service whose characteristics, or the characteristic whose descriptors, come next */
} gatt_t;

typedef enum { FREE, QUEUED, CONNECTING, SETUP, OPEN } phase_t;

typedef struct {
    phase_t phase;
    bool cancelled; /* given up while connecting: a link that comes up anyway is ended at once */
    bool pairing;   /* a pair request waits for the encryption change */
    bool discovering, want_services; /* a services request that came during the discovery waits for its end */
    db_web_listener_t owner;         /* the Home Assistant that asked for it; only it gets its messages */
    ble_addr_t addr;
    uint64_t address; /* as ESPHome writes it: the 48 bits, most significant first */
    bool cache;       /* Home Assistant has the services cached: no discovery on connect */
    uint16_t handle, mtu;
    uint16_t notify[NOTIFY_MAX];
    gatt_t *gatt;
} conn_t;

typedef enum {
    R_SUB,
    R_UNSUB,
    R_SLOTS,
    R_DEVICE,
    R_SERVICES,
    R_READ,
    R_WRITE,
    R_NOTIFY,
    R_MODE,
    R_PARAMS
} kind_t;

typedef struct {
    kind_t kind;
    db_web_listener_t from;
    uint64_t address;
    int type; /* BluetoothDeviceRequest: request_type; BluetoothScannerSetModeRequest: mode */
    int addr_type;
    bool flag; /* write: with response; notify: on */
    bool descriptor;
    uint16_t handle, len;
    uint16_t params[4]; /* connection parameters: min and max interval, latency, supervision timeout */
    uint8_t data[];
} req_t;

/* A read or write in flight. */
typedef struct {
    uint16_t handle, len;
    uint8_t buf[DATA_MAX];
} op_t;

/* Everything below belongs to the NimBLE host task, except state, counters and the request queue. */
static struct {
    volatile state_t state;
    char address[18];
    uint8_t own_type;
    volatile int open;
    volatile uint32_t adverts, dropped, stuck;
    struct {
        db_web_listener_t id;
        bool adverts, slots;
    } lis[LISTENERS];
    conn_t conn[DB_BLE_CONNS];
    conn_t *connecting; /* NimBLE sets up one connection at a time, and does not scan meanwhile */
    QueueHandle_t requests;
    db_web_listener_t gone[DB_WEB_LISTENERS];
    struct ble_npl_event wake;
    struct ble_npl_callout adv_timer;
    struct ble_npl_callout connect_timer;
    struct ble_npl_callout scan_timer;
    struct ble_npl_event net;
    bool scan_lan; /* the running scan's duty cycle is the one for LAN */
    bool passive; /* Home Assistant asked for passive scanning; active by default, as ESPHome configures it */
    int64_t connect_us;
    int connect_idle; /* seconds NimBLE no longer initiated without an event */
    char *adv;
    size_t adv_len;
    int adv_n;
    char *out; /* the message being built */
    size_t out_len;
    bool out_over;
} s;

static uint64_t to_address(const ble_addr_t *a)
{
    uint64_t v = 0;
    for (int i = 5; i >= 0; i--) {
        v = v << 8 | a->val[i];
    }
    return v;
}

static ble_addr_t to_addr(uint64_t address, int type)
{
    ble_addr_t a = {.type = (uint8_t)type};
    for (int i = 0; i < 6; i++) {
        a.val[i] = (uint8_t)(address >> (8 * i));
    }
    return a;
}

/* ESPHome passes ESP-IDF's GATT status on, which for an ATT error is the ATT code. */
static int gatt_error(int rc)
{
    return rc > BLE_HS_ERR_ATT_BASE && rc < BLE_HS_ERR_HCI_BASE ? rc - BLE_HS_ERR_ATT_BASE : 0x85;
}

/* The HCI reason of a connection that ended or never came up; 0x3e: failed to be established. */
static int hci_reason(int rc)
{
    return rc > BLE_HS_ERR_HCI_BASE && rc < BLE_HS_ERR_HCI_BASE + 0x100 ? rc - BLE_HS_ERR_HCI_BASE : 0x3e;
}

static void put(const char *fmt, ...)
{
    if (s.out_over) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    int k = vsnprintf(s.out + s.out_len, MSG_MAX - s.out_len, fmt, ap);
    va_end(ap);
    if (k < 0 || (size_t)k >= MSG_MAX - s.out_len) {
        s.out_over = true;
    } else {
        s.out_len += (size_t)k;
    }
}

static void put_data(const uint8_t *p, size_t len)
{
    size_t n = 0;
    put(",\"data\":\"");
    if (!s.out_over &&
        mbedtls_base64_encode((unsigned char *)s.out + s.out_len, MSG_MAX - s.out_len, &n, p, len) != 0) {
        s.out_over = true; /* n is then the length it needed */
    } else {
        s.out_len += n;
    }
    put("\"");
}

static void put_uuid(const ble_uuid_any_t *u)
{
    if (u->u.type == BLE_UUID_TYPE_16) {
        put("\"short_uuid\":%u", u->u16.value);
    } else if (u->u.type == BLE_UUID_TYPE_32) {
        put("\"short_uuid\":%lu", (unsigned long)u->u32.value);
    } else {
        uint64_t hi = 0, lo = 0;
        for (int i = 15; i >= 8; i--) {
            hi = hi << 8 | u->u128.value[i];
        }
        for (int i = 7; i >= 0; i--) {
            lo = lo << 8 | u->u128.value[i];
        }
        put("\"uuid\":[%llu,%llu]", (unsigned long long)hi, (unsigned long long)lo);
    }
}

static void begin(const char *m, uint64_t address)
{
    s.out_len = 0;
    s.out_over = false;
    put("{\"t\":\"ble\",\"m\":\"%s\",\"address\":%llu", m, (unsigned long long)address);
}

static bool finish(void)
{
    put("}");
    if (s.out_over) {
        ESP_LOGW(TAG, "a message did not fit %d bytes", MSG_MAX);
    }
    return !s.out_over;
}

static void send_to(db_web_listener_t to)
{
    if (finish() && !db_web_send(to, s.out, false)) {
        s.dropped++;
    }
}

static void gatt_reply(db_web_listener_t to, const char *m, uint64_t address, uint16_t handle)
{
    begin(m, address);
    put(",\"handle\":%u", handle);
    send_to(to);
}

static void gatt_fail(db_web_listener_t to, uint64_t address, uint16_t handle, int error)
{
    begin("BluetoothGATTErrorResponse", address);
    put(",\"handle\":%u,\"error\":%d", handle, error);
    send_to(to);
}

static void connection_to(db_web_listener_t to, uint64_t address, bool connected, uint16_t mtu, int error)
{
    begin("BluetoothDeviceConnectionResponse", address);
    put(",\"connected\":%s,\"mtu\":%u,\"error\":%d", connected ? "true" : "false", mtu, error);
    send_to(to);
}

static void device_reply(db_web_listener_t to, const char *m, uint64_t address, const char *key, bool ok,
                         int error)
{
    begin(m, address);
    put(",\"%s\":%s,\"error\":%d", key, ok ? "true" : "false", error);
    send_to(to);
}

/* ESPHome's scanner state: 2 running, mode 0 passive or 1 active, configured active. */
static void scanner_state(db_web_listener_t to)
{
    s.out_len = 0;
    s.out_over = false;
    put("{\"t\":\"ble\",\"m\":\"BluetoothScannerStateResponse\",\"state\":2,\"mode\":%d,\"configured_mode\":"
        "1",
        s.passive ? 0 : 1);
    send_to(to);
}

static conn_t *by_address(uint64_t address)
{
    for (int i = 0; i < DB_BLE_CONNS; i++) {
        if (s.conn[i].phase != FREE && s.conn[i].address == address) {
            return &s.conn[i];
        }
    }
    return NULL;
}

static conn_t *by_handle(uint16_t handle)
{
    for (int i = 0; i < DB_BLE_CONNS; i++) {
        if (s.conn[i].phase >= SETUP && s.conn[i].handle == handle) {
            return &s.conn[i];
        }
    }
    return NULL;
}

static int listener(db_web_listener_t id, bool add)
{
    int empty = -1;
    for (int i = 0; i < LISTENERS; i++) {
        if (s.lis[i].id == id) {
            return i;
        }
        if (!s.lis[i].id && empty < 0) {
            empty = i;
        }
    }
    if (add && empty >= 0) {
        s.lis[empty] = (typeof(s.lis[0])){.id = id};
        return empty;
    }
    return -1;
}

/* Each Home Assistant sees the free slots and only its own connections, so that its allocated list is always
 * its limit minus the free slots, as bleak_esphome checks. */
static void send_slots(int li)
{
    int free = 0, own = 0;
    for (int i = 0; i < DB_BLE_CONNS; i++) {
        free += s.conn[i].phase == FREE;
        own += s.conn[i].phase != FREE && s.conn[i].owner == s.lis[li].id;
    }
    s.out_len = 0;
    s.out_over = false;
    put("{\"t\":\"ble\",\"m\":\"BluetoothConnectionsFreeResponse\",\"free\":%d,\"limit\":%d,\"allocated\":[",
        free, free + own);
    const char *comma = "";
    for (int i = 0; i < DB_BLE_CONNS; i++) {
        if (s.conn[i].phase != FREE && s.conn[i].owner == s.lis[li].id) {
            put("%s%llu", comma, (unsigned long long)s.conn[i].address);
            comma = ",";
        }
    }
    put("]");
    send_to(s.lis[li].id);
}

static void slots_changed(void)
{
    int open = 0;
    for (int i = 0; i < DB_BLE_CONNS; i++) {
        open += s.conn[i].phase == OPEN;
    }
    s.open = open;
    for (int i = 0; i < LISTENERS; i++) {
        if (s.lis[i].id && s.lis[i].slots) {
            send_slots(i);
        }
    }
}

static void conn_free(conn_t *c)
{
    heap_caps_free(c->gatt);
    if (s.connecting == c) {
        s.connecting = NULL;
    }
    memset(c, 0, sizeof(*c));
}

static void adv_flush(void)
{
    if (!s.adv_n) {
        return;
    }
    ble_npl_callout_stop(&s.adv_timer);
    memcpy(s.adv + s.adv_len, "]}", 3);
    for (int i = 0; i < LISTENERS; i++) {
        if (s.lis[i].id && s.lis[i].adverts && !db_web_send(s.lis[i].id, s.adv, true)) {
            s.dropped += s.adv_n;
        }
    }
    s.adv_n = 0;
}

static void on_adv_timer(struct ble_npl_event *ev)
{
    adv_flush();
}

static void adv_add(const struct ble_gap_disc_desc *d)
{
    s.adverts++;
    if (!s.adv_n) {
        s.adv_len = (size_t)sprintf(s.adv, "{\"t\":\"ble\",\"m\":\"adv\",\"a\":[");
        ble_npl_callout_reset(&s.adv_timer, ble_npl_time_ms_to_ticks32(ADV_MS));
    }
    s.adv_len += (size_t)sprintf(s.adv + s.adv_len, "%s[%llu,%u,%d,\"", s.adv_n ? "," : "",
                                 (unsigned long long)to_address(&d->addr), d->addr.type, d->rssi);
    size_t n = 0; /* legacy reports, at most 31 bytes: 16 of them take about 1.2 KB of ADV_MAX */
    if (mbedtls_base64_encode((unsigned char *)s.adv + s.adv_len, ADV_MAX - 3 - s.adv_len, &n, d->data,
                              d->length_data) == 0) {
        s.adv_len += n;
    }
    s.adv_len += (size_t)sprintf(s.adv + s.adv_len, "\"]");
    if (++s.adv_n == ADV_BATCH) {
        adv_flush();
    }
}

static int on_scan(struct ble_gap_event *e, void *arg);

static bool lan_carries(void)
{
    db_net_status_t n;
    db_net_status(&n);
    return n.lan_up && !n.lan_dead;
}

static void scan_update(void)
{
    bool want = !s.connecting;
    bool anyone = false;
    for (int i = 0; i < LISTENERS; i++) {
        anyone |= s.lis[i].id && s.lis[i].adverts;
    }
    want &= anyone;
    if (want && !ble_gap_disc_active()) {
        /* The C6 has one radio. With the traffic on WLAN it scans 30 ms of every 320, as ESPHome does over
         * Wi-Fi; that caught 2 to 6 of a peer's 150 adverts in 15 s. With LAN carrying it, WLAN only stands
         * by. */
        s.scan_lan = lan_carries();
        struct ble_gap_disc_params p = {
            .itvl = s.scan_lan ? 0x30 : 0x200, .window = 0x30, .passive = s.passive};
        int rc = ble_gap_disc(s.own_type, BLE_HS_FOREVER, &p, on_scan, NULL);
        if (rc) {
            ESP_LOGW(TAG, "scan: %d", rc);
            ble_npl_callout_reset(&s.scan_timer, ble_npl_time_ms_to_ticks32(1000));
        }
    } else if (!want && ble_gap_disc_active()) {
        ble_gap_disc_cancel();
    }
    if (!anyone) {
        adv_flush();
        s.passive = false; /* the next Home Assistant starts with the configured mode */
    }
}

static void on_scan_retry(struct ble_npl_event *ev)
{
    scan_update();
}

static int on_scan(struct ble_gap_event *e, void *arg)
{
    if (e->type == BLE_GAP_EVENT_DISC) {
        adv_add(&e->disc);
    } else if (e->type == BLE_GAP_EVENT_DISC_COMPLETE) {
        scan_update();
    }
    return 0;
}

/* All services in one message, not one each: a burst of them filled the socket, and a wait for room holds up
 * the web server. MSG_MAX fits the most discovery keeps. */
static void send_services(conn_t *c)
{
    gatt_t *g = c->gatt;
    begin("BluetoothGATTGetServicesResponse", c->address);
    put(",\"services\":[");
    for (int si = 0; si < g->nsvc; si++) {
        put("%s{", si ? "," : "");
        put_uuid(&g->svc[si].uuid);
        put(",\"handle\":%u,\"characteristics\":[", g->svc[si].start);
        const char *comma = "";
        for (int ci = 0; ci < g->nchr; ci++) {
            if (g->chr[ci].svc != si) {
                continue;
            }
            put("%s{", comma);
            put_uuid(&g->chr[ci].uuid);
            put(",\"handle\":%u,\"properties\":%u,\"descriptors\":[", g->chr[ci].val, g->chr[ci].props);
            const char *dcomma = "";
            for (int di = 0; di < g->ndsc; di++) {
                if (g->dsc[di].chr == ci) {
                    put("%s{", dcomma);
                    put_uuid(&g->dsc[di].uuid);
                    put(",\"handle\":%u}", g->dsc[di].handle);
                    dcomma = ",";
                }
            }
            put("]}");
            comma = ",";
        }
        put("]}");
    }
    put("]");
    heap_caps_free(c->gatt); /* Home Assistant caches them (REMOTE_CACHING) */
    c->gatt = NULL;
    if (!finish()) { /* Home Assistant fails at once instead of waiting for its timeout */
        gatt_fail(c->owner, c->address, 0, 0x85);
        return;
    }
    if (!db_web_send(c->owner, s.out,
                     false)) { /* a "done" alone would be cached as a device without services */
        s.dropped++;
        gatt_fail(c->owner, c->address, 0, 0x85);
        return;
    }
    begin("BluetoothGATTGetServicesDoneResponse", c->address);
    send_to(c->owner);
}

static void open_conn(conn_t *c)
{
    c->phase = OPEN;
    connection_to(c->owner, c->address, true, c->mtu, 0);
    slots_changed();
}

/* Ends a link; its disconnect event answers and frees the slot. One NimBLE no longer has is freed at once. */
static void drop(conn_t *c)
{
    if (ble_gap_terminate(c->handle, BLE_ERR_REM_USER_CONN_TERM) == BLE_HS_ENOTCONN) {
        connection_to(c->owner, c->address, false, 0, 0x16);
        conn_free(c);
        slots_changed();
    }
}

static void disc_done(conn_t *c, int rc)
{
    c->discovering = false;
    if (!rc && c->gatt && c->gatt->over) { /* the link stays, only the table is refused */
        ESP_LOGW(TAG, "discovery: more services, characteristics or descriptors than kept");
        heap_caps_free(c->gatt);
        c->gatt = NULL;
        bool asked = c->phase != SETUP || c->want_services;
        if (c->phase == SETUP) {
            open_conn(c);
        }
        if (asked) {
            gatt_fail(c->owner, c->address, 0, gatt_error(BLE_HS_ENOMEM));
        }
        c->want_services = false;
        return;
    }
    if (rc) {
        ESP_LOGW(TAG, "discovery: %d", rc);
        heap_caps_free(c->gatt);
        c->gatt = NULL;
        if (c->phase == SETUP) {
            drop(c);
        } else {
            gatt_fail(c->owner, c->address, 0, gatt_error(rc));
        }
    } else if (c->phase == SETUP) {
        open_conn(c);
        if (c->want_services) {
            send_services(c);
        }
    } else {
        send_services(c);
    }
    c->want_services = false;
}

static int on_dsc(uint16_t h, const struct ble_gatt_error *err, uint16_t chr_val,
                  const struct ble_gatt_dsc *dsc, void *arg);

static void next_dscs(conn_t *c)
{
    gatt_t *g = c->gatt;
    for (; g->step < g->nchr; g->step++) {
        int i = g->step;
        bool last = i + 1 == g->nchr || g->chr[i + 1].svc != g->chr[i].svc;
        uint16_t end = last ? g->svc[g->chr[i].svc].end : g->chr[i + 1].def - 1;
        if (end > g->chr[i].val) {
            int rc = ble_gattc_disc_all_dscs(c->handle, g->chr[i].val, end, on_dsc, NULL);
            if (rc) {
                disc_done(c, rc);
            }
            return;
        }
    }
    disc_done(c, 0);
}

static int on_dsc(uint16_t h, const struct ble_gatt_error *err, uint16_t chr_val,
                  const struct ble_gatt_dsc *dsc, void *arg)
{
    conn_t *c = by_handle(h);
    if (!c || !c->gatt) {
        return BLE_HS_EDONE;
    }
    gatt_t *g = c->gatt;
    if (err->status == 0) {
        if (g->ndsc < DSC_MAX) {
            g->dsc[g->ndsc].uuid = dsc->uuid;
            g->dsc[g->ndsc].handle = dsc->handle;
            g->dsc[g->ndsc++].chr = (uint8_t)g->step;
        } else {
            g->over = true;
        }
        return 0;
    }
    if (err->status != BLE_HS_EDONE) {
        disc_done(c, err->status);
        return 0;
    }
    g->step++;
    next_dscs(c);
    return 0;
}

static int on_chr(uint16_t h, const struct ble_gatt_error *err, const struct ble_gatt_chr *chr, void *arg);

static void next_chrs(conn_t *c)
{
    gatt_t *g = c->gatt;
    if (g->step < g->nsvc) {
        int rc = ble_gattc_disc_all_chrs(c->handle, g->svc[g->step].start, g->svc[g->step].end, on_chr, NULL);
        if (rc) {
            disc_done(c, rc);
        }
        return;
    }
    g->step = 0;
    next_dscs(c);
}

static int on_chr(uint16_t h, const struct ble_gatt_error *err, const struct ble_gatt_chr *chr, void *arg)
{
    conn_t *c = by_handle(h);
    if (!c || !c->gatt) {
        return BLE_HS_EDONE;
    }
    gatt_t *g = c->gatt;
    if (err->status == 0) {
        if (g->nchr < CHR_MAX) {
            g->chr[g->nchr].uuid = chr->uuid;
            g->chr[g->nchr].def = chr->def_handle;
            g->chr[g->nchr].val = chr->val_handle;
            g->chr[g->nchr].props = chr->properties;
            g->chr[g->nchr++].svc = (uint8_t)g->step;
        } else {
            g->over = true;
        }
        return 0;
    }
    if (err->status != BLE_HS_EDONE) {
        disc_done(c, err->status);
        return 0;
    }
    g->step++;
    next_chrs(c);
    return 0;
}

static int on_svc(uint16_t h, const struct ble_gatt_error *err, const struct ble_gatt_svc *svc, void *arg)
{
    conn_t *c = by_handle(h);
    if (!c || !c->gatt) {
        return BLE_HS_EDONE;
    }
    gatt_t *g = c->gatt;
    if (err->status == 0) {
        if (g->nsvc < SVC_MAX) {
            g->svc[g->nsvc].uuid = svc->uuid;
            g->svc[g->nsvc].start = svc->start_handle;
            g->svc[g->nsvc++].end = svc->end_handle;
        } else {
            g->over = true;
        }
        return 0;
    }
    if (err->status != BLE_HS_EDONE) {
        disc_done(c, err->status);
        return 0;
    }
    g->step = 0;
    next_chrs(c);
    return 0;
}

static void discover(conn_t *c)
{
    c->discovering = true;
    c->gatt = heap_caps_calloc(1, sizeof(gatt_t), MALLOC_CAP_SPIRAM);
    int rc = c->gatt ? ble_gattc_disc_all_svcs(c->handle, on_svc, NULL) : BLE_HS_ENOMEM;
    if (rc) {
        disc_done(c, rc);
    }
}

static void setup(conn_t *c, uint16_t mtu)
{
    c->mtu = mtu;
    if (c->cache) {
        open_conn(c);
    } else {
        discover(c);
    }
}

static int on_mtu(uint16_t h, const struct ble_gatt_error *err, uint16_t mtu, void *arg)
{
    conn_t *c = by_handle(h);
    /* ENOTCONN: the link is going, its disconnect follows; a new procedure now would outlive it */
    if (c && c->phase == SETUP && err->status != BLE_HS_ENOTCONN) {
        setup(c, err->status == 0 ? mtu : BLE_ATT_MTU_DFLT);
    }
    return 0;
}

static void connect_next(void);

static bool link_to(uint16_t handle, const ble_addr_t *addr)
{
    struct ble_gap_conn_desc d;
    /* a bonded device with a private address: Home Assistant names the address it heard */
    return ble_gap_conn_find(handle, &d) == 0 &&
           (ble_addr_cmp(&d.peer_ota_addr, addr) == 0 || ble_addr_cmp(&d.peer_id_addr, addr) == 0);
}

static int on_conn(struct ble_gap_event *e, void *arg)
{
    conn_t *c;
    switch (e->type) {
    case BLE_GAP_EVENT_CONNECT:
        c = s.connecting;
        if (!c || (e->connect.status == 0 && !link_to(e->connect.conn_handle, &c->addr))) {
            if (e->connect.status == 0) { /* a link given up on above: its event came after all */
                ble_gap_terminate(e->connect.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
            }
            break;
        }
        ble_npl_callout_stop(&s.connect_timer);
        s.connecting = NULL;
        if (e->connect.status == 0 && c->cancelled) {
            c->phase = SETUP;
            c->handle = e->connect.conn_handle;
            drop(c); /* its disconnect answers and frees the slot */
        } else if (e->connect.status == 0) {
            c->phase = SETUP;
            c->handle = e->connect.conn_handle;
            if (ble_gattc_exchange_mtu(c->handle, on_mtu, NULL) != 0) {
                setup(c, ble_att_mtu(c->handle)); /* the peer asked first: it is exchanged already */
            }
        } else {
            connection_to(c->owner, c->address, false, 0, hci_reason(e->connect.status));
            conn_free(c);
            slots_changed();
        }
        connect_next();
        break;
    case BLE_GAP_EVENT_DISCONNECT:
        c = by_handle(e->disconnect.conn.conn_handle);
        if (c) {
            connection_to(c->owner, c->address, false, 0, hci_reason(e->disconnect.reason));
            conn_free(c);
            slots_changed();
        }
        break;
    case BLE_GAP_EVENT_NOTIFY_RX:
        c = by_handle(e->notify_rx.conn_handle);
        for (int i = 0; c && c->phase == OPEN && i < NOTIFY_MAX; i++) {
            if (c->notify[i] == e->notify_rx.attr_handle) {
                static uint8_t data[DATA_MAX];
                uint16_t n = OS_MBUF_PKTLEN(e->notify_rx.om);
                n = n < DATA_MAX ? n : DATA_MAX;
                os_mbuf_copydata(e->notify_rx.om, 0, n, data);
                begin("BluetoothGATTNotifyDataResponse", c->address);
                put(",\"handle\":%u", e->notify_rx.attr_handle);
                put_data(data, n);
                /* dropped under load, as ESPHome does: waiting would hold up the whole host task */
                if (finish() && !db_web_send(c->owner, s.out, true)) {
                    s.dropped++;
                }
                break;
            }
        }
        break;
    case BLE_GAP_EVENT_ENC_CHANGE:
        c = by_handle(e->enc_change.conn_handle);
        if (c && c->pairing) {
            c->pairing = false;
            int st = e->enc_change.status;
            device_reply(c->owner, "BluetoothDevicePairingResponse", c->address, "paired", st == 0,
                         st > 0xff ? st & 0xff : st); /* the SMP or HCI reason */
        }
        break;
    case BLE_GAP_EVENT_REPEAT_PAIRING: { /* the peer lost our bond: forget it and pair again */
        struct ble_gap_conn_desc d;
        if (ble_gap_conn_find(e->repeat_pairing.conn_handle, &d) == 0) {
            ble_store_util_delete_peer(&d.peer_id_addr);
        }
        return BLE_GAP_REPEAT_PAIRING_RETRY;
    }
    case BLE_GAP_EVENT_MTU:
        c = by_handle(e->mtu.conn_handle);
        if (c) {
            c->mtu = e->mtu.value;
        }
        break;
    default:
        break;
    }
    return 0;
}

/* IDF 6.1's NimBLE sends the connect event only once the link layer has read the peer's features and version.
 * In about one of four quick reconnects to the bench peer one of those reads never ended: no event came, not
 * even for the link's end, and the slot stayed taken for good. So while a connect runs this checks every
 * second: once NimBLE no longer initiates and still no event came, a link that is up is ended and the connect
 * fails. A connect that outlives NimBLE's own timeout makes the host and the controller start over. */
static void on_connect_watch(struct ble_npl_event *ev)
{
    conn_t *c = s.connecting;
    if (!c) {
        return;
    }
    bool initiating = ble_gap_conn_active();
    bool late = esp_timer_get_time() - s.connect_us > (CONNECT_MS + 5000) * 1000LL;
    s.connect_idle = initiating ? 0 : s.connect_idle + 1;
    if (!late && s.connect_idle < 3) {
        ble_npl_callout_reset(&s.connect_timer, ble_npl_time_ms_to_ticks32(1000));
        return;
    }
    struct ble_gap_conn_desc d;
    bool link = ble_gap_conn_find_by_addr(&c->addr, &d) == 0;
    ESP_LOGW(TAG, "a connect got no event%s",
             link   ? ", ending its link"
             : late ? ", resetting the host"
                    : "");
    s.stuck++;
    if (link) {
        ble_gap_terminate(d.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
    }
    connection_to(c->owner, c->address, false, 0, 0x3e);
    conn_free(c);
    slots_changed();
    if (late && !link) {
        ble_hs_sched_reset(BLE_HS_ETIMEOUT);
    } else {
        connect_next();
    }
}

static void connect_next(void)
{
    while (!s.connecting) {
        conn_t *c = NULL;
        for (int i = 0; i < DB_BLE_CONNS && !c; i++) {
            c = s.conn[i].phase == QUEUED ? &s.conn[i] : NULL;
        }
        if (!c) {
            break;
        }
        if (ble_gap_disc_active()) {
            ble_gap_disc_cancel();
        }
        int rc = ble_gap_connect(s.own_type, &c->addr, CONNECT_MS, NULL, on_conn, NULL);
        if (rc == 0) {
            c->phase = CONNECTING;
            s.connecting = c;
            s.connect_us = esp_timer_get_time();
            s.connect_idle = 0;
            ble_npl_callout_reset(&s.connect_timer, ble_npl_time_ms_to_ticks32(1000));
        } else {
            connection_to(c->owner, c->address, false, 0, hci_reason(rc));
            conn_free(c);
            slots_changed();
        }
    }
    scan_update();
}

static int on_read(uint16_t h, const struct ble_gatt_error *err, struct ble_gatt_attr *attr, void *arg)
{
    op_t *op = arg;
    conn_t *c = by_handle(h);
    bool full = false;
    if (err->status == 0 && attr) {
        uint16_t n = OS_MBUF_PKTLEN(attr->om);
        n = n < DATA_MAX - op->len ? n : DATA_MAX - op->len;
        os_mbuf_copydata(attr->om, 0, n, op->buf + op->len);
        op->len += n;
        /* ATT values end at 512 bytes; a peer that answers every blob read in full would read on forever */
        full = op->len == DATA_MAX;
        if (!full) {
            return 0;
        }
    }
    if (c && (err->status == BLE_HS_EDONE || full)) {
        begin("BluetoothGATTReadResponse", c->address);
        put(",\"handle\":%u", op->handle);
        put_data(op->buf, op->len);
        send_to(c->owner);
    } else if (c) {
        gatt_fail(c->owner, c->address, op->handle, gatt_error(err->status));
    }
    heap_caps_free(op);
    return full ? BLE_HS_EDONE : 0; /* non-zero ends the procedure */
}

static int on_write(uint16_t h, const struct ble_gatt_error *err, struct ble_gatt_attr *attr, void *arg)
{
    op_t *op = arg;
    conn_t *c = by_handle(h);
    if (c && err->status == 0) {
        gatt_reply(c->owner, "BluetoothGATTWriteResponse", c->address, op->handle);
    } else if (c) {
        gatt_fail(c->owner, c->address, op->handle, gatt_error(err->status));
    }
    heap_caps_free(op);
    return 0;
}

static void gatt_op(const req_t *r, conn_t *c)
{
    int rc = 0;
    if (r->kind == R_WRITE && !r->flag && !r->descriptor) {
        rc = ble_gattc_write_no_rsp_flat(c->handle, r->handle, r->data, r->len); /* no answer, as ESPHome */
    } else {
        op_t *op = heap_caps_calloc(1, sizeof(op_t), MALLOC_CAP_SPIRAM);
        if (!op) {
            rc = BLE_HS_ENOMEM;
        } else if (r->kind == R_READ) {
            op->handle = r->handle;
            rc = ble_gattc_read_long(c->handle, r->handle, 0, on_read, op);
        } else {
            op->handle = r->handle;
            if (r->len <= c->mtu - 3) {
                rc = ble_gattc_write_flat(c->handle, r->handle, r->data, r->len, on_write, op);
            } else {
                struct os_mbuf *om = ble_hs_mbuf_from_flat(r->data, r->len);
                rc = om ? ble_gattc_write_long(c->handle, r->handle, 0, om, on_write, op) : BLE_HS_ENOMEM;
            }
        }
        if (rc) {
            heap_caps_free(op);
        }
    }
    if (rc) {
        gatt_fail(c->owner, c->address, r->handle, gatt_error(rc));
    }
}

static void notify_op(const req_t *r, conn_t *c)
{
    int at = -1;
    for (int i = 0; i < NOTIFY_MAX; i++) {
        if (c->notify[i] == r->handle || (at < 0 && !c->notify[i])) {
            at = i;
        }
        if (c->notify[i] == r->handle) {
            break;
        }
    }
    if (at < 0) {
        gatt_fail(c->owner, c->address, r->handle, 0x85);
        return;
    }
    /* Home Assistant writes the CCCD itself; this only lets the notifications through */
    c->notify[at] = r->flag ? r->handle : 0;
    gatt_reply(c->owner, "BluetoothGATTNotifyResponse", c->address, r->handle);
}

static void device_request(const req_t *r, conn_t *c)
{
    enum { DISCONNECT = 1, PAIR, UNPAIR, CONNECT_WITH_CACHE, CONNECT_WITHOUT_CACHE, CLEAR_CACHE };
    bool open = c && c->owner == r->from && c->phase == OPEN;
    if (r->type == PAIR) {
        int rc = open ? ble_gap_security_initiate(c->handle) : BLE_HS_ENOTCONN;
        if (rc == 0 || rc == BLE_HS_EALREADY) { /* EALREADY: a pairing runs already, its end answers */
            c->pairing = true;
        } else {
            device_reply(r->from, "BluetoothDevicePairingResponse", r->address, "paired", false,
                         gatt_error(rc));
        }
        return;
    }
    if (r->type == UNPAIR) { /* the bond goes, a link stays: Home Assistant ends it itself */
        if (c && c->owner != r->from) {
            device_reply(r->from, "BluetoothDeviceUnpairingResponse", r->address, "success", false, -1);
            return;
        }
        bool ok = true;
        for (int type = BLE_ADDR_PUBLIC; type <= BLE_ADDR_RANDOM; type++) {
            ble_addr_t a = to_addr(r->address, type);
            int rc = ble_store_util_delete_peer(&a);
            ok &= rc == 0 || rc == BLE_HS_ENOENT;
        }
        struct ble_gap_conn_desc
            d; /* NimBLE keeps the bond under the identity, not the private address heard */
        if (c && c->phase >= SETUP && ble_gap_conn_find(c->handle, &d) == 0) {
            int rc = ble_store_util_delete_peer(&d.peer_id_addr);
            ok &= rc == 0 || rc == BLE_HS_ENOENT;
        }
        device_reply(r->from, "BluetoothDeviceUnpairingResponse", r->address, "success", ok, ok ? 0 : 0x85);
        return;
    }
    if (r->type == CLEAR_CACHE) { /* nothing to clear: Home Assistant keeps the services (REMOTE_CACHING) */
        device_reply(r->from, "BluetoothDeviceClearCacheResponse", r->address, "success", true, 0);
        return;
    }
    if (r->type == DISCONNECT) {
        if (!c || c->owner != r->from) {
            connection_to(r->from, r->address, false, 0, 0);
        } else if (c->phase == QUEUED) {
            connection_to(c->owner, c->address, false, 0, 0);
            conn_free(c);
            slots_changed();
        } else if (c->phase == CONNECTING) {
            c->cancelled = true;
            ble_gap_conn_cancel(); /* the connect event answers */
        } else {
            drop(c);
        }
        return;
    }
    if (r->type != CONNECT_WITH_CACHE && r->type != CONNECT_WITHOUT_CACHE) {
        return; /* not logged: a client could fill the log */
    }
    if (c) {
        bool mine = c->owner == r->from && c->phase == OPEN;
        connection_to(r->from, r->address, mine, mine ? c->mtu : 0,
                      mine ? 0 : 0x0c); /* 0x0c: not allowed now */
        return;
    }
    for (int i = 0; i < DB_BLE_CONNS && !c; i++) {
        c = s.conn[i].phase == FREE ? &s.conn[i] : NULL;
    }
    if (!c) {
        connection_to(r->from, r->address, false, 0, 0x09); /* connection limit exceeded */
        return;
    }
    *c = (conn_t){.phase = QUEUED,
                  .owner = r->from,
                  .addr = to_addr(r->address, r->addr_type),
                  .address = r->address,
                  .cache = r->type == CONNECT_WITH_CACHE};
    slots_changed();
    connect_next();
}

static void forget(db_web_listener_t id)
{
    int li = listener(id, false);
    if (li >= 0) {
        s.lis[li].id = 0;
    }
    for (int i = 0; i < DB_BLE_CONNS; i++) {
        conn_t *c = &s.conn[i];
        if (c->phase == FREE || c->owner != id) {
            continue;
        }
        if (c->phase == QUEUED) {
            conn_free(c);
        } else if (c->phase == CONNECTING) {
            c->cancelled = true;
            ble_gap_conn_cancel();
        } else {
            drop(c);
        }
    }
    slots_changed();
    scan_update();
}

static void handle(const req_t *r)
{
    if (!db_web_listener_alive(r->from)) {
        return; /* it left after sending: nothing may come to belong to it */
    }
    conn_t *c = r->address ? by_address(r->address) : NULL;
    int li;
    switch (r->kind) {
    case R_SUB:
    case R_UNSUB:
        li = listener(r->from, r->kind == R_SUB);
        if (li >= 0) {
            s.lis[li].adverts = r->kind == R_SUB;
        }
        if (li >= 0 && r->kind == R_SUB) {
            scanner_state(r->from); /* Home Assistant takes it as the sign that the subscription landed */
        }
        scan_update();
        break;
    case R_MODE:
        s.passive = r->type == 0;
        if (ble_gap_disc_active()) {
            ble_gap_disc_cancel(); /* starts again with the new mode */
            scan_update();
        }
        for (int i = 0; i < LISTENERS; i++) {
            if (s.lis[i].id && s.lis[i].adverts) {
                scanner_state(s.lis[i].id);
            }
        }
        break;
    case R_PARAMS: {
        struct ble_gap_upd_params p = {.itvl_min = r->params[0],
                                       .itvl_max = r->params[1],
                                       .latency = r->params[2],
                                       .supervision_timeout = r->params[3]};
        int rc = c && c->owner == r->from && c->phase == OPEN ? ble_gap_update_params(c->handle, &p)
                                                              : BLE_HS_ENOTCONN;
        begin("BluetoothSetConnectionParamsResponse", r->address);
        put(",\"error\":%d", rc ? gatt_error(rc) : 0);
        send_to(r->from);
        break;
    }
    case R_SLOTS:
        li = listener(r->from, true);
        if (li >= 0) {
            s.lis[li].slots = true;
            send_slots(li);
        }
        break;
    case R_DEVICE:
        device_request(r, c);
        break;
    default:
        if (!c || c->owner != r->from || c->phase < SETUP) {
            gatt_fail(r->from, r->address, r->handle, -1); /* not connected */
        } else if (r->kind == R_SERVICES) {
            if (c->discovering) {
                c->want_services =
                    true; /* sent when it ends: half a table would stay in Home Assistant's cache */
            } else if (c->gatt) {
                send_services(c);
            } else if (c->phase == OPEN) {
                discover(c);
            } else {
                gatt_fail(r->from, r->address, 0, -1);
            }
        } else if (r->kind == R_NOTIFY) {
            notify_op(r, c);
        } else {
            gatt_op(r, c);
        }
    }
}

static void on_net(struct ble_npl_event *ev)
{
    if (ble_gap_disc_active() && lan_carries() != s.scan_lan) {
        ble_gap_disc_cancel();
        scan_update();
    }
}

void db_ble_net_changed(void)
{
    if (s.state == ST_ON) {
        ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &s.net);
    }
}

static void on_wake(struct ble_npl_event *ev)
{
    for (int i = 0; i < DB_WEB_LISTENERS; i++) {
        db_web_listener_t id = __atomic_exchange_n(&s.gone[i], 0, __ATOMIC_ACQUIRE);
        if (id) {
            forget(id);
        }
    }
    /* and whatever a gone notice did not reach: one for a slot can overwrite another before this runs */
    for (int i = 0; i < LISTENERS; i++) {
        if (s.lis[i].id && !db_web_listener_alive(s.lis[i].id)) {
            forget(s.lis[i].id);
        }
    }
    for (int i = 0; i < DB_BLE_CONNS; i++) {
        if (s.conn[i].phase != FREE && !db_web_listener_alive(s.conn[i].owner)) {
            forget(s.conn[i].owner);
        }
    }
    req_t *r;
    while (xQueueReceive(s.requests, (void *)&r, 0) == pdTRUE) {
        handle(r);
        heap_caps_free(r);
    }
}

/* From the web server's task: queued for the host task, which owns all the state. */
static void submit(req_t *r)
{
    if (xQueueSend(s.requests, (const void *)&r, 0) != pdTRUE) {
        ESP_LOGW(TAG, "request queue full");
        __atomic_add_fetch(&s.dropped, 1, __ATOMIC_RELAXED); /* the web server's task, not the host's */
        heap_caps_free(r);
        return;
    }
    ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &s.wake);
}

static uint64_t number(const cJSON *msg, const char *key)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(msg, key);
    if (cJSON_IsString(v)) { /* protobuf's JSON writes 64-bit numbers as text */
        return v->valuestring[0] == '-' ? 0 : strtoull(v->valuestring, NULL, 10);
    }
    return cJSON_IsNumber(v) && v->valuedouble >= 0 && v->valuedouble < 18446744073709551616.0
               ? (uint64_t)v->valuedouble
               : 0;
}

static bool on_message(db_web_listener_t from, const cJSON *msg)
{
    static const struct {
        const char *m;
        kind_t kind;
        bool descriptor;
    } names[] = {
        {"SubscribeBluetoothLEAdvertisementsRequest", R_SUB, false},
        {"UnsubscribeBluetoothLEAdvertisementsRequest", R_UNSUB, false},
        {"SubscribeBluetoothConnectionsFreeRequest", R_SLOTS, false},
        {"BluetoothDeviceRequest", R_DEVICE, false},
        {"BluetoothGATTGetServicesRequest", R_SERVICES, false},
        {"BluetoothGATTReadRequest", R_READ, false},
        {"BluetoothGATTReadDescriptorRequest", R_READ, true},
        {"BluetoothGATTWriteRequest", R_WRITE, false},
        {"BluetoothGATTWriteDescriptorRequest", R_WRITE, true},
        {"BluetoothGATTNotifyRequest", R_NOTIFY, false},
        {"BluetoothScannerSetModeRequest", R_MODE, false},
        {"BluetoothSetConnectionParamsRequest", R_PARAMS, false},
    };
    /* A flood is dropped here, before it turns into answers. One far beyond what Home Assistant sends closes
     * the socket: while a client sends faster than the server reads, its receive window (some 25 KB, up to 47
     * KB measured) sits in internal RAM. */
    static struct {
        db_web_listener_t id;
        int64_t second;
        int n;
    } rate[DB_WEB_LISTENERS];
    int slot = (int)(from >> 24) - 1;
    int64_t second = esp_timer_get_time() / 1000000;
    if (slot >= 0 && slot < DB_WEB_LISTENERS) {
        if (rate[slot].id != from || rate[slot].second != second) {
            rate[slot].id = from;
            rate[slot].second = second;
            rate[slot].n = 0;
        }
        if (++rate[slot].n > RATE) {
            return rate[slot].n <= 4 * RATE;
        }
    }
    const cJSON *m = cJSON_GetObjectItemCaseSensitive(msg, "m");
    int k = -1;
    for (size_t i = 0; cJSON_IsString(m) && i < sizeof(names) / sizeof(names[0]); i++) {
        if (strcmp(m->valuestring, names[i].m) == 0) {
            k = (int)i;
        }
    }
    if (k < 0 || !s.requests) {
        return true;
    }
    const cJSON *data = cJSON_GetObjectItemCaseSensitive(msg, "data");
    const unsigned char *b64 = cJSON_IsString(data) ? (const unsigned char *)data->valuestring : NULL;
    size_t len = 0;
    /* with no room it only tells the length it needs */
    if (b64 && *b64 &&
        (mbedtls_base64_decode(NULL, 0, &len, b64, strlen((const char *)b64)) !=
             MBEDTLS_ERR_BASE64_BUFFER_TOO_SMALL ||
         len > DATA_MAX)) {
        return true;
    }
    req_t *r = heap_caps_calloc(1, sizeof(req_t) + len, MALLOC_CAP_SPIRAM);
    if (!r) {
        return true;
    }
    r->kind = names[k].kind;
    r->descriptor = names[k].descriptor;
    r->from = from;
    r->address = number(msg, "address") & 0xffffffffffffULL; /* 48 bits; 0 names no device */
    if (!r->address && r->kind >= R_DEVICE && r->kind != R_MODE) {
        heap_caps_free(r);
        return true;
    }
    r->type = (int)number(msg, r->kind == R_MODE ? "mode" : "request_type");
    static const char *const params[] = {"min_interval", "max_interval", "latency", "timeout"};
    for (int i = 0; i < 4; i++) {
        r->params[i] = (uint16_t)number(msg, params[i]);
    }
    r->addr_type = (int)number(msg, "address_type");
    r->handle = (uint16_t)number(msg, "handle");
    r->flag =
        cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(msg, r->kind == R_NOTIFY ? "enable" : "response"));
    if (len && mbedtls_base64_decode(r->data, len, &len, b64, strlen((const char *)b64)) == 0) {
        r->len = (uint16_t)len;
    }
    submit(r);
    return true;
}

/* Under the web socket's lock: only noted, per listener slot, so it is never lost to a full queue. */
static void on_gone(db_web_listener_t who)
{
    int slot = (int)(who >> 24) - 1;
    if (s.requests && slot >= 0 && slot < DB_WEB_LISTENERS) {
        __atomic_store_n(&s.gone[slot], who, __ATOMIC_RELEASE);
        ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &s.wake);
    }
}

static void on_sync(void)
{
    ble_hs_id_infer_auto(0, &s.own_type);
    uint8_t a[6];
    ble_hs_id_copy_addr(BLE_ADDR_PUBLIC, a, NULL);
    snprintf(s.address, sizeof(s.address), "%02x:%02x:%02x:%02x:%02x:%02x", a[5], a[4], a[3], a[2], a[1],
             a[0]);
    s.state = ST_ON;
    ESP_LOGI(TAG, "proxy on, %s", s.address);
    connect_next(); /* also what was queued before a host reset */
}

static void on_reset(int reason)
{
    ESP_LOGW(TAG, "host reset: %d", reason);
    s.state = ST_ERROR;
}

static void host_task(void *arg)
{
    nimble_port_run();
    nimble_port_freertos_deinit();
}

static void start_task(void *arg)
{
    /* The C6 tells what it can once its transport is up, a few seconds after the start. */
    uint8_t caps = 0;
    for (int i = 0; i < 300 && !caps; i++) {
        vTaskDelay(pdMS_TO_TICKS(100));
        caps = eh_host_mcu_transport_get_capabilities();
    }
    if (!(caps & ESP_BT_SDIO_SUPPORT)) {
        ESP_LOGW(TAG, "the C6 firmware has no Bluetooth (capabilities 0x%02x)", caps);
        s.state = ST_NO_BT;
        vTaskDelete(NULL);
    }
    s.requests = xQueueCreate(REQUESTS, sizeof(req_t *));
    s.adv = heap_caps_malloc(ADV_MAX, MALLOC_CAP_SPIRAM);
    s.out = heap_caps_malloc(MSG_MAX, MALLOC_CAP_SPIRAM);
    esp_hosted_bt_host_stack_cfg_t cfg = ESP_HOSTED_BT_HOST_STACK_CONFIG_DEFAULT();
    esp_err_t err = s.requests && s.adv && s.out ? esp_hosted_bt_host_stack_setup(&cfg) : ESP_ERR_NO_MEM;
    if (err == ESP_OK) {
        err = nimble_port_init();
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "start: %s", esp_err_to_name(err));
        s.state = ST_ERROR;
        vTaskDelete(NULL);
    }
    ble_npl_event_init(&s.wake, on_wake, NULL);
    ble_npl_event_init(&s.net, on_net, NULL);
    ble_npl_callout_init(&s.adv_timer, nimble_port_get_dflt_eventq(), on_adv_timer, NULL);
    ble_npl_callout_init(&s.connect_timer, nimble_port_get_dflt_eventq(), on_connect_watch, NULL);
    ble_npl_callout_init(&s.scan_timer, nimble_port_get_dflt_eventq(), on_scan_retry, NULL);
    /* pairing as ESPHome does it: no display or keys, so "just works", bonds kept in NVS */
    ble_hs_cfg.sm_io_cap = BLE_HS_IO_NO_INPUT_OUTPUT;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;
    ble_store_config_init();
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.reset_cb = on_reset;
    static const db_web_channel_t channel = {.type = "ble", .message = on_message, .gone = on_gone};
    db_web_channel(&channel);
    nimble_port_freertos_init(host_task);
    vTaskDelete(NULL);
}

void db_ble_start(void)
{
    if (!db_config()->bluetooth_proxy) {
        return;
    }
    s.state = ST_STARTING;
    if (xTaskCreate(start_task, "ble_start", 3072, NULL, 3, NULL) != pdPASS) {
        s.state = ST_ERROR;
    }
}

void db_ble_status(db_json_t *j, bool live)
{
    db_json_obj_open(j, "bluetooth_proxy");
    db_json_str(j, "state", state_names[s.state]);
    if (s.address[0]) {
        db_json_str(j, "address", s.address);
    }
    db_json_int(j, "connections", s.open);
    db_json_int(j, "limit", DB_BLE_CONNS);
    if (live) {
        db_json_int(j, "adverts", s.adverts);
        db_json_int(j, "dropped", s.dropped);
        db_json_int(j, "connects_stuck", s.stuck);
    }
    db_json_obj_close(j);
}
