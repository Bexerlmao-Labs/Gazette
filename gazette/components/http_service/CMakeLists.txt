idf_component_register(
    SRCS "src/http_service.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_http_client mbedtls
    PRIV_REQUIRES log)
