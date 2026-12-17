idf_component_register(SRCS "ctrl_parse.c"
                             "recorder_ws.c"
                       INCLUDE_DIRS "include"
                       REQUIRES app_config json esp_http_server esp_ringbuf esp_timer)
