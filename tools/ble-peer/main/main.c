/* BLE peer for the Bluetooth proxy bench tests: a SwitchBot Bot, a BTHome thermometer and a test service, on a
 * second ESP32-P4 board whose C6 gives it BLE over esp_hosted. Lines starting with "PEER " on the console are what
 * tools/tests/test_ble.py reads; it sends the commands in console() the same way. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "driver/uart.h"
#include "esp_hosted.h"
#include "esp_hosted_bt_host_stack.h"
#include "esp_partition.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "host/ble_hs.h"
#include "host/ble_store.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "nvs_flash.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
#include "eh_host_mcu_transport_init_event.h"

void ble_store_config_init(void);

#define say(fmt, ...) printf("PEER " fmt "\n", ##__VA_ARGS__)

#define SB_UUID(b0) BLE_UUID128_INIT(0x1b, 0xc5, 0xd5, 0xa5, 0x02, 0x00, 0xb8, 0x9f, 0xe6, 0x11, 0x4d, 0x22, b0, 0x0d, 0xa2, 0xcb)
#define SB_CHR(b0)  BLE_UUID128_INIT(0x1b, 0xc5, 0xd5, 0xa5, 0x02, 0x00, 0xb8, 0x9f, 0xe6, 0x11, 0x4d, 0x22, b0, 0x00, 0xa2, 0xcb)
/* a0b4xxxx-926d-4d61-98df-8c5c62ee53b3 */
#define T_UUID(n) BLE_UUID128_INIT(0xb3, 0x53, 0xee, 0x62, 0x5c, 0x8c, 0xdf, 0x98, 0x61, 0x4d, 0x6d, 0x92, n, 0x00, 0xb4, 0xa0)

static const ble_uuid128_t sb_svc = SB_UUID(0x00), sb_tx = SB_CHR(0x02), sb_rx = SB_CHR(0x03);
static const ble_uuid128_t t_svc = T_UUID(1), t_echo = T_UUID(2), t_big = T_UUID(3), t_flood = T_UUID(4),
                           t_secret = T_UUID(5), t_many = T_UUID(6);

#define CONNS 5
#define IDS   5   /* advertising sets: the public address with SwitchBot and BTHome, and 4 random ones */
#define MANY  100 /* characteristics in one service: its discovery answer is over 8 KB */
static bool drop_soon; /* "dropsoon 1": every new link ends at once, in the middle of its discovery */
static bool storm;     /* "storm 1": every set advertises every 20 ms */
static uint16_t h_rx, h_echo, h_big, h_flood;
static struct {
    bool used;
    uint16_t handle;
    bool sub_rx, sub_echo, sub_flood;
} conn[CONNS];
static uint8_t echo_val[244];
static uint16_t echo_len;
static int16_t temp_centi = 2150;
static uint8_t pid;
static int flood_rate;
static uint32_t flood_sent, notify_errors;

static int slot(uint16_t handle)
{
    for (int i = 0; i < CONNS; i++) {
        if (conn[i].used && conn[i].handle == handle) {
            return i;
        }
    }
    return -1;
}

static void hex(const uint8_t *p, int n, char *out)
{
    for (int i = 0; i < n; i++) {
        sprintf(out + 2 * i, "%02x", p[i]);
    }
    out[2 * n] = 0;
}

static bool notify(uint16_t c, uint16_t attr, const void *data, uint16_t len)
{
    struct os_mbuf *om = ble_hs_mbuf_from_flat(data, len);
    int rc = om ? ble_gatts_notify_custom(c, attr, om) : BLE_HS_ENOMEM;
    notify_errors += rc != 0; /* counted, not printed: at 200/s the console would hold up the flood */
    return rc == 0;
}

