// main/wifi_http.c —— SoftAP 热点 + HTTP 上传/列表/删除
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <stdbool.h>
#include <sys/time.h>
#include <time.h>
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_wifi.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_system.h"
#include "nvs_flash.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "photo_store.h"
#include "audio_catalog.h"
#include "audio_config.h"
#include "audio_player.h"
#include "fam1_format.h"
#include "web_media.h"
#include "web_ui.h"
#include "app_config.h"     /* AFC_WIFI_MAX_CONNECTIONS / AFC_WIFI_CHANNEL / AFC_WIFI_COMPAT_LEGACY */

static const char *TAG = "wifihttp";
static const char *PORTAL_URL = "http://192.168.4.1/";

char g_ssid[32];   /* 定义:热点名(按 MAC 生成),wifi_http.h 供 app/demo_albums 复用 */



static void wifi_http_event_handler(void *arg, esp_event_base_t base,
                                    int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_AP_STACONNECTED) {
        const wifi_event_ap_staconnected_t *event = data;
        ESP_LOGI(TAG, "AP station connected mac=" MACSTR " aid=%u",
                 MAC2STR(event->mac), (unsigned)event->aid);
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_AP_STADISCONNECTED) {
        const wifi_event_ap_stadisconnected_t *event = data;
        ESP_LOGW(TAG, "AP station disconnected mac=" MACSTR " aid=%u reason=%u",
                 MAC2STR(event->mac), (unsigned)event->aid, (unsigned)event->reason);
    } else if (base == IP_EVENT && id == IP_EVENT_AP_STAIPASSIGNED) {
        const ip_event_ap_staipassigned_t *event = data;
        ESP_LOGI(TAG, "AP assigned ip=" IPSTR " mac=" MACSTR,
                 IP2STR(&event->ip), MAC2STR(event->mac));
    }
}

/* 固定热点名:统一为 FoloToy-Gallery，不随 MAC 变化 */
static void make_unique_ssid(void)
{
    snprintf(g_ssid, sizeof(g_ssid), "FoloToy-Gallery");
}

static SemaphoreHandle_t s_upload_lock = NULL;   /* 串行化上传，避免两路并发上传写同一张照片 */

static esp_err_t root_get(httpd_req_t *req);
static esp_err_t time_post(httpd_req_t *req);
static esp_err_t portal_redirect_get(httpd_req_t *req);
static esp_err_t reject_background_request(httpd_req_t *req);
static esp_err_t list_get(httpd_req_t *req);
static esp_err_t photo_get(httpd_req_t *req);
static esp_err_t upload_post(httpd_req_t *req);
static esp_err_t upload_animation_post(httpd_req_t *req);
static esp_err_t delete_post(httpd_req_t *req);
static esp_err_t audio_list_get(httpd_req_t *req);
static esp_err_t audio_upload_post(httpd_req_t *req);
static esp_err_t audio_delete_post(httpd_req_t *req);
static esp_err_t audio_control_post(httpd_req_t *req);

static void set_no_store(httpd_req_t *req)
{
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
}

esp_err_t wifi_http_start(void)
{
    /* 全局基础设施(event loop/netif/nvs) */
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                               wifi_http_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_AP_STAIPASSIGNED,
                                               wifi_http_event_handler, NULL));
    esp_netif_create_default_wifi_ap();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    make_unique_ssid();
    wifi_config_t wc = {
        .ap = { .ssid_len = 0, .password = "", .max_connection = AFC_WIFI_MAX_CONNECTIONS,
                .authmode = WIFI_AUTH_OPEN, .channel = AFC_WIFI_CHANNEL,
                .beacon_interval = 100 },
    };
    strncpy((char *)wc.ap.ssid, g_ssid, sizeof(wc.ap.ssid) - 1);
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &wc));
#if AFC_WIFI_COMPAT_LEGACY
    ESP_ERROR_CHECK(esp_wifi_set_protocol(WIFI_IF_AP, WIFI_PROTOCOL_11B | WIFI_PROTOCOL_11G));
#endif
    ESP_ERROR_CHECK(esp_wifi_start());
#if AFC_WIFI_COMPAT_LEGACY
    ESP_ERROR_CHECK(esp_wifi_set_bandwidth(WIFI_IF_AP, WIFI_BW_HT20));
