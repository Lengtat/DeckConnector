#pragma once

#include <stdbool.h>

#include "db_json.h"

/*
 * Bluetooth proxy for Home Assistant: the C6 scans and holds up to DB_BLE_CONNS GATT connections, and /api/ws
 * carries it as ESPHome's Bluetooth proxy messages ({"t":"ble","m":"<ESPHome message name>", fields}), so the
 * integration hands them to bleak_esphome. Raw adverts go out in batches as
 * {"t":"ble","m":"adv","a":[[address, address type, rssi, base64 data], ...]}. Off unless the config's
 * bluetooth_proxy is on.
 */
#define DB_BLE_CONNS 5

/* Starts the proxy when the config has it on; needs the network started. */
void db_ble_start(void);
/* The network changed: the scan takes more radio time while LAN, not WLAN, carries the traffic. */
void db_ble_net_changed(void);
/* "bluetooth_proxy": state, address, connections; with `live` the advert counters too. */
void db_ble_status(db_json_t *j, bool live);
