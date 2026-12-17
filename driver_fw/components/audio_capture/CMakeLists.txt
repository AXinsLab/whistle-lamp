idf_component_register(SRCS "audio_capture.c" "audio_source_i2s.c" "audio_source_wav.c"
                       INCLUDE_DIRS "include"
                       REQUIRES app_config esp_driver_gpio esp_driver_i2s esp_ringbuf esp_psram)
