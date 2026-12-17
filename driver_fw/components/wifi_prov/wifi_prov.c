#include "wifi_prov.h"
#include "app_config.h"
#include "esp_wifi.h"
#include "esp_mac.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_http_server.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "lwip/sockets.h"
#include <string.h>
#include <stdlib.h>

static const char *TAG = "wifi_prov";

#define CREDS_RECEIVED_BIT BIT0
static EventGroupHandle_t s_prov_eg;
static httpd_handle_t     s_portal_httpd = NULL;
static TaskHandle_t       s_dns_task     = NULL;
static volatile bool      s_dns_run      = false;

/* ======================= NVS 凭据存取（带 version, S10）======================= */

bool wifi_prov_has_creds(void)
{
    char ssid[33], pass[65];
    return wifi_prov_creds_load(ssid, sizeof(ssid), pass, sizeof(pass)) == ESP_OK;
}

esp_err_t wifi_prov_creds_load(char *ssid, size_t ssid_sz, char *pass, size_t pass_sz)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(APP_WIFI_NVS_NAMESPACE, NVS_READONLY, &h);
    if (err != ESP_OK) return ESP_ERR_NVS_NOT_FOUND;

    uint8_t ver = 0;
    err = nvs_get_u8(h, "ver", &ver);
    if (err != ESP_OK || ver != APP_WIFI_NVS_VERSION) {
        nvs_close(h);
        return ESP_ERR_NVS_NOT_FOUND;   // 无凭据或版本不兼容 → 视作需重新配网
    }
    size_t sl = ssid_sz, pl = pass_sz;
    err = nvs_get_str(h, "ssid", ssid, &sl);
    if (err == ESP_OK) err = nvs_get_str(h, "pass", pass, &pl);
    nvs_close(h);
    return (err == ESP_OK && ssid[0] != '\0') ? ESP_OK : ESP_ERR_NVS_NOT_FOUND;
}

esp_err_t wifi_prov_creds_save(const char *ssid, const char *pass)
{
    if (!ssid || ssid[0] == '\0') return ESP_ERR_INVALID_ARG;
    nvs_handle_t h;
    esp_err_t err = nvs_open(APP_WIFI_NVS_NAMESPACE, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_set_u8(h, "ver", APP_WIFI_NVS_VERSION);
    if (err == ESP_OK) err = nvs_set_str(h, "ssid", ssid);
    if (err == ESP_OK) err = nvs_set_str(h, "pass", pass ? pass : "");
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    ESP_LOGI(TAG, "creds saved ssid=[%s] -> %s", ssid, esp_err_to_name(err));
    return err;
}

esp_err_t wifi_prov_creds_erase(void)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(APP_WIFI_NVS_NAMESPACE, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    nvs_erase_all(h);
    err = nvs_commit(h);
    nvs_close(h);
    return err;
}

/* ======================= captive portal DNS（劫持所有域名→AP IP）======================= */
/* 极简 DNS 服务器：对任意 A 查询都回 192.168.4.1，让手机弹出 captive portal。 */
static void dns_hijack_task(void *arg)
{
    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock < 0) { ESP_LOGE(TAG, "dns socket fail"); vTaskDelete(NULL); return; }

    struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_port   = htons(53),
        .sin_addr.s_addr = htonl(INADDR_ANY),
    };
    if (bind(sock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        ESP_LOGE(TAG, "dns bind fail"); close(sock); vTaskDelete(NULL); return;
    }
    struct timeval tv = { .tv_sec = 1, .tv_usec = 0 };
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    uint8_t buf[512];
    uint32_t ap_ip = ipaddr_addr(APP_WIFI_AP_IP);
    ESP_LOGI(TAG, "dns hijack started (→ %s)", APP_WIFI_AP_IP);

    while (s_dns_run) {
        struct sockaddr_in src;
        socklen_t slen = sizeof(src);
        int n = recvfrom(sock, buf, sizeof(buf), 0, (struct sockaddr *)&src, &slen);
        if (n < (int)sizeof(uint16_t) * 6) continue;   // 至少要有 DNS 头

        /* 构造响应：复用请求作为响应基础 */
        buf[2] |= 0x80;          // QR=1 响应
        buf[3] |= 0x80;          // RA=1
        buf[7] = 1;              // ANCOUNT=1（保留 QDCOUNT=buf[4..5]）
        /* 答案段：name 指针(0xC00C) + type A + class IN + TTL + RDLENGTH=4 + IP */
        int len = n;
        if (len + 16 <= (int)sizeof(buf)) {
            uint8_t ans[16] = {
                0xC0, 0x0C,             // 指向问题里的域名
                0x00, 0x01,             // TYPE A
                0x00, 0x01,             // CLASS IN
                0x00, 0x00, 0x00, 0x3C, // TTL 60s
                0x00, 0x04,             // RDLENGTH 4
                (uint8_t)(ap_ip & 0xff), (uint8_t)((ap_ip >> 8) & 0xff),
                (uint8_t)((ap_ip >> 16) & 0xff), (uint8_t)((ap_ip >> 24) & 0xff),
            };
            memcpy(buf + len, ans, sizeof(ans));
            len += sizeof(ans);
            sendto(sock, buf, len, 0, (struct sockaddr *)&src, slen);
        }
    }
    close(sock);
    ESP_LOGI(TAG, "dns hijack stopped");
    vTaskDelete(NULL);
}

