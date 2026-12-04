idf_component_register(SRCS "espnow_example_main.c" "nvs_storage.c"
                    PRIV_REQUIRES nvs_flash esp_event esp_netif esp_wifi
                    INCLUDE_DIRS ".")
