idf_component_register(SRCS db_ble.c INCLUDE_DIRS include
                       REQUIRES db_core
                       PRIV_REQUIRES bt esp_hosted esp_timer db_config db_net db_web mbedtls)
