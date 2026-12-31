if(${IDF_TARGET} STREQUAL "linux")
    idf_component_register(SRCS db_matter.cpp PRIV_REQUIRES db_config db_core db_deck db_dock db_log db_ota db_ui esp_matter esp_timer nvs_flash)
else()
    idf_component_register(SRCS db_matter.cpp LDFRAGMENTS linker.lf PRIV_REQUIRES db_config db_core db_deck db_dock db_log db_ota db_ui esp_matter esp_netif nvs_flash)
endif()
# A controller's answer to a report, for the sequences of POST /api/input. CHIP has no callback for it.
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=_ZN4chip3app9reporting6Engine15OnReportConfirmEv")
