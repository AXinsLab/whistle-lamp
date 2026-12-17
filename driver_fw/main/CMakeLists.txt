idf_component_register(SRCS "app_main.c"
                       INCLUDE_DIRS ""
                       REQUIRES app_config audio_capture net_wifi recorder_ws dsp_pipeline
                                whistle_detect whistle_model lamp_control
                                http_server ctrl_web ota_update ntc_monitor web_debug esp_system)