#endif
    ESP_LOGI(TAG, "SoftAP config: channel=%d max_conn=%d compat_legacy=%d heap=%lu",
             AFC_WIFI_CHANNEL, AFC_WIFI_MAX_CONNECTIONS, AFC_WIFI_COMPAT_LEGACY,
             (unsigned long)esp_get_free_heap_size());

    httpd_config_t hc = HTTPD_DEFAULT_CONFIG();
    hc.max_uri_handlers = 14;
    hc.max_open_sockets = 3;
    hc.backlog_conn = 2;
    hc.recv_wait_timeout = 2;
    hc.send_wait_timeout = 10;
    hc.lru_purge_enable = true;
    hc.stack_size = 6144;
    hc.uri_match_fn = httpd_uri_match_wildcard;
    httpd_handle_t server = NULL;
    ESP_ERROR_CHECK(httpd_start(&server, &hc));

    s_upload_lock = xSemaphoreCreateMutex();   /* 上传互斥锁 */

    const httpd_uri_t uris[] = {
        { .uri = "/",       .method = HTTP_GET,  .handler = root_get,    .user_ctx = NULL },
        { .uri = "/list",   .method = HTTP_GET,  .handler = list_get,    .user_ctx = NULL },
        { .uri = "/photo",  .method = HTTP_GET,  .handler = photo_get,   .user_ctx = NULL },
        { .uri = "/upload", .method = HTTP_POST, .handler = upload_post, .user_ctx = NULL },
        { .uri = "/upload-animation", .method = HTTP_POST, .handler = upload_animation_post, .user_ctx = NULL },
        { .uri = "/delete", .method = HTTP_POST, .handler = delete_post, .user_ctx = NULL },
        { .uri = "/time", .method = HTTP_POST, .handler = time_post, .user_ctx = NULL },
        { .uri = "/audio/list", .method = HTTP_GET, .handler = audio_list_get, .user_ctx = NULL },
        { .uri = "/audio/upload", .method = HTTP_POST, .handler = audio_upload_post, .user_ctx = NULL },
        { .uri = "/audio/delete", .method = HTTP_POST, .handler = audio_delete_post, .user_ctx = NULL },
        { .uri = "/audio/control", .method = HTTP_POST, .handler = audio_control_post, .user_ctx = NULL },
        { .uri = "/*",       .method = HTTP_GET,  .handler = portal_redirect_get, .user_ctx = NULL },
        { .uri = "/*",       .method = HTTP_POST, .handler = reject_background_request, .user_ctx = NULL },
        { .uri = "/*",       .method = HTTP_HEAD, .handler = reject_background_request, .user_ctx = NULL },
    };
    for (unsigned i = 0; i < sizeof(uris) / sizeof(uris[0]); i++)
        ESP_ERROR_CHECK(httpd_register_uri_handler(server, &uris[i]));

    ESP_LOGI(TAG, "SoftAP 就绪：%s / %s", g_ssid, PORTAL_URL);
    return ESP_OK;
}

static esp_err_t root_get(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html");
    httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
    set_no_store(req);
    return httpd_resp_send(req, (const char *)WEB_UI_HTML, WEB_UI_HTML_LEN);
}

/* ── 时区/时间持久化(NVS)────────────────────────────────────────────
 * 浏览器 POST /time 时把时区偏移(tz_min)与 epoch 存 NVS;
 * 开机(wifi_http_restore_tz/wifi_http_restore_time)从 NVS 恢复,
 * 使软重启后 localtime 显示仍正确。 */
#define TIME_NVS_NS "time"
#define TIME_NVS_TZ "tz_min"   /* int32: getTimezoneOffset,UTC-本地(分钟) */
#define TIME_NVS_EP "epoch"    /* int64: 最近一次同步的 unix epoch 秒 */
#define TIME_INVALID_OFF INT32_MIN

static bool s_nvs_ready = false;
static void time_nvs_ensure(void)
{
    if (s_nvs_ready) return;
    esp_err_t e = nvs_flash_init();
    if (e == ESP_ERR_NVS_NO_FREE_PAGES || e == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        e = nvs_flash_init();
    }
    if (e == ESP_OK) s_nvs_ready = true;
}

