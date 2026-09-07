// main/demo_wifi.c —— WiFi 热点信息页。
// 显示当前热点 SSID 和 HTTP 页面地址,提示用户用浏览器访问。
#include "demo.h"
#include "wifi_http.h"
#include "bsp_display.h"
#include "ui_pixel.h"
#include "lvgl.h"
#include "esp_log.h"

static const char *TAG = "demo_wifi";
static lv_obj_t *s_scr;
static lv_obj_t *s_ssid_label;
static lv_obj_t *s_url_label;

static void refresh_wifi_info(void)
{
    if (!s_ssid_label || !s_url_label) return;
    lv_label_set_text_fmt(s_ssid_label, "SSID: %s", g_ssid);
    lv_label_set_text(s_url_label, "Browser -> http://192.168.4.1");
}

static void wifi_timer_cb(lv_timer_t *t)
{
    (void)t;
    refresh_wifi_info();
}

void demo_wifi_enter(void)
{
    ESP_LOGI(TAG, "enter wifi page");
    s_scr = lv_obj_create(NULL);
    lv_disp_load_scr(s_scr);

    lv_obj_set_style_bg_color(s_scr, lv_color_hex(0xF7F8FB), LV_PART_MAIN);

    lv_obj_t *title = lv_label_create(s_scr);
    lv_label_set_text(title, "WiFi 热点信息");
    lv_obj_set_style_text_font(title, &lv_font_montserrat_22, LV_PART_MAIN);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 40);

    lv_obj_t *ssid = lv_label_create(s_scr);
    lv_label_set_text(ssid, "");
    lv_obj_set_style_text_font(ssid, &lv_font_montserrat_16, LV_PART_MAIN);
    lv_obj_align_to(ssid, title, LV_ALIGN_OUT_BOTTOM_MID, 0, 16);
    s_ssid_label = ssid;

    lv_obj_t *url = lv_label_create(s_scr);
    lv_label_set_text(url, "");
    lv_obj_set_style_text_font(url, &lv_font_montserrat_16, LV_PART_MAIN);
    lv_obj_set_style_text_color(url, lv_color_hex(0x687386), 0);
    lv_obj_align_to(url, ssid, LV_ALIGN_OUT_BOTTOM_MID, 0, 16);
    s_url_label = url;

    refresh_wifi_info();

    lv_timer_create(wifi_timer_cb, 2000, NULL);
}

void demo_wifi_exit(void)
{
    ESP_LOGI(TAG, "exit wifi page");
    if (s_scr) {
        lv_obj_del(s_scr);
        s_scr = NULL;
        s_ssid_label = NULL;
        s_url_label = NULL;
    }
}

void demo_wifi_key(bsp_btn_t btn, bsp_btn_ev_t ev)
{
    (void)btn;
    (void)ev;
}
