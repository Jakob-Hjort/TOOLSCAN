idf_component_register(SRCS "ToolScan.Scanner.c" "rssi_analyzer.c" "scan_state.c" "display_test.c" "touch_test.c" "toolscan_ui.c" "toolscan_network.c" "registration_queue.c"
                    INCLUDE_DIRS "."
                    PRIV_REQUIRES bt nvs_flash esp_timer esp_lcd esp_driver_spi esp_driver_gpio esp_wifi esp_netif esp_event esp_http_client mqtt json)
