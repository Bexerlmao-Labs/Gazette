idf_component_register(
    SRCS "src/mqtt_service.c"
    INCLUDE_DIRS "include"
    REQUIRES espressif__mqtt
    PRIV_REQUIRES log freertos esp_event)