static void time_nvs_save(int32_t off, int64_t epoch)
{
    time_nvs_ensure();
    nvs_handle_t h;
    if (nvs_open(TIME_NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    if (off != TIME_INVALID_OFF) nvs_set_i32(h, TIME_NVS_TZ, off);
    if (epoch > 0) nvs_set_i64(h, TIME_NVS_EP, epoch);
    nvs_commit(h);
    nvs_close(h);
}

static void time_nvs_load(int32_t *off, int64_t *epoch)
{
    *off = TIME_INVALID_OFF;
    *epoch = 0;
    time_nvs_ensure();
    nvs_handle_t h;
    if (nvs_open(TIME_NVS_NS, NVS_READONLY, &h) != ESP_OK) return;
    nvs_get_i32(h, TIME_NVS_TZ, off);
    nvs_get_i64(h, TIME_NVS_EP, epoch);
    nvs_close(h);
}

void wifi_http_restore_tz(void)
{
    int32_t off; int64_t epoch;
    time_nvs_load(&off, &epoch);
    if (off == TIME_INVALID_OFF) return;
    long lsec = -(long)off * 60;               /* local - UTC(秒) */
    char sign = (lsec >= 0) ? '-' : '+';
    char tz[16];
    snprintf(tz, sizeof(tz), "CST%c%02d:%02d", sign, (int)abs(lsec) / 3600,
             ((int)abs(lsec) / 60) % 60);
    setenv("TZ", tz, 1);
    tzset();
    ESP_LOGI(TAG, "restored TZ '%s' (off=%dmin)", tz, off);
}

void wifi_http_restore_time(void)
{
    int32_t off; int64_t epoch;
    time_nvs_load(&off, &epoch);
    if (epoch <= 1700000000LL) return;
    time_t now = time(NULL);
    if (now >= epoch) return;
    struct timeval tv = { (time_t)epoch, 0 };
    settimeofday(&tv, NULL);
    ESP_LOGI(TAG, "restored epoch=%lld", epoch);
}

/* POST /time?ts=<epoch秒> —— 一键同步设备时间(浏览器当前时间) */
static esp_err_t time_post(httpd_req_t *req)
{
    char qbuf[64] = {0};
    if (httpd_req_get_url_query_str(req, qbuf, sizeof(qbuf)) != ESP_OK ||
        *qbuf == '\0') {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "missing ?ts=");
        return ESP_FAIL;
    }
    char ts_str[24] = {0};
    if (httpd_query_key_value(qbuf, "ts", ts_str, sizeof(ts_str)) != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "no ts param");
        return ESP_FAIL;
    }
    char *end = NULL;
    long long ts = strtoll(ts_str, &end, 10);
    if (end == ts_str || ts <= 0) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad ts");
        return ESP_FAIL;
    }
    struct timeval tv = { (time_t)ts, 0 };
    char tzbuf[16] = {0};
    char tz[16] = {0};
    int32_t off_min = TIME_INVALID_OFF;
    if (httpd_query_key_value(qbuf, "tz", tzbuf, sizeof(tzbuf)) == ESP_OK && *tzbuf != '\0') {
        off_min = (int32_t)atoi(tzbuf);          /* getTimezoneOffset: UTC - local(分钟) */
        long lsec = -(long)off_min * 60;         /* local - UTC(秒), 东八区为 +28800 */
        char sign = (lsec >= 0) ? '-' : '+';     /* POSIX: 东侧正偏移用 '-' 号 */
        int h = (int)abs(lsec) / 3600;
        int m = ((int)abs(lsec) / 60) % 60;
        snprintf(tz, sizeof(tz), "CST%c%02d:%02d", sign, h, m);
        setenv("TZ", tz, 1);
        tzset();
        ESP_LOGI(TAG, "time TZ set '%s'", tz);
    }
    int r = settimeofday(&tv, NULL);
    ESP_LOGI(TAG, "time sync ts=%lld -> settimeofday=%d", ts, r);
    time_nvs_save(off_min, (int64_t)ts);
    httpd_resp_set_type(req, "application/json");
    const char *body = r == 0 ? "{\"ok\":true}" : "{\"ok\":false}";
    return httpd_resp_sendstr(req, body);
}

static esp_err_t portal_redirect_get(httpd_req_t *req)
{
    if (strncmp(req->uri, "/mmtls/", 7) == 0)
        return ESP_FAIL;

    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", PORTAL_URL);
    httpd_resp_set_hdr(req, "Connection", "close");
    set_no_store(req);
    esp_err_t err = httpd_resp_send(req, NULL, 0);
    if (err != ESP_OK)
        ESP_LOGW(TAG, "portal: redirect fail uri=%s", req->uri);
    return err;
}

