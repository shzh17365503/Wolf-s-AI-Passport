// main/badge_web.c —— 电子工牌 SoftAP 热点 + HTTP 配置后台
//
// 独立于相册(wifi_http.c)的一套 AP + 服务,IP 用 192.168.5.1,不与相册 192.168.4.1
// 冲突。手机连上 FoloToy-Badge 热点后访问 http://192.168.5.1 即可配置 3 张工牌。
//   GET  /             工牌配置页(嵌入 HTML)
//   GET  /api/list     返回 3 张工牌的文本配置(JSON)
//   POST /api/save?i=N 保存第 N 张工牌文本(JSON body)
//   POST /api/photo?i=N 上传第 N 张工牌照片(原始 RGB565, BADGE_PHOTO_SIZE)
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include "esp_log.h"
#include "esp_wifi.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "esp_http_server.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "badge.h"
#include "badge_web_html.h"

static const char *TAG = "badgeweb";
static const char *PORTAL_URL = "http://192.168.5.1/";
static const char BADGE_SSID[] = "FoloToy-Badge";

static SemaphoreHandle_t s_upload_lock = NULL;

const char *badge_web_url(void) { return PORTAL_URL; }

static void event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg; (void)base; (void)id; (void)data;
}

static void set_no_store(httpd_req_t *req)
{
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
}

/* 把 netif 设为静态 IP 192.168.5.1,并让 DHCP 向客户端下发 192.168.5.x */
static esp_err_t set_static_ap_ip(void)
{
    esp_netif_t *ap = esp_netif_get_handle_from_ifkey("WIFI_AP_DEF");
    if (!ap) return ESP_FAIL;

    esp_netif_ip_info_t ip;
    memset(&ip, 0, sizeof(ip));
    esp_netif_set_ip4_addr(&ip.ip, 192, 168, 5, 1);
    esp_netif_set_ip4_addr(&ip.gw, 192, 168, 5, 1);
    esp_netif_set_ip4_addr(&ip.netmask, 255, 255, 255, 0);

    esp_netif_dhcps_stop(ap);
    esp_netif_set_ip_info(ap, &ip);
    esp_netif_dhcps_start(ap);
    return ESP_OK;
}

esp_err_t badge_web_start(void)
{
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    ESP_ERROR_CHECK(esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                                        event_handler, NULL, NULL));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(IP_EVENT, IP_EVENT_AP_STAIPASSIGNED,
                                                        event_handler, NULL, NULL));
    esp_netif_create_default_wifi_ap();
    set_static_ap_ip();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    wifi_config_t wc = {
        .ap = { .ssid_len = 0, .password = "", .max_connection = 1,
                .authmode = WIFI_AUTH_OPEN, .channel = 1, .beacon_interval = 100 },
    };
    strncpy((char *)wc.ap.ssid, BADGE_SSID, sizeof(wc.ap.ssid) - 1);
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &wc));
    esp_wifi_set_protocol(WIFI_IF_AP, WIFI_PROTOCOL_11B | WIFI_PROTOCOL_11G);
    ESP_ERROR_CHECK(esp_wifi_start());
    esp_wifi_set_bandwidth(WIFI_IF_AP, WIFI_BW_HT20);

    httpd_config_t hc = HTTPD_DEFAULT_CONFIG();
    hc.max_uri_handlers = 8;
    hc.max_open_sockets = 3;
    hc.backlog_conn = 2;
    hc.recv_wait_timeout = 2;
    hc.send_wait_timeout = 10;
    hc.lru_purge_enable = true;
    hc.stack_size = 6144;
    hc.uri_match_fn = httpd_uri_match_wildcard;
    httpd_handle_t server = NULL;
    ESP_ERROR_CHECK(httpd_start(&server, &hc));

    s_upload_lock = xSemaphoreCreateMutex();

    // 各处理函数在下方定义
    extern esp_err_t badgeweb_root(httpd_req_t *req);
    extern esp_err_t badgeweb_list(httpd_req_t *req);
    extern esp_err_t badgeweb_save(httpd_req_t *req);
    extern esp_err_t badgeweb_photo(httpd_req_t *req);
    extern esp_err_t badgeweb_redirect(httpd_req_t *req);
    extern esp_err_t badgeweb_reject(httpd_req_t *req);

    const httpd_uri_t uris[] = {
        { .uri = "/",           .method = HTTP_GET,  .handler = badgeweb_root,     .user_ctx = NULL },
        { .uri = "/api/list",   .method = HTTP_GET,  .handler = badgeweb_list,     .user_ctx = NULL },
        { .uri = "/api/save",   .method = HTTP_POST, .handler = badgeweb_save,     .user_ctx = NULL },
        { .uri = "/api/photo",  .method = HTTP_POST, .handler = badgeweb_photo,    .user_ctx = NULL },
        { .uri = "/*",          .method = HTTP_GET,  .handler = badgeweb_redirect, .user_ctx = NULL },
        { .uri = "/*",          .method = HTTP_POST, .handler = badgeweb_reject,   .user_ctx = NULL },
        { .uri = "/*",          .method = HTTP_HEAD, .handler = badgeweb_reject,   .user_ctx = NULL },
    };
    for (unsigned i = 0; i < sizeof(uris) / sizeof(uris[0]); i++)
        ESP_ERROR_CHECK(httpd_register_uri_handler(server, &uris[i]));

    ESP_LOGI(TAG, "SoftAP 就绪: %s / %s", BADGE_SSID, PORTAL_URL);
    return ESP_OK;
}

