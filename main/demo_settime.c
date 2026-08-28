// main/demo_settime.c —— 设置系统年月日时分(设备无 RTC,断电后时间会丢失,
// 但每次开机后或首次使用时可以手动校正)。
//
// UI 布局:
//   标题栏: "SET TIME"
//   5 个并排字段卡片: YEAR / MON / DAY / HOUR / MINUTE
//   每个字段一张蓝色卡片,内部显示两位或四位数字。
//
// 按键语义:
//   UP 短按   当前字段值 -1(自动进位/借位, 如 MONTH=1 按 UP→12)
//   DOWN 短按 当前字段值 +1
//   OK 短按   右移一个字段(YEAR→MON→DAY→HOUR→MIN→SAVE→YEAR...)
//            在 SAVE 卡片上按 OK:写入系统时间并退出到 Settings 列表(由main.c长按OK实现,这里不处理)
//   OK 长按   返回上一级(由 main.c 全局拦截,本页不处理)
#include "demo.h"
#include "ui_pixel.h"
#include "lvgl.h"
#include "esp_log.h"
#include <time.h>
#include <sys/time.h>

#define SCREEN_W 240
#define SCREEN_H 320
#define FIELD_COUNT 5  // YEAR MON DAY HOUR MIN

// 字段在界面上的顺序与范围
typedef struct {
    const char *label;
    int min;
    int max;
    int digits;
} field_def_t;

static const field_def_t FIELDS[FIELD_COUNT] = {
    { "YEAR",  2024, 2099, 4 },
    { "MON",    1,    12,   2 },
    { "DAY",    1,    31,   2 },
    { "HOUR",   0,    23,   2 },
    { "MIN",    0,    59,   2 },
};

static const char *TAG = "settime";

static lv_obj_t *s_scr;
static lv_obj_t *s_title;
// 每个字段两张标签: 字段名(上半小), 数值(下半大)
static lv_obj_t *s_lbl_name[FIELD_COUNT];
static lv_obj_t *s_lbl_val[FIELD_COUNT];
static lv_obj_t *s_cards[FIELD_COUNT];
// 底部保存提示
static lv_obj_t *s_save_lbl;

static int  s_sel = 0;   // 当前选中的字段 0..4
static int  s_vals[FIELD_COUNT];

// 根据年月求某月最大天数(简化版,1900-2099 都对)
static int max_days(int y, int m)
{
    static const char md[] = {31,28,31,30,31,30,31,31,30,31,30,31};
    if (m != 2) return md[m - 1];
    bool leap = (y % 4 == 0 && y % 100 != 0) || (y % 400 == 0);
    return leap ? 29 : 28;
}

// 夹取 & 同步 DAY 的合法范围(可能月份变了, DAY 越界)
static void clamp_all(void)
{
    if (s_vals[0] < FIELDS[0].min) s_vals[0] = FIELDS[0].min;
    if (s_vals[0] > FIELDS[0].max) s_vals[0] = FIELDS[0].max;
    for (int i = 1; i < FIELD_COUNT; i++) {
        if (s_vals[i] < FIELDS[i].min) s_vals[i] = FIELDS[i].min;
        if (s_vals[i] > FIELDS[i].max) s_vals[i] = FIELDS[i].max;
    }
    // DAY 上界特殊处理
    int dmax = max_days(s_vals[0], s_vals[1]);
    if (s_vals[2] > dmax) s_vals[2] = dmax;
}

static void refresh_field(int i)
{
    if (!s_lbl_val[i]) return;
    const field_def_t *f = &FIELDS[i];
    if (f->digits == 4)
        lv_label_set_text_fmt(s_lbl_val[i], "%04d", s_vals[i]);
    else
        lv_label_set_text_fmt(s_lbl_val[i], "%02d", s_vals[i]);
}

static void refresh_selection(void)
{
    for (int i = 0; i < FIELD_COUNT; i++) {
        ui_pixel_set_selected(s_cards[i], (i == s_sel), true);
        // 选中时数字放大+加亮
        lv_obj_set_style_text_color(s_lbl_val[i],
            i == s_sel ? lv_color_hex(UI_INK) : lv_color_hex(0xFFFFFF), 0);
    }
    if (s_save_lbl) {
        lv_obj_set_style_text_color(s_save_lbl,
            lv_color_hex(0x88CCFF), 0);
    }
}