static esp_err_t reject_background_request(httpd_req_t *req)
{
    ESP_LOGD(TAG, "background request closed method=%d uri=%s", req->method, req->uri);
    return ESP_FAIL;
}

static esp_err_t list_get(httpd_req_t *req)
{
    media_info_t items[MEDIA_MAX_ITEMS];
    uint32_t count = photo_store_snapshot(items, MEDIA_MAX_ITEMS, NULL, NULL);
    uint32_t total_bytes = 0, free_bytes = 0;
    if (count > MEDIA_MAX_ITEMS ||
        photo_store_space(&total_bytes, &free_bytes) != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "storage info");
        return ESP_OK;
    }

    char buf[192];
    size_t len = web_media_list_header(buf, sizeof(buf), count,
                                       total_bytes, free_bytes);
    if (len == 0) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "json");
        return ESP_OK;
    }
    httpd_resp_set_type(req, "application/json");
    set_no_store(req);
    if (httpd_resp_send_chunk(req, buf, len) != ESP_OK) return ESP_FAIL;
    for (uint32_t i = 0; i < count; i++) {
        len = web_media_list_item(buf, sizeof(buf), i, &items[i]);
        if (len == 0 || httpd_resp_send_chunk(req, buf, len) != ESP_OK) return ESP_FAIL;
    }
    if (httpd_resp_send_chunk(req, "]}", 2) != ESP_OK ||
        httpd_resp_send_chunk(req, NULL, 0) != ESP_OK) return ESP_FAIL;
    return ESP_OK;
}

#define TN_BATCH_ROWS 2

typedef struct {
    uint32_t index;
    uint32_t generation;
} thumbnail_reader_t;

static bool thumbnail_read(void *ctx, uint32_t offset, void *out, size_t len)
{
    thumbnail_reader_t *reader = ctx;
    return photo_store_read_at(reader->index, reader->generation, offset, out, len);
}

/* 返回某张照片的网页预览。分批生成和发送，避免大块堆分配，
 * 也避免大量小分块拖住单线程 HTTP server。 */
static esp_err_t photo_get(httpd_req_t *req)
{
    uint32_t idx = 0;
    char q[32];
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK) {
        char v[16];
        if (httpd_query_key_value(q, "i", v, sizeof(v)) == ESP_OK)
            idx = (uint32_t)strtoul(v, NULL, 10);
    }
    media_info_t info;
    uint32_t generation;
    if (!photo_store_item_snapshot(idx, &info, &generation)) {
        set_no_store(req);
        httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "no photo");
        return ESP_OK;
    }

    thumbnail_reader_t reader = { .index = idx, .generation = generation };
    uint8_t chunk[TN_BATCH_ROWS * WEB_THUMB_WIDTH * 2];
    httpd_resp_set_type(req, "application/octet-stream");
    set_no_store(req);
    for (uint32_t oy = 0; oy < WEB_THUMB_HEIGHT; oy += TN_BATCH_ROWS) {
        uint32_t rows = WEB_THUMB_HEIGHT - oy;
        if (rows > TN_BATCH_ROWS) rows = TN_BATCH_ROWS;
        size_t len = (size_t)rows * WEB_THUMB_WIDTH * 2u;
        if (!web_media_thumbnail_rows(&info, thumbnail_read, &reader,
                                      oy, rows, chunk, sizeof(chunk))) {
            ESP_LOGW(TAG, "photo: read fail idx=%lu row=%lu generation=%lu",
                     (unsigned long)idx, (unsigned long)oy,
                     (unsigned long)generation);
            return ESP_FAIL;
        }
        if (httpd_resp_send_chunk(req, (const char *)chunk, len) != ESP_OK) {
            ESP_LOGW(TAG, "photo: send chunk fail idx=%lu row=%lu",
                     (unsigned long)idx, (unsigned long)oy);
            return ESP_FAIL;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }

    if (httpd_resp_send_chunk(req, NULL, 0) != ESP_OK) {
        ESP_LOGW(TAG, "photo: finish chunk fail idx=%lu", (unsigned long)idx);
        return ESP_FAIL;
    }
    return ESP_OK;
}