/* ── JSON 工具 ───────────────────────────────────────────────────── */

/* body 中无 ''/'\\' 与 '"' 的双引号转义,用于直接塞进 JSON 字符串值 */
static bool json_escape(char *out, size_t out_size, const char *in)
{
    size_t pos = 0;
    if (!out || out_size == 0 || !in) return false;
    for (const unsigned char *p = (const unsigned char *)in; *p; p++) {
        if (*p == '"' || *p == '\\') {
            if (pos + 2 >= out_size) return false;
            out[pos++] = '\\';
            out[pos++] = (char)*p;
        } else if (*p < 0x20 || *p == 0x7f) {
            if (pos + 1 >= out_size) return false;
            out[pos++] = ' ';
        } else {
            if (pos + 1 >= out_size) return false;
            out[pos++] = (char)*p;
        }
    }
    out[pos] = '\0';
    return true;
}

/* 解析 body 里的一个字符串值:"key":"value"(支持常见 \" 与 \\ 还原) */
static bool json_str(const char *body, const char *key, char *out, size_t out_size)
{
    char pattern[24];
    int n = snprintf(pattern, sizeof(pattern), "\"%s\":", key);
    if (n <= 0 || (size_t)n >= sizeof(pattern)) return false;
    const char *p = strstr(body, pattern);
    if (!p) return false;
    p += strlen(pattern);
    while (*p && *p != '"') p++;       /* 跳过空白到开引号 */
    if (*p != '"') return false;
    p++;
    size_t pos = 0;
    while (*p && *p != '"') {
        if (*p == '\\' && (p[1] == '"' || p[1] == '\\')) p++;
        if (pos + 1 < out_size) out[pos++] = *p;
        p++;
    }
    out[pos] = '\0';
    return true;
}

static bool json_int(const char *body, const char *key, int32_t *value)
{
    char pattern[24];
    int n = snprintf(pattern, sizeof(pattern), "\"%s\":", key);
    if (n <= 0 || (size_t)n >= sizeof(pattern)) return false;
    const char *p = strstr(body, pattern);
    if (!p) return false;
    p += strlen(pattern);
    char *end = NULL;
    long v = strtol(p, &end, 10);
    if (end == p) return false;
    *value = (int32_t)v;
    return true;
}

static bool read_body(httpd_req_t *req, char *body, size_t body_size)
{
    if (!body || body_size == 0 || req->content_len >= body_size) return false;
    uint32_t remaining = (uint32_t)req->content_len;
    uint32_t offset = 0;
    while (remaining > 0) {
        int r = httpd_req_recv(req, body + offset, remaining);
        if (r <= 0) return false;
        offset += (uint32_t)r;
        remaining -= (uint32_t)r;
    }
    body[offset] = '\0';
    return true;
}

static bool query_index(httpd_req_t *req, int *index)
{
    char q[32], v[16];
    if (!index || httpd_req_get_url_query_str(req, q, sizeof(q)) != ESP_OK)
        return false;
    if (httpd_query_key_value(q, "i", v, sizeof(v)) != ESP_OK) return false;
    *index = (int)strtol(v, NULL, 10);
    return *index >= 0 && *index < BADGE_COUNT;
}

/* ── 处理函数 ───────────────────────────────────────────────────── */

static esp_err_t send_status(httpd_req_t *req, const char *status, const char *msg)
{
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "text/plain");
    set_no_store(req);
    return httpd_resp_sendstr(req, msg);
}

esp_err_t badgeweb_root(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html");
    set_no_store(req);
    return httpd_resp_sendstr(req, BADGE_WEB_HTML);
}

esp_err_t badgeweb_list(httpd_req_t *req)
{
    badge_info_t all[BADGE_COUNT];
    badge_load_all(all);
    char buf[256];
    int len = snprintf(buf, sizeof(buf), "{\"count\":%d,\"badges\":[", BADGE_COUNT);
    if (len <= 0 || (size_t)len >= sizeof(buf)) goto err;
    httpd_resp_set_type(req, "application/json");
    set_no_store(req);
    if (httpd_resp_send_chunk(req, buf, len) != ESP_OK) return ESP_FAIL;
    for (int i = 0; i < BADGE_COUNT; i++) {
        char name[BADGE_NAME_MAX * 2], co[BADGE_COMPANY_MAX * 2];
        char ti[BADGE_TITLE_MAX * 2], qr[BADGE_QR_MAX * 2];
        if (!json_escape(name, sizeof(name), all[i].name)) name[0] = '\0';
        if (!json_escape(co, sizeof(co), all[i].company)) co[0] = '\0';
        if (!json_escape(ti, sizeof(ti), all[i].title)) ti[0] = '\0';
        if (!json_escape(qr, sizeof(qr), all[i].qr)) qr[0] = '\0';
        len = snprintf(buf, sizeof(buf),
                       "%s{\"i\":%d,\"name\":\"%s\",\"company\":\"%s\","
                       "\"title\":\"%s\",\"status\":%ld,\"qr\":\"%s\"}",
                       i ? "," : "", i, name, co, ti, (long)all[i].status, qr);
        if (len <= 0 || (size_t)len >= sizeof(buf) ||
            httpd_resp_send_chunk(req, buf, len) != ESP_OK) return ESP_FAIL;
    }
    if (httpd_resp_send_chunk(req, "]}", 2) != ESP_OK ||
        httpd_resp_send_chunk(req, NULL, 0) != ESP_OK) return ESP_FAIL;
    return ESP_OK;
err:
    return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "json");
}

