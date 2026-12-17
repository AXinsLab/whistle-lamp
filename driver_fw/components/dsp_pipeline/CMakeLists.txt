idf_component_register(SRCS "dsp_pipeline.c"
                       INCLUDE_DIRS "include"
                       REQUIRES app_config)
# 注：esp-dsp 依赖在 idf_component.yml 声明，组件管理器自动加入本组件依赖