static esp_err_t send_status(httpd_req_t *req, const char *status, const char *message)
{
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "text/plain");
    set_no_store(req);
    return httpd_resp_sendstr(req, message);
}

static esp_err_t reject_upload(httpd_req_t *req, web_media_upload_result_t result)
{
    switch (result) {
    case WEB_MEDIA_UPLOAD_BAD_SIZE:
        return send_status(req, "413 Payload Too Large", "bad media size");
    case WEB_MEDIA_UPLOAD_FULL:
        return send_status(req, "409 Conflict", "gallery full");
    case WEB_MEDIA_UPLOAD_NO_SPACE:
        return send_status(req, "507 Insufficient Storage", "not enough space");
    case WEB_MEDIA_UPLOAD_UNHEALTHY:
        return send_status(req, "409 Conflict", "storage needs repair");
    default:
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "upload");
    }
}

static esp_err_t receive_media(httpd_req_t *req, media_type_t type)
{
    if (s_upload_lock) xSemaphoreTake(s_upload_lock, portMAX_DELAY);
    esp_err_t response = ESP_OK;
    FILE *file = NULL;
    uint32_t content_length = (uint32_t)req->content_len;
    uint32_t free_bytes = 0;
    if (photo_store_space(NULL, &free_bytes) != ESP_OK) {
        response = httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "storage info");
        goto done;
    }

    web_media_upload_result_t check = web_media_check_upload(
        type, content_length, photo_store_count(), photo_store_healthy(), free_bytes);
    if (check != WEB_MEDIA_UPLOAD_OK) {
        ESP_LOGW(TAG, "upload rejected type=%d size=%lu reason=%d", type,
                 (unsigned long)content_length, check);
        response = reject_upload(req, check);
        goto done;
    }
    esp_err_t start_err = photo_store_start_media_add(type, content_length, &file);
    if (start_err != ESP_OK) {
        ESP_LOGE(TAG, "upload open fail: %s", esp_err_to_name(start_err));
        response = start_err == ESP_ERR_NO_MEM
            ? send_status(req, "507 Insufficient Storage", "not enough space")
            : httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "open");
        goto done;
    }

    ESP_LOGI(TAG, "upload begin type=%d content_len=%lu", type,
             (unsigned long)content_length);
    uint8_t buf[1024];
    uint32_t remaining = content_length;
    size_t written = 0;
    uint32_t timeout_count = 0;
    while (remaining > 0) {
        size_t want = remaining < sizeof(buf) ? remaining : sizeof(buf);
        int r = httpd_req_recv(req, (char *)buf, want);
        if (r == HTTPD_SOCK_ERR_TIMEOUT && timeout_count++ < 2) continue;
        if (r <= 0) {
            ESP_LOGE(TAG, "upload recv fail r=%d remaining=%lu written=%u",
                     r, (unsigned long)remaining, (unsigned)written);
            photo_store_abort_media_add(file);
            file = NULL;
            response = send_status(req, "408 Request Timeout", "upload interrupted");
            goto done;
        }
        timeout_count = 0;
        size_t w = fwrite(buf, 1, (size_t)r, file);
        if (w != (size_t)r) {
            ESP_LOGE(TAG, "upload write short %u/%d", (unsigned)w, r);
            photo_store_abort_media_add(file);
            file = NULL;
            response = httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "write");
            goto done;
        }
        written += w;
        remaining -= (uint32_t)r;
    }
    int close_result = fclose(file);
    file = NULL;
    if (written != content_length || close_result != 0) {
        photo_store_abort_media_add(NULL);
        ESP_LOGE(TAG, "upload close or size fail written=%u expected=%lu",
                 (unsigned)written, (unsigned long)content_length);
        response = httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "close");
        goto done;
    }
    file = NULL;
    esp_err_t finish_err = photo_store_finish_media_add();
    if (finish_err != ESP_OK) {
        ESP_LOGE(TAG, "upload validation fail %s", esp_err_to_name(finish_err));
        response = send_status(req, "422 Unprocessable Content", "media validation failed");
        goto done;
    }
    ESP_LOGI(TAG, "upload done type=%d count=%lu", type,
             (unsigned long)photo_store_count());
    response = httpd_resp_sendstr(req, "ok");

done:
    if (file) photo_store_abort_media_add(file);
    if (s_upload_lock) xSemaphoreGive(s_upload_lock);
    return response;
}

