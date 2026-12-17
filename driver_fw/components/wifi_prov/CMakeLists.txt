idf_component_register(SRCS "prov_state.c"
                             "wifi_prov.c"
                       INCLUDE_DIRS "include"
                       REQUIRES app_config esp_wifi esp_event nvs_flash esp_netif
                                esp_http_server lwip esp_hw_support)
