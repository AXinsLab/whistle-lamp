idf_component_register(SRCS "ctrl_web.c"
                       INCLUDE_DIRS "include"
                       REQUIRES app_config json esp_http_server lamp_control ntc_monitor recorder_ws esp_timer)

# 构建期 gzip 控灯/录音/监测 UI 并内嵌 Flash（REQ-WEB-001，<50KB）。
# 源文件 www/index.html → build/index.html.gz → 内嵌符号 _binary_index_html_gz_start/_end
set(WWW_SRC "${COMPONENT_DIR}/www/index.html")
set(WWW_GZ  "${CMAKE_CURRENT_BINARY_DIR}/index.html.gz")
add_custom_command(
    OUTPUT  "${WWW_GZ}"
    COMMAND gzip -9 -c "${WWW_SRC}" > "${WWW_GZ}"
    DEPENDS "${WWW_SRC}"
    COMMENT "Gzip 控灯 Web UI"
    VERBATIM)
add_custom_target(ctrl_web_www DEPENDS "${WWW_GZ}")
add_dependencies(${COMPONENT_LIB} ctrl_web_www)
target_add_binary_data(${COMPONENT_LIB} "${WWW_GZ}" BINARY)