static esp_err_t upload_post(httpd_req_t *req)
{
    return receive_media(req, MEDIA_PHOTO);
}

static esp_err_t upload_animation_post(httpd_req_t *req)
{
    return receive_media(req, MEDIA_ANIMATION);
}

static const char *audio_mode_name(audio_mode_t mode)
{
    switch (mode) {
    case AUDIO_MODE_ONE: return "one";
    case AUDIO_MODE_RANDOM: return "random";
    default: return "loop";
    }
}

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

static esp_err_t audio_list_get(httpd_req_t *req)
{
    audio_track_t tracks[AUDIO_MAX_TRACKS];
    uint32_t generation = 0;
    bool healthy = false;
    uint32_t count = audio_catalog_snapshot(tracks, AUDIO_MAX_TRACKS, &generation, &healthy);
    uint32_t total_bytes = 0, free_bytes = 0;
    if (count > AUDIO_MAX_TRACKS || photo_store_space(&total_bytes, &free_bytes) != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "audio storage info");
        return ESP_OK;
    }

    const audio_config_t *cfg = audio_config_get();
    audio_player_state_t state = audio_player_state();
    char buf[384];
    int len = snprintf(buf, sizeof(buf),
        "{\"count\":%lu,\"total\":%lu,\"free\":%lu,"
        "\"healthy\":%s,\"generation\":%lu,"
        "\"config\":{\"volume\":%u,\"mode\":\"%s\",\"screenOffPlay\":%s,\"current\":%ld},"
        "\"state\":{\"playing\":%s,\"current\":%ld},\"tracks\":[",
        (unsigned long)count, (unsigned long)total_bytes, (unsigned long)free_bytes,
        healthy ? "true" : "false", (unsigned long)generation,
        (unsigned)cfg->volume, audio_mode_name(cfg->mode),
        cfg->screen_off_play ? "true" : "false", (long)cfg->current_index,
        state.playing ? "true" : "false", (long)state.current_index);
    if (len <= 0 || (size_t)len >= sizeof(buf)) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "audio json");
        return ESP_OK;
    }
    httpd_resp_set_type(req, "application/json");
    set_no_store(req);
    if (httpd_resp_send_chunk(req, buf, len) != ESP_OK) return ESP_FAIL;
    for (uint32_t i = 0; i < count; i++) {
        char title[140];
        if (!json_escape(title, sizeof(title), tracks[i].title)) {
            httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "audio title");
            return ESP_OK;
        }
        len = snprintf(buf, sizeof(buf),
                       "%s{\"i\":%lu,\"title\":\"%s\",\"sr\":%u,"
                       "\"duration\":%lu,\"samples\":%lu,\"size\":%lu}",
                       i ? "," : "", (unsigned long)i, title,
                       (unsigned)tracks[i].sample_rate,
                       (unsigned long)tracks[i].duration_ms,
                       (unsigned long)tracks[i].sample_count,
                       (unsigned long)tracks[i].size);
        if (len <= 0 || (size_t)len >= sizeof(buf) ||
            httpd_resp_send_chunk(req, buf, len) != ESP_OK) return ESP_FAIL;
    }
    if (httpd_resp_send_chunk(req, "]}", 2) != ESP_OK ||
        httpd_resp_send_chunk(req, NULL, 0) != ESP_OK) return ESP_FAIL;
    return ESP_OK;
}