static int sb_access(uint16_t c, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR) {
        return BLE_ATT_ERR_READ_NOT_PERMITTED;
    }
    uint8_t cmd[32];
    uint16_t n = 0;
    ble_hs_mbuf_to_flat(ctxt->om, cmd, sizeof cmd, &n);
    char h[65];
    hex(cmd, n, h);
    say("bot %s", h);
    static const uint8_t ok[] = {0x01};
    static const uint8_t info[] = {0x01, 100, 64, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    int i = slot(c);
    if (i >= 0 && conn[i].sub_rx) {
        if (n >= 2 && cmd[0] == 0x57 && cmd[1] == 0x02) {
            notify(c, h_rx, info, sizeof info);
        } else {
            notify(c, h_rx, ok, sizeof ok);
        }
    }
    return 0;
}

static int t_access(uint16_t c, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    if (attr == h_big && ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        static uint8_t big[500];
        for (int i = 0; i < sizeof big; i++) {
            big[i] = (uint8_t)i;
        }
        return os_mbuf_append(ctxt->om, big, sizeof big) ? BLE_ATT_ERR_INSUFFICIENT_RES : 0;
    }
    if (attr == h_echo && ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        return os_mbuf_append(ctxt->om, echo_val, echo_len) ? BLE_ATT_ERR_INSUFFICIENT_RES : 0;
    }
    if (attr == h_echo && ctxt->op == BLE_GATT_ACCESS_OP_WRITE_CHR) {
        ble_hs_mbuf_to_flat(ctxt->om, echo_val, sizeof echo_val, &echo_len);
        say("echo %u", echo_len);
        int i = slot(c);
        if (i >= 0 && conn[i].sub_echo) {
            notify(c, h_echo, echo_val, echo_len);
        }
        return 0;
    }
    if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR) { /* the secret one, readable only encrypted, and the many */
        return os_mbuf_append(ctxt->om, arg ? "secret" : "many", arg ? 6 : 4) ? BLE_ATT_ERR_INSUFFICIENT_RES : 0;
    }
    return BLE_ATT_ERR_UNLIKELY;
}

static ble_uuid128_t many_uuid[MANY];
static struct ble_gatt_chr_def many[MANY + 1];

static struct ble_gatt_svc_def services[] = {
    {.type = BLE_GATT_SVC_TYPE_PRIMARY,
     .uuid = &sb_svc.u,
     .characteristics =
         (struct ble_gatt_chr_def[]){
             {.uuid = &sb_tx.u, .access_cb = sb_access, .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP},
             {.uuid = &sb_rx.u, .access_cb = sb_access, .flags = BLE_GATT_CHR_F_NOTIFY, .val_handle = &h_rx},
             {0}}},
    {.type = BLE_GATT_SVC_TYPE_PRIMARY,
     .uuid = &t_svc.u,
     .characteristics =
         (struct ble_gatt_chr_def[]){
             {.uuid = &t_echo.u,
              .access_cb = t_access,
              .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_NOTIFY,
              .val_handle = &h_echo},
             {.uuid = &t_big.u, .access_cb = t_access, .flags = BLE_GATT_CHR_F_READ, .val_handle = &h_big},
             {.uuid = &t_flood.u,
              .access_cb = t_access,
              .flags = BLE_GATT_CHR_F_NOTIFY,
              .val_handle = &h_flood},
             {.uuid = &t_secret.u,
              .access_cb = t_access,
              .arg = (void *)1,
              .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC},
             {0}}},
    {.type = BLE_GATT_SVC_TYPE_PRIMARY, .uuid = &t_many.u, .characteristics = many},
    {0}};

static int on_gap(struct ble_gap_event *e, void *arg);

static void set_data(int id, int (*set)(uint8_t, struct os_mbuf *), const uint8_t *data, int len)
{
    struct os_mbuf *om = os_msys_get_pkthdr(len, 0);
    if (om && os_mbuf_append(om, data, len) == 0) {
        set(id, om);
    }
}

/* Set 0 carries BTHome and, in its scan response, SwitchBot's service data, as the real devices do; sets 1 to 4
 * (random static c0:ff:ee:00:00:0n) multiply the adverts for "storm". They do not add links: two chips hold one. */