esp_err_t badgeweb_save(httpd_req_t *req)
{
    int idx;
    if (!query_index(req, &idx)) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad index");
        return ESP_OK;
    }
    char body[1024];
    if (!read_body(req, body, sizeof(body))) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad body");
        return ESP_OK;
    }

    badge_info_t all[BADGE_COUNT];
    badge_load_all(all);
    badge_info_t *b = &all[idx];
    char tmp[BADGE_QR_MAX * 2];
    if (json_str(body, "name", tmp, sizeof(tmp))) {
        strncpy(b->name, tmp, BADGE_NAME_MAX - 1);
        b->name[BADGE_NAME_MAX - 1] = '\0';
    }
    if (json_str(body, "company", tmp, sizeof(tmp))) {
        strncpy(b->company, tmp, BADGE_COMPANY_MAX - 1);
        b->company[BADGE_COMPANY_MAX - 1] = '\0';
    }
    if (json_str(body, "title", tmp, sizeof(tmp))) {
        strncpy(b->title, tmp, BADGE_TITLE_MAX - 1);
        b->title[BADGE_TITLE_MAX - 1] = '\0';
    }
    if (json_str(body, "qr", tmp, sizeof(tmp))) {
        strncpy(b->qr, tmp, BADGE_QR_MAX - 1);
        b->qr[BADGE_QR_MAX - 1] = '\0';
    }
    int32_t st;
    if (json_int(body, "status", &st) && st >= -1 && st < BADGE_STATUS_COUNT)
        b->status = st;

    esp_err_t e = badge_save_all(all);
    if (e != ESP_OK)
        return send_status(req, "500 Internal Server Error", "save failed");
    httpd_resp_sendstr(req, "ok");
    return ESP_OK;
}

esp_err_t badgeweb_photo(httpd_req_t *req)
{
    int idx;
    if (!query_index(req, &idx)) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad index");
        return ESP_OK;
    }
    if (s_upload_lock) xSemaphoreTake(s_upload_lock, portMAX_DELAY);

    /* 分块流式写入,避免一次性 28KB 堆分配(SoftAP+httpd 活跃下易失败) */
    FILE *f = badge_photo_open_write(idx);
    if (!f) {
        if (s_upload_lock) xSemaphoreGive(s_upload_lock);
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "open fail");
    }

    uint8_t buf[512];
    uint32_t remaining = BADGE_PHOTO_SIZE, total = 0;
    bool ok = true;
    while (remaining > 0) {
        size_t want = remaining < sizeof(buf) ? remaining : sizeof(buf);
        int r = httpd_req_recv(req, (char *)buf, want);
        if (r <= 0) { ok = false; break; }
        if (fwrite(buf, 1, (size_t)r, f) != (size_t)r) { ok = false; break; }
        total += (uint32_t)r;
        remaining -= (uint32_t)r;
    }

    esp_err_t res = ok && total == BADGE_PHOTO_SIZE
        ? badge_photo_finish_write(idx, f)
        : (badge_photo_abort_write(idx, f), ESP_ERR_INVALID_SIZE);

    if (s_upload_lock) xSemaphoreGive(s_upload_lock);

    if (res != ESP_OK)
        return send_status(req, "500 Internal Server Error", "photo save failed");
    ESP_LOGI(TAG, "photo %d 上传完成(%uB)", idx, (unsigned)total);
    httpd_resp_sendstr(req, "ok");
    return ESP_OK;
}

esp_err_t badgeweb_redirect(httpd_req_t *req)
{
    if (strncmp(req->uri, "/mmtls/", 7) == 0) return ESP_FAIL;
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", PORTAL_URL);
    httpd_resp_set_hdr(req, "Connection", "close");
    set_no_store(req);
    esp_err_t err = httpd_resp_send(req, NULL, 0);
    if (err != ESP_OK) ESP_LOGW(TAG, "redirect fail uri=%s", req->uri);
    return err;
}

esp_err_t badgeweb_reject(httpd_req_t *req)
{
    ESP_LOGD(TAG, "background request closed method=%d uri=%s", req->method, req->uri);
    return ESP_FAIL;
}