static void read_current_time(void)
{
    time_t now = time(NULL);
    struct tm t;
    localtime_r(&now, &t);
    s_vals[0] = t.tm_year + 1900;
    s_vals[1] = t.tm_mon + 1;
    s_vals[2] = t.tm_mday;
    s_vals[3] = t.tm_hour;
    s_vals[4] = t.tm_min;
    clamp_all();
}

static void write_time_to_system(void)
{
    struct tm tm = {0};
    tm.tm_year = s_vals[0] - 1900;
    tm.tm_mon  = s_vals[1] - 1;
    tm.tm_mday = s_vals[2];
    tm.tm_hour = s_vals[3];
    tm.tm_min  = s_vals[4];
    tm.tm_sec  = 0;
    tm.tm_isdst = -1;
    time_t t = mktime(&tm);
    if (t < 0) {
        ESP_LOGW(TAG, "mktime fail (Y=%d M=%d D=%d %02d:%02d)",
                 s_vals[0], s_vals[1], s_vals[2], s_vals[3], s_vals[4]);
        return;
    }
    struct timeval tv = { t, 0 };
    int r = settimeofday(&tv, NULL);
    ESP_LOGI(TAG, "settimeofday -> %d, epoch=%ld", r, (long)t);
    if (r == 0 && s_save_lbl) {
        lv_label_set_text(s_save_lbl, " SAVED! ");
        lv_obj_set_style_bg_color(s_save_lbl, lv_color_hex(0x39FF88), 0);
        lv_obj_set_style_text_color(s_save_lbl, lv_color_hex(0x06230F), 0);
    }
}

