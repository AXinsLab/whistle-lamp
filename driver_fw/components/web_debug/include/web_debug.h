#pragma once

// REQ-WEB-003 / WEB-002 — 只读、易失性 Web 诊断。
// 日志继续输出 UART，仅额外保留固定数量的近期行；不写 NVS/Flash。

#include "esp_err.h"
#include "esp_http_server.h"

/** 安装可重入日志镜像。幂等；应在其他组件启动前调用。 */
esp_err_t web_debug_init(void);

/** 注册 GET /api/debug，只返回状态和近期日志，不提供执行/清除命令。 */
esp_err_t web_debug_register(httpd_handle_t server);
