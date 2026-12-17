# QEMU 只验证不依赖外设的查表/分压逻辑。esp_adc 的 S3 eFuse 校准初始化
# 没有等价 QEMU 模型，链接硬件源会让模拟器停在应用初始化阶段。
if(CMAKE_SOURCE_DIR MATCHES "[/\\\\]test_app$")
    idf_component_register(SRCS "ntc_lookup.c"
                           INCLUDE_DIRS "include")
else()
    idf_component_register(SRCS "ntc_monitor.c" "ntc_lookup.c"
                           INCLUDE_DIRS "include"
                           REQUIRES app_config esp_adc esp_timer)
endif()