/* ======================= 配网页 HTTP ======================= */

static const char PORTAL_HTML[] =
"<!DOCTYPE html><html lang=zh><head><meta charset=utf-8>"
"<meta name=viewport content='width=device-width,initial-scale=1'>"
"<title>口哨控制台灯 · 配网</title><style>"
"body{font-family:-apple-system,Segoe UI,Roboto,sans-serif;background:#f7f8fa;color:#1c1f24;margin:0;padding:28px}"
".c{max-width:380px;margin:0 auto;background:#fff;border:1px solid #e7eaee;border-radius:16px;padding:22px}"
"h1{font-size:19px;margin:0 0 16px}label{font-size:13px;color:#7a828c}"
"input{width:100%;box-sizing:border-box;padding:11px;margin:6px 0 14px;border:1px solid #d7dbe0;border-radius:10px;font-size:16px}"
"button{width:100%;padding:12px;border:0;border-radius:10px;background:#3a7afe;color:#fff;font-size:16px}"
"</style></head><body><div class=c><h1>💡 连接 WiFi</h1>"
"<form method=POST action=/save>"
"<label>WiFi 名称 (SSID)</label><input name=ssid maxlength=32 required>"
"<label>WiFi 密码</label><input name=pass type=password maxlength=64>"
"<button type=submit>保存并连接</button></form></div></body></html>";

/* url-decode（就地，处理 %XX 与 +）*/
static void url_decode(char *s)
{
    char *o = s;
    for (char *p = s; *p; p++) {
        if (*p == '+') { *o++ = ' '; }
        else if (*p == '%' && p[1] && p[2]) {
            int hi = (p[1] <= '9') ? p[1]-'0' : (p[1]|0x20)-'a'+10;
            int lo = (p[2] <= '9') ? p[2]-'0' : (p[2]|0x20)-'a'+10;
            *o++ = (char)((hi << 4) | lo); p += 2;
        } else { *o++ = *p; }
    }
    *o = '\0';
}

/* 从 form-urlencoded body 取字段 */
static bool form_field(const char *body, const char *key, char *out, size_t out_sz)
{
    char pat[24];
    snprintf(pat, sizeof(pat), "%s=", key);
    const char *p = strstr(body, pat);
    if (!p) return false;
    p += strlen(pat);
    const char *end = strchr(p, '&');
    size_t len = end ? (size_t)(end - p) : strlen(p);
    if (len >= out_sz) len = out_sz - 1;
    memcpy(out, p, len);
    out[len] = '\0';
    url_decode(out);
    return true;
}

static esp_err_t portal_get(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    return httpd_resp_send(req, PORTAL_HTML, HTTPD_RESP_USE_STRLEN);
}

/* captive portal 探测端点 → 重定向到配网页 */
static esp_err_t portal_redirect(httpd_req_t *req)
{
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "http://" APP_WIFI_AP_IP "/");
    return httpd_resp_send(req, NULL, 0);
}