static void advertise(int id)
{
    ble_gap_ext_adv_stop(id);
    struct ble_gap_ext_adv_params p = {.connectable = 1,
                                       .scannable = 1,
                                       .legacy_pdu = 1,
                                       .own_addr_type = id ? BLE_OWN_ADDR_RANDOM : BLE_OWN_ADDR_PUBLIC,
                                       .primary_phy = BLE_HCI_LE_PHY_1M,
                                       .secondary_phy = BLE_HCI_LE_PHY_1M,
                                       .itvl_min = storm ? 32 : 160, /* 20 or 100 ms */
                                       .itvl_max = storm ? 32 : 160,
                                       .sid = id,
                                       .tx_power = 127};
    int rc = ble_gap_ext_adv_configure(id, &p, NULL, on_gap, NULL);
    if (id) {
        ble_addr_t a = {.type = BLE_ADDR_RANDOM, .val = {id, 0, 0, 0xee, 0xff, 0xc0}};
        rc = rc ? rc : ble_gap_ext_adv_set_addr(id, &a);
        uint8_t adv[] = {0x02, 0x01, 0x06, 0x0a, 0x09, 'D', 'C', ' ', 'P', 'e', 'e', 'r', ' ', (uint8_t)('0' + id)};
        set_data(id, ble_gap_ext_adv_set_data, adv, sizeof adv);
    } else {
        /* BTHome v2: temperature (0x02, 0.01 degC) and a packet id, so every change counts as new */
        uint8_t adv[] = {0x02, 0x01, 0x06, 0x09, 0x16, 0xd2, 0xfc, 0x40, 0x00, pid, 0x02, (uint8_t)temp_centi,
                         (uint8_t)(temp_centi >> 8)};
        /* SwitchBot: model 'H' (Bot) in press mode, battery 100 % */
        static const uint8_t rsp[] = {0x06, 0x16, 0x3d, 0xfd, 0x48, 0x00, 0x64,
                                      0x08, 0x09, 'D',  'C',  ' ',  'P',  'e', 'e', 'r'};
        set_data(id, ble_gap_ext_adv_set_data, adv, sizeof adv);
        set_data(id, ble_gap_ext_adv_rsp_set_data, rsp, sizeof rsp);
    }
    rc = rc ? rc : ble_gap_ext_adv_start(id, 0, 0);
    if (rc) {
        say("adv %d error %d", id, rc);
    }
}

/* A set stops when a central connects through it. */
static void advertise_idle(void)
{
    for (int id = 0; id < IDS; id++) {
        if (!ble_gap_ext_adv_active(id)) {
            advertise(id);
        }
    }
}