static esp_err_t audio_upload_post(httpd_req_t *req)
{
    if (s_upload_lock && xSemaphoreTake(s_upload_lock, 0) != pdTRUE)
        return send_status(req, "409 Conflict", "storage busy");

    esp_err_t response = ESP_OK;
    FILE *file = NULL;
    bool was_playing = false;
    uint32_t content_length = (uint32_t)req->content_len;
    uint32_t free_bytes = 0;

    audio_player_shutdown_for_storage(&was_playing);
    if (!audio_catalog_healthy()) {
        response = send_status(req, "409 Conflict", "audio storage busy");
        goto done;
    }
    if (content_length == 0 || content_length > FAM1_MAX_FILE_SIZE) {
        response = send_status(req, "413 Payload Too Large", "bad audio size");
        goto done;
    }
    if (photo_store_space(NULL, &free_bytes) != ESP_OK) {
        response = httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "storage info");
        goto done;
    }
    if (free_bytes < content_length ||
        free_bytes - content_length < PHOTO_STORE_FREE_RESERVE) {
        response = send_status(req, "507 Insufficient Storage", "not enough space");
        goto done;
    }
    esp_err_t start_err = audio_catalog_start_add(content_length, &file);
    if (start_err != ESP_OK) {
        response = send_status(req, "409 Conflict", "audio storage busy");
        goto done;
    }

    uint8_t buf[1024];
    uint32_t remaining = content_length;
    uint32_t timeout_count = 0;
    uint32_t written = 0;
    while (remaining > 0) {
        size_t want = remaining < sizeof(buf) ? remaining : sizeof(buf);
        int r = httpd_req_recv(req, (char *)buf, want);
        if (r == HTTPD_SOCK_ERR_TIMEOUT && timeout_count++ < 2) continue;
        if (r <= 0) {
            audio_catalog_abort_add(file);
            file = NULL;
            response = send_status(req, "408 Request Timeout", "upload interrupted");
            goto done;
        }
        timeout_count = 0;
        size_t w = fwrite(buf, 1, (size_t)r, file);
        if (w != (size_t)r) {
            audio_catalog_abort_add(file);
            file = NULL;
            response = httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "audio write");
            goto done;
        }
        written += (uint32_t)w;
        remaining -= (uint32_t)r;
    }
    if (fclose(file) != 0 || written != content_length) {
        file = NULL;
        audio_catalog_abort_add(NULL);
        response = httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "audio close");
        goto done;
    }
    file = NULL;
    esp_err_t finish_err = audio_catalog_finish_add();
    if (finish_err != ESP_OK) {
        response = send_status(req, "422 Unprocessable Content", "audio validation failed");
        goto done;
    }
    response = httpd_resp_sendstr(req, "ok");

done:
    if (file) audio_catalog_abort_add(file);
    audio_player_resume_after_storage(was_playing);
    if (s_upload_lock) xSemaphoreGive(s_upload_lock);
    return response;
}

static bool query_index(httpd_req_t *req, uint32_t *index)
{
    char q[32], v[16];
    if (!index || httpd_req_get_url_query_str(req, q, sizeof(q)) != ESP_OK)
        return false;
    if (httpd_query_key_value(q, "i", v, sizeof(v)) != ESP_OK) return false;
    *index = (uint32_t)strtoul(v, NULL, 10);
    return true;
}

static esp_err_t audio_delete_post(httpd_req_t *req)
{
    uint32_t index = 0;
    if (!query_index(req, &index)) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "missing index");
        return ESP_OK;
    }
    if (s_upload_lock && xSemaphoreTake(s_upload_lock, 0) != pdTRUE)
        return send_status(req, "409 Conflict", "storage busy");

    bool was_playing = false;
    audio_player_state_t before = audio_player_state();
    audio_player_shutdown_for_storage(&was_playing);
    esp_err_t err = audio_catalog_delete(index);
    if (err == ESP_OK) {
        audio_config_t cfg = *audio_config_get();
        audio_config_clamp(&cfg, audio_catalog_count());
        audio_config_save(&cfg);
    }
    bool resume_playing = was_playing && before.current_index >= 0 &&
                          (uint32_t)before.current_index != index;
    audio_player_resume_after_storage(resume_playing);
    if (s_upload_lock) xSemaphoreGive(s_upload_lock);
    if (err != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "audio delete fail");
        return ESP_OK;
    }
    httpd_resp_sendstr(req, "ok");
    return ESP_OK;
}

static bool read_small_body(httpd_req_t *req, char *body, size_t body_size)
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

static bool body_has_action(const char *body, const char *action)
{
    char pattern[48];
    int n = snprintf(pattern, sizeof(pattern), "\"action\":\"%s\"", action);
    return n > 0 && (size_t)n < sizeof(pattern) && strstr(body, pattern) != NULL;
}

static bool body_int_value(const char *body, const char *key, int32_t *value)
{
    char pattern[24];
    int n = snprintf(pattern, sizeof(pattern), "\"%s\":", key);
    if (n <= 0 || (size_t)n >= sizeof(pattern)) return false;
    const char *p = strstr(body, pattern);
    if (!p) return false;
    p += strlen(pattern);
    char *end = NULL;
    long parsed = strtol(p, &end, 10);
    if (end == p) return false;
    *value = (int32_t)parsed;
    return true;
}