static esp_err_t portal_save(httpd_req_t *req)
{
    if (req->content_len <= 0 || req->content_len > 512) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad body");
        return ESP_FAIL;
    }
    char *body = calloc(1, req->content_len + 1);
    if (!body) { httpd_resp_send_500(req); return ESP_FAIL; }
    int off = 0;
    while (off < req->content_len) {
        int r = httpd_req_recv(req, body + off, req->content_len - off);
        if (r <= 0) { free(body); return ESP_FAIL; }
        off += r;
    }
    char ssid[33] = {0}, pass[65] = {0};
    bool ok = form_field(body, "ssid", ssid, sizeof(ssid));
    form_field(body, "pass", pass, sizeof(pass));
    free(body);

    if (!ok || ssid[0] == '\0') {
        httpd_resp_set_type(req, "text/html; charset=utf-8");
        httpd_resp_sendstr(req, "<meta charset=utf-8>SSID 不能为空，请返回重填。");
        return ESP_OK;
    }
    wifi_prov_creds_save(ssid, pass);
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_sendstr(req,
        "<meta charset=utf-8><body style='font-family:sans-serif;padding:30px'>"
        "✅ 已保存，设备正在重启并连接 WiFi…<br>请稍候，然后用路由器分配的 IP 访问控灯页。</body>");
    xEventGroupSetBits(s_prov_eg, CREDS_RECEIVED_BIT);
    return ESP_OK;
}

static void portal_http_start(void)
{
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.server_port      = 80;
    cfg.core_id          = APP_CORE_NET;
    cfg.lru_purge_enable = true;
    cfg.uri_match_fn     = httpd_uri_match_wildcard;   // 支持通配捕获

    if (httpd_start(&s_portal_httpd, &cfg) != ESP_OK) {
        ESP_LOGE(TAG, "portal httpd start fail");
        return;
    }
    httpd_uri_t root = { .uri = "/",      .method = HTTP_GET,  .handler = portal_get };
    httpd_uri_t save = { .uri = "/save",  .method = HTTP_POST, .handler = portal_save };
    httpd_uri_t any  = { .uri = "/*",     .method = HTTP_GET,  .handler = portal_redirect };
    httpd_register_uri_handler(s_portal_httpd, &root);
    httpd_register_uri_handler(s_portal_httpd, &save);
    httpd_register_uri_handler(s_portal_httpd, &any);
}

/* ======================= SoftAP 启动 ======================= */

static void start_softap(void)
{
    /* 切到干净的 AP 模式（容忍未初始化的 stop/deinit 错误）*/
    esp_wifi_stop();
    esp_wifi_deinit();

    esp_netif_t *ap = esp_netif_create_default_wifi_ap();
    (void)ap;

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    /* SSID = 前缀 + MAC 后 3 字节 */
    uint8_t mac[6];
    esp_wifi_get_mac(WIFI_IF_AP, mac);
    char ssid[33];
    snprintf(ssid, sizeof(ssid), "%s%02X%02X%02X",
             APP_WIFI_AP_SSID_PREFIX, mac[3], mac[4], mac[5]);

    wifi_config_t wc = { 0 };
    strlcpy((char *)wc.ap.ssid, ssid, sizeof(wc.ap.ssid));
    wc.ap.ssid_len       = strlen(ssid);
    wc.ap.channel        = APP_WIFI_AP_CHANNEL;
    wc.ap.max_connection = APP_WIFI_AP_MAX_CONN;
    strlcpy((char *)wc.ap.password, APP_WIFI_AP_PASS, sizeof(wc.ap.password));
    wc.ap.authmode = (strlen(APP_WIFI_AP_PASS) == 0) ? WIFI_AUTH_OPEN : WIFI_AUTH_WPA2_PSK;

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &wc));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_LOGI(TAG, "SoftAP up: SSID=[%s] open=%d → http://%s/",
             ssid, (int)(strlen(APP_WIFI_AP_PASS) == 0), APP_WIFI_AP_IP);
}

esp_err_t wifi_prov_run_portal(void)
{
    ESP_LOGW(TAG, "进入配网模式 (%s) — 请连接 SoftAP 并打开浏览器",
             prov_state_name(PROV_PROVISIONING));
    s_prov_eg = xEventGroupCreate();

    start_softap();

    s_dns_run = true;
    xTaskCreatePinnedToCore(dns_hijack_task, "dns_hijack", 4096, NULL,
                            5, &s_dns_task, APP_CORE_NET);
    portal_http_start();

    /* 阻塞直到用户提交凭据 */
    xEventGroupWaitBits(s_prov_eg, CREDS_RECEIVED_BIT, pdTRUE, pdFALSE, portMAX_DELAY);

    /* 收尾：停 DNS/HTTP，给响应发送留出时间 */
    vTaskDelay(pdMS_TO_TICKS(800));
    s_dns_run = false;
    if (s_portal_httpd) { httpd_stop(s_portal_httpd); s_portal_httpd = NULL; }
    ESP_LOGI(TAG, "配网完成 (%s)，准备重启进 STA", prov_state_name(PROV_TRY_STA));
    return ESP_OK;
}