static int on_gap(struct ble_gap_event *e, void *arg)
{
    switch (e->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (e->connect.status == 0) {
            for (int i = 0; i < CONNS; i++) {
                if (!conn[i].used) {
                    conn[i] = (typeof(conn[0])){.used = true, .handle = e->connect.conn_handle};
                    break;
                }
            }
            struct ble_gap_conn_desc d;
            ble_gap_conn_find(e->connect.conn_handle, &d);
            const uint8_t *a = d.peer_id_addr.val;
            say("connect %02x:%02x:%02x:%02x:%02x:%02x", a[5], a[4], a[3], a[2], a[1], a[0]);
            if (drop_soon) {
                ble_gap_terminate(e->connect.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
            }
        }
        advertise_idle();
        break;
    case BLE_GAP_EVENT_DISCONNECT: {
        int i = slot(e->disconnect.conn.conn_handle);
        if (i >= 0) {
            conn[i].used = false;
        }
        say("disconnect 0x%x", e->disconnect.reason);
        advertise_idle();
        break;
    }
    case BLE_GAP_EVENT_SUBSCRIBE: {
        int i = slot(e->subscribe.conn_handle);
        bool on = e->subscribe.cur_notify;
        if (i >= 0) {
            if (e->subscribe.attr_handle == h_rx) {
                conn[i].sub_rx = on;
            } else if (e->subscribe.attr_handle == h_echo) {
                conn[i].sub_echo = on;
            } else if (e->subscribe.attr_handle == h_flood) {
                conn[i].sub_flood = on;
            }
        }
        say("subscribe %u %d", e->subscribe.attr_handle, on);
        break;
    }
    case BLE_GAP_EVENT_MTU:
        say("mtu %u", e->mtu.value);
        break;
    case BLE_GAP_EVENT_ADV_COMPLETE:
        advertise_idle();
        break;
    case BLE_GAP_EVENT_ENC_CHANGE:
        say("encrypted %d", e->enc_change.status);
        break;
    case BLE_GAP_EVENT_REPEAT_PAIRING: {
        struct ble_gap_conn_desc d;
        ble_gap_conn_find(e->repeat_pairing.conn_handle, &d);
        ble_store_util_delete_peer(&d.peer_id_addr);
        return BLE_GAP_REPEAT_PAIRING_RETRY;
    }
    }
    return 0;
}

static void on_sync(void)
{
    ble_hs_util_ensure_addr(0);
    uint8_t a[6];
    ble_hs_id_copy_addr(BLE_ADDR_PUBLIC, a, NULL);
    say("ready %02x:%02x:%02x:%02x:%02x:%02x", a[5], a[4], a[3], a[2], a[1], a[0]);
    for (int id = 0; id < IDS; id++) {
        advertise(id);
    }
}

static void host_task(void *arg)
{
    nimble_port_run();
    nimble_port_freertos_deinit();
}

/* Notifications at flood_rate per second to every subscriber of the flood characteristic, a counter in each. */
static void flood_task(void *arg)
{
    int64_t next = esp_timer_get_time();
    for (;;) {
        if (flood_rate <= 0) {
            vTaskDelay(pdMS_TO_TICKS(50));
            next = esp_timer_get_time();
            continue;
        }
        uint8_t msg[20] = {0};
        memcpy(msg, &flood_sent, sizeof flood_sent);
        bool sent = false;
        for (int i = 0; i < CONNS; i++) {
            if (conn[i].used && conn[i].sub_flood) {
                sent |= notify(conn[i].handle, h_flood, msg, sizeof msg);
            }
        }
        flood_sent += sent; /* a number the peer could not send is sent again: gaps are the proxy's */
        next += 1000000 / flood_rate;
        int64_t wait = next - esp_timer_get_time();
        vTaskDelay(wait > 1000 ? pdMS_TO_TICKS(wait / 1000) : 1);
    }
}

static void update_c6(bool force);

static void console(void *arg)
{
    char line[64];
    int n = 0;
    for (;;) {
        uint8_t ch;
        if (uart_read_bytes(UART_NUM_0, &ch, 1, portMAX_DELAY) != 1) {
            continue;
        }
        if (ch != '\n' && ch != '\r') {
            if (ch >= 0x20 && ch < 0x7f && n < sizeof line - 1) { /* a reset leaves a 0xff on the line */
                line[n++] = (char)ch;
            }
            continue;
        }
        line[n] = 0;
        n = 0;
        if (!strncmp(line, "temp ", 5)) {
            temp_centi = (int16_t)atoi(line + 5);
            pid++;
            advertise(0);
            say("temp %d", temp_centi);
        } else if (!strncmp(line, "flood ", 6)) {
            flood_rate = atoi(line + 6);
            say("flood %d", flood_rate);
        } else if (!strncmp(line, "dropsoon ", 9)) {
            drop_soon = atoi(line + 9);
            say("dropsoon %d", drop_soon);
        } else if (!strncmp(line, "storm ", 6)) {
            storm = atoi(line + 6);
            for (int id = 0; id < IDS; id++) {
                advertise(id);
            }
            say("storm %d", storm);
        } else if (!strcmp(line, "unbond")) {
            ble_store_clear();
            say("unbond");
        } else if (!strcmp(line, "c6update")) {
            update_c6(true);
        } else if (!strcmp(line, "rogue")) { /* a notification nobody subscribed to */
            static const uint8_t r[] = {0xde, 0xad};
            for (int i = 0; i < CONNS; i++) {
                if (conn[i].used) {
                    notify(conn[i].handle, h_echo, r, sizeof r);
                }
            }
            say("rogue");
        } else if (!strcmp(line, "drop")) {
            for (int i = 0; i < CONNS; i++) {
                if (conn[i].used) {
                    ble_gap_terminate(conn[i].handle, BLE_ERR_REM_USER_CONN_TERM);
                }
            }
            say("drop");
        } else if (!strcmp(line, "stat")) {
            int used = 0;
            for (int i = 0; i < CONNS; i++) {
                used += conn[i].used;
            }
            say("stat conns %d adv %d flood_sent %lu notify_errors %lu", used, ble_gap_adv_active(),
                (unsigned long)flood_sent, (unsigned long)notify_errors);
        } else if (line[0]) {
            say("unknown %s", line);
        }
    }
}

/* The C6 needs esp_hosted 3 firmware with Bluetooth; the board came with 0.0.0, which does not answer the RPCs. */
static void update_c6(bool force)
{
    esp_hosted_coprocessor_fwver_t v = {0};
    if (!force && esp_hosted_get_coprocessor_fwversion(&v) == ESP_OK && v.major1 == 3) {
        return;
    }
    const esp_partition_t *p = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, 0x40, "c6fw");
    uint32_t len = 0;
    if (!p || esp_partition_read(p, 0, &len, sizeof len) != ESP_OK || !len || len > p->size - sizeof len) {
        say("c6 no image");
        return;
    }
    say("c6 update %lu", (unsigned long)len);
    static uint8_t chunk[1400];
    esp_err_t err = esp_hosted_slave_ota_begin();
    for (uint32_t off = 0; err == ESP_OK && off < len; off += sizeof chunk) {
        uint32_t n = len - off < sizeof chunk ? len - off : sizeof chunk;
        err = esp_partition_read(p, sizeof len + off, chunk, n);
        err = err == ESP_OK ? esp_hosted_slave_ota_write(chunk, n) : err;
    }
    err = err == ESP_OK ? esp_hosted_slave_ota_end() : err;
    if (err == ESP_OK) {
        esp_hosted_slave_ota_activate(); /* older firmware switched over in end() already */
    }
    say("c6 update %s", esp_err_to_name(err));
    vTaskDelay(pdMS_TO_TICKS(1500));
    esp_restart();
}

