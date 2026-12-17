cmake_minimum_required(VERSION 3.16)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(whistle_lamp_driver)

# Workaround: GCC internal compiler error in esp_lcd_panel_rgb.c at -O2.
# esp_lcd is unused in this project; drop its opt level to eliminate the ICE.
idf_component_get_property(esp_lcd_lib esp_lcd COMPONENT_LIB)
target_compile_options(${esp_lcd_lib} PRIVATE -O0)
