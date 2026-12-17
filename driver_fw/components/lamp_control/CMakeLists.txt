idf_component_register(SRCS "lamp_control.c" "lamp_pwm.c" "color_temp.c"
                       INCLUDE_DIRS "include"
                       REQUIRES log app_config esp_timer nvs_flash esp_driver_ledc)