void app_main(void)
{
    if (nvs_flash_init() != ESP_OK) {
        nvs_flash_erase();
        nvs_flash_init();
    }
    uart_driver_install(UART_NUM_0, 256, 0, 0, NULL, 0);
    esp_hosted_coprocessor_fwver_t v = {0};
    esp_hosted_get_coprocessor_fwversion(&v);
    say("c6 %lu.%lu.%lu caps 0x%02x", (unsigned long)v.major1, (unsigned long)v.minor1, (unsigned long)v.patch1,
        eh_host_mcu_transport_get_capabilities());
    update_c6(false);

    esp_hosted_bt_host_stack_cfg_t cfg = ESP_HOSTED_BT_HOST_STACK_CONFIG_DEFAULT();
    esp_err_t err = esp_hosted_bt_host_stack_setup(&cfg);
    if (err == ESP_OK) {
        err = nimble_port_init();
    }
    if (err != ESP_OK) {
        say("bt error %s", esp_err_to_name(err));
        return;
    }
    for (int i = 0; i < MANY; i++) {
        many_uuid[i] = (ble_uuid128_t)T_UUID(0x40 + i);
        many[i] = (struct ble_gatt_chr_def){.uuid = &many_uuid[i].u, .access_cb = t_access, .flags = BLE_GATT_CHR_F_READ};
    }
    ble_hs_cfg.sm_io_cap = BLE_HS_IO_NO_INPUT_OUTPUT;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;
    ble_store_config_init();
    ble_svc_gap_init();
    ble_svc_gatt_init();
    ble_svc_gap_device_name_set("DC Peer");
    ble_gatts_count_cfg(services);
    ble_gatts_add_svcs(services);
    ble_hs_cfg.sync_cb = on_sync;
    nimble_port_freertos_init(host_task);
    xTaskCreate(flood_task, "flood", 3072, NULL, 4, NULL);
    xTaskCreate(console, "console", 3072, NULL, 3, NULL);
}
