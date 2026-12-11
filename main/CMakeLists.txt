idf_component_register(SRCS "channel_scan.c" "espnow_example_main.c" "nvs_storage.c" "broadcast.c" "at_cmd.c"
                    PRIV_REQUIRES nvs_flash esp_event esp_netif esp_wifi mbedtls esp_driver_uart bt ieee802154
                    INCLUDE_DIRS ".")
