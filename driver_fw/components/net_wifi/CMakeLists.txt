idf_component_register(SRCS "net_wifi.c"
                       INCLUDE_DIRS "include"
                       REQUIRES app_config esp_wifi esp_event nvs_flash esp_netif
                                esp_system)