static bool body_bool_value(const char *body, const char *key, bool *value)
{
    char pattern[28];
    int n = snprintf(pattern, sizeof(pattern), "\"%s\":", key);
    if (n <= 0 || (size_t)n >= sizeof(pattern)) return false;
    const char *p = strstr(body, pattern);
    if (!p) return false;
    p += strlen(pattern);
    if (strncmp(p, "true", 4) == 0) { *value = true; return true; }
    if (strncmp(p, "false", 5) == 0) { *value = false; return true; }
    return false;
}

static esp_err_t audio_control_post(httpd_req_t *req)
{
    char body[160];
    if (!read_small_body(req, body, sizeof(body))) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad audio control");
        return ESP_OK;
    }

    audio_player_cmd_t cmd = {0};
    bool player_command = true;
    bool start_playback = false;
    audio_config_t cfg = *audio_config_get();
    if (body_has_action(body, "toggle")) cmd.type = AUDIO_PLAYER_CMD_TOGGLE;
    else if (body_has_action(body, "play")) cmd.type = AUDIO_PLAYER_CMD_PLAY;
    else if (body_has_action(body, "pause")) cmd.type = AUDIO_PLAYER_CMD_PAUSE;
    else if (body_has_action(body, "next")) cmd.type = AUDIO_PLAYER_CMD_NEXT;
    else if (body_has_action(body, "previous")) cmd.type = AUDIO_PLAYER_CMD_PREV;
    else if (body_has_action(body, "setTrack")) {
        int32_t value;
        if (!body_int_value(body, "index", &value)) goto bad;
        cmd.type = AUDIO_PLAYER_CMD_SET_TRACK;
        cmd.index = value;
        cfg.current_index = value;
        start_playback = true;
    } else if (body_has_action(body, "setVolume")) {
        int32_t value;
        if (!body_int_value(body, "volume", &value) || value < 0 || value > 100) goto bad;
        cmd.type = AUDIO_PLAYER_CMD_SET_VOLUME;
        cmd.volume = (uint8_t)value;
        cfg.volume = (uint8_t)value;
    } else if (body_has_action(body, "setMode")) {
        cmd.type = AUDIO_PLAYER_CMD_SET_MODE;
        if (strstr(body, "\"mode\":\"one\"")) cmd.mode = AUDIO_MODE_ONE;
        else if (strstr(body, "\"mode\":\"random\"")) cmd.mode = AUDIO_MODE_RANDOM;
        else if (strstr(body, "\"mode\":\"loop\"")) cmd.mode = AUDIO_MODE_LOOP;
        else goto bad;
        cfg.mode = cmd.mode;
    } else if (body_has_action(body, "setScreenOffPlay")) {
        bool enabled;
        if (!body_bool_value(body, "enabled", &enabled)) goto bad;
        cfg.screen_off_play = enabled;
        player_command = false;
    } else {
        goto bad;
    }

    if (player_command && audio_player_command(&cmd) != ESP_OK) goto bad;
    if (start_playback) {
        audio_player_cmd_t play = { .type = AUDIO_PLAYER_CMD_PLAY };
        if (audio_player_command(&play) != ESP_OK) goto bad;
    }
    audio_config_clamp(&cfg, audio_catalog_count());
    if (audio_config_save(&cfg) != ESP_OK)
        return send_status(req, "500 Internal Server Error", "audio config save failed");
    httpd_resp_sendstr(req, "ok");
    return ESP_OK;

bad:
    httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad audio control");
    return ESP_OK;
}

static esp_err_t delete_post(httpd_req_t *req)
{
    char q[32];
    uint32_t i = 0;
    bool has_i = false;
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK) {
        char v[16];
        if (httpd_query_key_value(q, "i", v, sizeof(v)) == ESP_OK) {
            i = (uint32_t)strtoul(v, NULL, 10);
            has_i = true;
        }
    }
    if (!has_i) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "missing index");
        return ESP_OK;
    }
    esp_err_t err = photo_store_delete(i);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "delete: idx=%lu fail %s", (unsigned long)i, esp_err_to_name(err));
        httpd_resp_send_err(req,
                            err == ESP_ERR_INVALID_ARG ? HTTPD_400_BAD_REQUEST : HTTPD_500_INTERNAL_SERVER_ERROR,
                            "delete fail");
        return ESP_OK;
    }
    httpd_resp_sendstr(req, "ok");
    return ESP_OK;
}
