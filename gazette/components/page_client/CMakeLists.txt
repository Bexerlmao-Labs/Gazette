idf_component_register(
    SRCS "src/page_client.c"
    INCLUDE_DIRS "include"
    REQUIRES http_service despi_c02 bluetooth bt_config espressif__cjson mbedtls nvs_flash
    PRIV_REQUIRES log)