void demo_settime_enter(void)
{
    s_sel = 0;
    read_current_time();

    s_scr = lv_obj_create(NULL);
    lv_obj_set_size(s_scr, SCREEN_W, SCREEN_H);
    lv_obj_set_style_bg_color(s_scr, lv_color_hex(0x0D1B2A), 0);
    lv_obj_set_style_bg_opa(s_scr, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(s_scr, 0, 0);
    lv_obj_set_style_border_width(s_scr, 0, 0);
    lv_obj_clear_flag(s_scr, LV_OBJ_FLAG_SCROLLABLE);

    // 标题
    s_title = lv_label_create(s_scr);
    lv_obj_set_style_text_font(s_title, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(s_title, lv_color_hex(0xFFFFFF), 0);
    lv_label_set_text(s_title, "SET TIME");
    lv_obj_align(s_title, LV_ALIGN_TOP_MID, 0, 12);

    // 5 个字段卡片,两排布局:
    // 卡片高 80px:扣除 border4+pad7=22 后内容区 58px,
    // 14pt 标签(~18px) + 20pt 数字(~24px) 之间有 10px 间距,不重叠
    // 上排: YEAR 占一整张大卡居中 (宽216)
    // 下排: MON/DAY/HOUR/MIN 四张窄卡 (宽54, 间隙4)
    // ----上排 YEAR----
    s_cards[0] = ui_pixel_panel_create(s_scr, 12, 46, 216, 80, UI_DARK_PANEL);
    s_lbl_name[0] = lv_label_create(s_cards[0]);
    lv_obj_set_style_text_font(s_lbl_name[0], &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_name[0], lv_color_hex(0x88CCFF), 0);
    lv_label_set_text(s_lbl_name[0], FIELDS[0].label);
    lv_obj_align(s_lbl_name[0], LV_ALIGN_TOP_MID, 0, 2);

    s_lbl_val[0] = lv_label_create(s_cards[0]);
    lv_obj_set_style_text_font(s_lbl_val[0], &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(s_lbl_val[0], lv_color_hex(0xFFFFFF), 0);
    lv_obj_align(s_lbl_val[0], LV_ALIGN_BOTTOM_MID, 0, -4);

    // ----下排 MON/DAY/HOUR/MIN----
    int row2_y = 136;
    int card_w = 54;
    int gap = 4;
    int start_x = (SCREEN_W - (card_w * 4 + gap * 3)) / 2;
    for (int i = 1; i < FIELD_COUNT; i++) {
        int x = start_x + (i - 1) * (card_w + gap);
        s_cards[i] = ui_pixel_panel_create(s_scr, x, row2_y, card_w, 80, UI_DARK_PANEL);

        s_lbl_name[i] = lv_label_create(s_cards[i]);
        lv_obj_set_style_text_font(s_lbl_name[i], &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(s_lbl_name[i], lv_color_hex(0x88CCFF), 0);
        lv_label_set_text(s_lbl_name[i], FIELDS[i].label);
        lv_obj_align(s_lbl_name[i], LV_ALIGN_TOP_MID, 0, 2);

        s_lbl_val[i] = lv_label_create(s_cards[i]);
        lv_obj_set_style_text_font(s_lbl_val[i], &lv_font_montserrat_20, 0);
        lv_obj_set_style_text_color(s_lbl_val[i], lv_color_hex(0xFFFFFF), 0);
        lv_obj_align(s_lbl_val[i], LV_ALIGN_BOTTOM_MID, 0, -4);
    }

    // 操作提示 & 保存条
    lv_obj_t *hint1 = lv_label_create(s_scr);
    lv_label_set_text(hint1, "UP/DOWN: +/-1");
    lv_obj_set_style_text_font(hint1, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(hint1, lv_color_hex(0x88CCFF), 0);
    lv_obj_align(hint1, LV_ALIGN_TOP_MID, 0, 228);

    lv_obj_t *hint2 = lv_label_create(s_scr);
    lv_label_set_text(hint2, "OK: next  Long OK: back");
    lv_obj_set_style_text_font(hint2, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(hint2, lv_color_hex(0x88CCFF), 0);
    lv_obj_align(hint2, LV_ALIGN_TOP_MID, 0, 250);

    // 保存按钮卡片(在 MIN 位置按 OK 即保存)
    s_save_lbl = lv_label_create(s_scr);
    lv_label_set_text(s_save_lbl, " on MIN+OK: save ");
    lv_obj_set_style_text_font(s_save_lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_bg_color(s_save_lbl, lv_color_hex(UI_DARK_PANEL), 0);
    lv_obj_set_style_bg_opa(s_save_lbl, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(s_save_lbl, 4, 0);
    lv_obj_set_style_border_color(s_save_lbl, lv_color_hex(UI_DARK_BORDER), 0);
    lv_obj_set_style_border_width(s_save_lbl, 2, 0);
    lv_obj_align(s_save_lbl, LV_ALIGN_TOP_MID, 0, 274);

    for (int i = 0; i < FIELD_COUNT; i++) refresh_field(i);
    refresh_selection();

    lv_screen_load(s_scr);
    ESP_LOGI(TAG, "entered");
}

void demo_settime_exit(void)
{
    if (s_scr) { lv_obj_delete(s_scr); s_scr = NULL; }
    for (int i = 0; i < FIELD_COUNT; i++) {
        s_lbl_name[i] = NULL;
        s_lbl_val[i] = NULL;
        s_cards[i] = NULL;
    }
    s_save_lbl = NULL;
    s_title = NULL;
    ESP_LOGI(TAG, "exited");
}

void demo_settime_key(bsp_btn_t btn, bsp_btn_ev_t ev)
{
    if (ev != BSP_BTN_CLICK) return;

    if (btn == BSP_BTN_UP) {
        // 减1,循环
        const field_def_t *f = &FIELDS[s_sel];
        s_vals[s_sel]--;
        if (s_vals[s_sel] < f->min) s_vals[s_sel] = f->max;
        clamp_all();
        refresh_field(s_sel);
        // 如果切换了 YEAR 或 MONTH,DAY 可能变化也要刷
        if (s_sel == 0 || s_sel == 1) refresh_field(2);
        refresh_selection();
    } else if (btn == BSP_BTN_DOWN) {
        const field_def_t *f = &FIELDS[s_sel];
        s_vals[s_sel]++;
        if (s_vals[s_sel] > f->max) s_vals[s_sel] = f->min;
        clamp_all();
        refresh_field(s_sel);
        if (s_sel == 0 || s_sel == 1) refresh_field(2);
        refresh_selection();
    } else if (btn == BSP_BTN_OK) {
        // 右移字段。到最后一个字段(MIN)后,再按 OK 直接保存
        if (s_sel < FIELD_COUNT - 1) {
            s_sel++;
        } else {
            // 在 MIN 位按 OK → 写入时间 + 视觉反馈
            write_time_to_system();
        }
        refresh_selection();
    }
}
