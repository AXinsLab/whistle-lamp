idf_component_register(SRCS "ota_update.c"
                       INCLUDE_DIRS "include"
                       REQUIRES app_config esp_https_ota esp_http_client app_update esp-tls)
