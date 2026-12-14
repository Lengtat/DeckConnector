#include "db_ble.h"
#include "db_config.h"

/* No radio here: with the setting on, the proxy shows as the board does with a C6 firmware without Bluetooth. */
void db_ble_start(void) {}

void db_ble_net_changed(void) {}

void db_ble_status(db_json_t *j, bool live)
{
    db_json_obj_open(j, "bluetooth_proxy");
    db_json_str(j, "state", db_config()->bluetooth_proxy ? "no_bt" : "off");
    db_json_int(j, "connections", 0);
    db_json_int(j, "limit", DB_BLE_CONNS);
    db_json_obj_close(j);
}
