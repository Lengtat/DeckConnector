# The Wi-Fi chip's firmware: esp_hosted's coprocessor for the P4, with Wi-Fi and the Bluetooth controller (HCI over
# SDIO, for db_ble). Built by build.sh, shipped as the release's deckconnector-c6-<tag>.dbfw.
cmake_minimum_required(VERSION 3.22)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(deckconnector_c6)
