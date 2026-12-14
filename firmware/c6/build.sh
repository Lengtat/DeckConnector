#!/bin/sh
# Builds the Wi-Fi chip's firmware into firmware/c6/build, in the ESP-IDF image the release names (v6.0.2), as
# root: esp_hosted sends SDIO frames above the 4092 bytes IDF's sdio_slave allows, and its own tool lifts that
# limit in the IDF tree itself. EXTRA_DEFAULTS adds a defaults file (tools/ble-peer/c6.defaults).
set -e
cd "$(dirname "$0")"
rm -f sdkconfig # an existing one would win over EXTRA_DEFAULTS
DEFAULTS="sdkconfig.defaults${EXTRA_DEFAULTS:+;$EXTRA_DEFAULTS}"
idf.py -D "SDKCONFIG_DEFAULTS=$DEFAULTS" reconfigure > /dev/null # fetches esp_hosted, which brings the tool
python managed_components/espressif__esp_hosted/tools/eh.py patch-idf --idf-path "$IDF_PATH"
idf.py -D "SDKCONFIG_DEFAULTS=$DEFAULTS" build
