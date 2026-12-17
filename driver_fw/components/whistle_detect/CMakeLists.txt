idf_component_register(SRCS "whistle_detect.c"
                       INCLUDE_DIRS "include"
                       REQUIRES log dsp_pipeline whistle_model lamp_control app_config esp_timer)
