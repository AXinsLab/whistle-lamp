idf_component_register(SRCS "web_debug.c"
                       INCLUDE_DIRS "include"
                       REQUIRES app_config audio_capture whistle_detect whistle_model
                                json esp_http_server esp_system esp_timer)
