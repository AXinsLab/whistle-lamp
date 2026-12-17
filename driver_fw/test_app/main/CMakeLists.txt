idf_component_register(SRCS "test_main.c"
                       INCLUDE_DIRS ""
                       REQUIRES unity app_config recorder_ws ctrl_web wifi_prov dsp_pipeline
                                whistle_detect whistle_model lamp_control ntc_monitor)
