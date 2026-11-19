idf_component_register(SRCS "paperDisplay.c"
                    INCLUDE_DIRS "."
                    REQUIRES despi_c02 bluetooth wifi_service http_service bt_config)
