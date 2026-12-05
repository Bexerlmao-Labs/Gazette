idf_component_register(
    SRCS "src/bt_config.c"
    INCLUDE_DIRS "include"
    REQUIRES bluetooth wifi_service nvs_flash espressif__cjson esp_app_format page_client
    PRIV_REQUIRES log freertos)
