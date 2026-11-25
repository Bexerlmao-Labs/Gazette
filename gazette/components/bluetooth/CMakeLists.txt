idf_component_register(
        SRCS "src/bluetooth.c"
        INCLUDE_DIRS "include"
        REQUIRES bt nvs_flash)
