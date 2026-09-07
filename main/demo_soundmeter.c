// main/demo_soundmeter.c —— 分贝检测仪(Sound Meter / dB Meter)。
//
// 功能:通过 bsp_audio 的麦克风采集 ES8311 输入,实时计算相对分贝值(0~90),
//       并以大数字 + 柱状仪表 + 峰值记录(最高/最低/平均)展示。
// 说明:本项目为"相对分贝"显示(以 I2S ADC 满幅做参考,20*log10(rms) 归一化),
//       并非绝对声压计(绝对 dB SPL 需精确标定)，v1 先落可用版本再校准。
//
// 操作:方向键无特殊作用;长按 OK 由 main 统一拦截返回首页。
//
// 渲染:180x240 RGB565 draw_buf 拉伸铺满 240x320,规避 C3 内存压力。
// 线程模型:
//   - soundmeter_task: 独立 FreeRTOS 任务(4KB 栈)阻塞读 PCM → 算 RMS/dB → 写统计。
//   - lv_timer: 只读统计并重绘画布 + 刷新标签(不碰音频,不阻塞)。
//   LVGL 不在采集任务里直接调用,避免时序紊乱。
#include "demo.h"

#include "bsp_audio.h"
#include "bsp_display.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "ui_pixel.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

// ── 逻辑画布(竖屏 3:4,拉伸到 240x320 不变形)──────────────
#define SM_PF_W 180
#define SM_PF_H 240

#define COLOR_BG    0x0A1424   // 画布背景(深蓝托盘)
#define COLOR_TITLE 0x10203A   // 顶部标题条
#define COLOR_TEXT  0xEAF3FF
#define COLOR_DIM   0x7F92AA
#define COLOR_DIGIT 0xF2FAFF   // 大数字
#define COLOR_TRACK 0x1E3048   // 柱状仪表轨道
#define COLOR_GREEN 0x39D469   // <60
#define COLOR_YELLO 0xFFCE2F   // 60~75
#define COLOR_RED   0xE0432F   // >75

#define C565(rgb) ((uint16_t)( (((uint32_t)(rgb) >> 16) & 0xF8) << 8 \
                            | (((uint32_t)(rgb) >>  8) & 0xFC) << 3 \
                            |  ((uint32_t)(rgb)        & 0xFF) >> 3 ))

#define DB_MAX 90   // 相对分贝上限(0~90)

// 采集块:2048 字节 = 1024 个 16bit 采样,16kHz 下约 64ms。
#define PCM_SAMPLES 1024
#define PCM_BYTES   (PCM_SAMPLES * 2)

// ── 共享统计(采集任务写,LVGL 定时器读)──────────────
typedef struct {
    int  cur;      // 当前分贝
    int  max;      // 历史最高(首次采样前 0)
    int  min;      // 历史最低(首次采样前 DB_MAX)
    int  avg;      // 运行平均分贝
    bool inited;   // 是否已收到第一帧
} sm_stat_t;

static sm_stat_t s_stat_g = { .cur = 0, .max = 0, .min = DB_MAX, .avg = 0, .inited = false };

static TaskHandle_t s_task;
static volatile bool s_running;

static lv_obj_t      *s_scr;
static lv_obj_t      *s_canvas;
static lv_obj_t      *s_title_lbl;
static lv_obj_t      *s_unit_lbl;    // "dB"
static lv_obj_t      *s_status_lbl;  // MAX / MIN / AVG
static lv_obj_t      *s_hint_lbl;
static lv_draw_buf_t *s_pf_buf;
static uint16_t      *s_fb;
static lv_image_dsc_t s_fb_img;
static lv_timer_t    *s_timer;

static const char *TAG = "soundmeter";

// ── 像素写入 ─────────────────────────────────────────────────────
static inline void px(int x, int y, uint16_t c) {
    if (!s_fb) return;
    if ((uint16_t)x >= SM_PF_W || (uint16_t)y >= SM_PF_H) return;
    s_fb[(uint32_t)y * SM_PF_W + x] = c;
}

static void fill_rect(int x, int y, int w, int h, uint16_t c) {
    if (!s_fb || w <= 0 || h <= 0) return;
    for (int j = 0; j < h; j++) {
        int yy = y + j;
        if (yy < 0 || yy >= SM_PF_H) continue;
        for (int i = 0; i < w; i++) {
            int xx = x + i;
            if (xx < 0 || xx >= SM_PF_W) continue;
            s_fb[(uint32_t)yy * SM_PF_W + xx] = c;
        }
    }
}

// ── 5x7 像素数字字体(大数字)───────────────────────────────────
static const uint8_t DIGIT[10][7] = {
    { 0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E }, // 0
    { 0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E }, // 1
    { 0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F }, // 2
    { 0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E }, // 3
    { 0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02 }, // 4
    { 0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E }, // 5
    { 0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E }, // 6
    { 0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08 }, // 7
    { 0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E }, // 8
    { 0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C }, // 9
};

// 在 (x,y) 画两位数(补零),
static void draw_big_num(int x, int y, int v, int scale) {
    if (v < 0) v = 0;
    if (v > 99) v = 99;
    char s[8]; snprintf(s, sizeof(s), "%02d", v);
    int cw = 5 * scale, gap = scale;
    uint16_t col = C565(COLOR_DIGIT);
    for (int k = 0; k < 2; k++) {
        int dg = s[k] - '0';
        for (int r = 0; r < 7; r++) {
            uint8_t row = DIGIT[dg][r];
            if (row == 0) continue;
            for (int b = 0; b < 5; b++)
                if (row & (1u << (4 - b)))
                    fill_rect(x + (cw + gap) * k + b * scale, y + r * scale, scale, scale, col);
        }
    }
}

// ── 5x7 像素字母字体(小号单位用)──────────────────────────────
static const uint8_t LET_D[7] = { 0x00, 0x06, 0x01, 0x07, 0x09, 0x09, 0x07 }; // 小写 d
static const uint8_t LET_B[7] = { 0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E }; // 大写 B

// 在 (x,y) 按 scale 画一个 5x7 字母
static void draw_letter(int x, int y, const uint8_t *glyph, int scale, uint16_t col) {
    for (int r = 0; r < 7; r++) {
        uint8_t row = glyph[r];
        if (row == 0) continue;
        for (int b = 0; b < 5; b++)
            if (row & (1u << (4 - b)))
                fill_rect(x + b * scale, y + r * scale, scale, scale, col);
    }
}

// 绘制小号单位 "dB"
static void draw_unit(int x, int y, int scale) {
    uint16_t col = C565(COLOR_DIM);
    draw_letter(x, y, LET_D, scale, col);
    draw_letter(x + 5 * scale + scale, y, LET_B, scale, col);
}

// ── 渲染 ─────────────────────────────────────────────────────────
static void render(void) {
    if (!s_fb) return;
    int db = s_stat_g.cur;
    if (db < 0) db = 0;
    if (db > DB_MAX) db = DB_MAX;

    for (uint32_t i = 0; i < (uint32_t)SM_PF_W * SM_PF_H; i++) s_fb[i] = C565(COLOR_BG);
    fill_rect(0, 0, SM_PF_W, 34, C565(COLOR_TITLE));

    // 大数字 + 小号单位 "dB":整体居中,单位与数字底部对齐
    int nscale = 6, uscale = 2;
    int num_w  = 5 * nscale * 2 + nscale;   // 66
    int unit_w = 5 * uscale * 2 + uscale;   // 22
    int gap    = uscale * 3;                // 6
    int x0 = (SM_PF_W - (num_w + gap + unit_w)) / 2;
    draw_big_num(x0, 48, db, nscale);
    draw_unit(x0 + num_w + gap, 48 + (7 * nscale) - (7 * uscale), uscale);

    // 柱状仪表(x 12..167,宽 155)
    int bx = 12, by = 130, bw = SM_PF_W - 2 * bx, bh = 20;
    fill_rect(bx, by, bw, bh, C565(COLOR_TRACK));
    int frac = (int)((long)db * bw / DB_MAX);
    if (frac > 0) {
        uint32_t col = (db < 60) ? COLOR_GREEN : ((db < 75) ? COLOR_YELLO : COLOR_RED);
        fill_rect(bx, by, frac, bh, C565(col));
    }
    // 分段刻度线(每 15dB)
    for (int m = 0, i = 0; m <= DB_MAX; m += 15, i++) {
        int mx = bx + (int)((long)m * bw / DB_MAX);
        fill_rect(mx, by - 2, 1, bh + 4, C565(COLOR_DIM));
    }
}

// ── 麦克风采集任务 ─────────────────────────────────────────────
static void soundmeter_task(void *arg) {
    (void)arg;
    int16_t pcm[PCM_SAMPLES];

    if (bsp_audio_set_format(16000, 16, 1) != ESP_OK) {
        ESP_LOGW(TAG, "audio set_format 失败,无法采集");
        s_running = false;
        vTaskDelete(NULL);
        return;
    }

    while (s_running) {
        if (bsp_audio_read(pcm, PCM_BYTES) != ESP_OK) {
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }
        // RMS(均方根)
        uint64_t acc = 0;
        for (int i = 0; i < PCM_SAMPLES; i++) {
            int32_t s = pcm[i];
            acc += (uint64_t)(s * s);
        }
        float rms = sqrtf((float)acc / (float)PCM_SAMPLES);
        // 相对分贝:20*log10(rms),rms 满幅附近接近 90。0/负值 → 0。
        int db = (int)(20.0f * log10f(rms + 1.0f));
        if (db < 0) db = 0;
        if (db > DB_MAX) db = DB_MAX;

        if (!s_stat_g.inited) {
            s_stat_g.inited = true;
            s_stat_g.max = s_stat_g.min = db;
            s_stat_g.avg = db;
        } else {
            if (db > s_stat_g.max) s_stat_g.max = db;
            if (db < s_stat_g.min) s_stat_g.min = db;
            // 轻量指数平均(alpha≈0.1),避免一帧突变抖动
            s_stat_g.avg = (int)((float)s_stat_g.avg * 0.9f + (float)db * 0.1f + 0.5f);
        }
        s_stat_g.cur = db;
    }
    vTaskDelete(NULL);
}

// ── LVGL 定时器:只读统计并刷新 ───────────────────────────────
static void timer_cb(lv_timer_t *timer) {
    (void)timer;
    render();
    lv_label_set_text_fmt(s_status_lbl, "MAX %2d   MIN %2d   AVG %2d",
                          s_stat_g.max, s_stat_g.inited ? s_stat_g.min : 0,
                          s_stat_g.avg);
    if (s_canvas) lv_obj_invalidate(s_canvas);
}

// ── demo 接口 ─────────────────────────────────────────────────────
void demo_soundmeter_enter(void) {
    s_running = true;
    s_stat_g.cur = 0; s_stat_g.max = 0; s_stat_g.min = DB_MAX; s_stat_g.avg = 0;
    s_stat_g.inited = false;

    if (bsp_audio_set_format(16000, 16, 1) != ESP_OK) {
        ESP_LOGW(TAG, "audio available?");
    }

    s_scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_scr, lv_color_hex(COLOR_BG), 0);
    lv_obj_set_style_bg_opa(s_scr, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_scr, 0, 0);
    lv_obj_set_style_pad_all(s_scr, 0, 0);
    lv_obj_clear_flag(s_scr, LV_OBJ_FLAG_SCROLLABLE);

    // 标题
    s_title_lbl = lv_label_create(s_scr);
    lv_obj_set_style_text_font(s_title_lbl, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(s_title_lbl, lv_color_hex(COLOR_TEXT), 0);
    lv_obj_set_style_text_align(s_title_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(s_title_lbl, 240);
    lv_label_set_text(s_title_lbl, "SOUND METER");
    lv_obj_align(s_title_lbl, LV_ALIGN_TOP_MID, 0, 6);

    // 单位 "dB"
    s_unit_lbl = lv_label_create(s_scr);
    lv_obj_set_style_text_font(s_unit_lbl, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_unit_lbl, lv_color_hex(COLOR_DIM), 0);
    lv_label_set_text(s_unit_lbl, "REL  dB");
    lv_obj_align(s_unit_lbl, LV_ALIGN_TOP_MID, 0, 36);

    // 画布
    s_fb = NULL;
    s_pf_buf = lv_draw_buf_create(SM_PF_W, SM_PF_H, LV_COLOR_FORMAT_RGB565, 0);
    if (!s_pf_buf) ESP_LOGE(TAG, "画布缓冲分配失败(%dx%d)", SM_PF_W, SM_PF_H);
    else s_fb = (uint16_t *)s_pf_buf->data;

    s_canvas = lv_image_create(s_scr);
    lv_obj_set_size(s_canvas, 240, 320);
    lv_obj_set_pos(s_canvas, 0, 0);
    lv_image_set_inner_align(s_canvas, LV_IMAGE_ALIGN_STRETCH);
    lv_image_set_antialias(s_canvas, false);
    if (s_fb) {
        memset(&s_fb_img, 0, sizeof(s_fb_img));
        s_fb_img.header.magic = LV_IMAGE_HEADER_MAGIC;
        s_fb_img.header.cf = LV_COLOR_FORMAT_RGB565;
        s_fb_img.header.flags = 0;
        s_fb_img.header.w = SM_PF_W;
        s_fb_img.header.h = SM_PF_H;
        s_fb_img.header.stride = SM_PF_W * 2;
        s_fb_img.data_size = (uint32_t)SM_PF_W * SM_PF_H * 2;
        s_fb_img.data = (const uint8_t *)s_fb;
        lv_image_set_src(s_canvas, &s_fb_img);
    }

    // 峰值状态栏
    s_status_lbl = lv_label_create(s_scr);
    lv_obj_set_style_text_font(s_status_lbl, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_status_lbl, lv_color_hex(COLOR_TEXT), 0);
    lv_obj_set_style_text_align(s_status_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(s_status_lbl, 240);
    lv_label_set_text(s_status_lbl, "MAX ---  MIN ---  AVG ---");
    lv_obj_align(s_status_lbl, LV_ALIGN_TOP_MID, 0, 236);

    // 提示
    s_hint_lbl = lv_label_create(s_scr);
    lv_obj_set_style_text_font(s_hint_lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_hint_lbl, lv_color_hex(COLOR_DIM), 0);
    lv_obj_set_style_text_align(s_hint_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(s_hint_lbl, 240);
    lv_label_set_text(s_hint_lbl, "HOLD OK TO EXIT");
    lv_obj_align(s_hint_lbl, LV_ALIGN_BOTTOM_MID, 0, -4);

    render();

    s_timer = lv_timer_create(timer_cb, 66, NULL);
    lv_screen_load(s_scr);

    // 启动采集任务(4KB 栈,不阻塞 LVGL)
    s_task = NULL;
    BaseType_t r = xTaskCreate(soundmeter_task, "soundmeter", 4096, NULL, 5, &s_task);
    if (r != pdPASS) { ESP_LOGE(TAG, "采集任务创建失败"); s_running = false; }
}

void demo_soundmeter_exit(void) {
    // 先让采集任务自行退出循环(避免强删一个阻塞在 I2S 读的任务)
    s_running = false;
    if (s_task) {
        // read 阻塞约 64ms,留足时间让其返回并自删
        vTaskDelay(pdMS_TO_TICKS(300));
        s_task = NULL;
    }
    if (s_timer) { lv_timer_delete(s_timer); s_timer = NULL; }
    if (s_scr) { lv_obj_delete(s_scr); s_scr = NULL; }
    if (s_pf_buf) { lv_draw_buf_destroy(s_pf_buf); s_pf_buf = NULL; }
    s_fb = NULL;
    s_canvas = s_title_lbl = s_unit_lbl = s_status_lbl = s_hint_lbl = NULL;
}

void demo_soundmeter_key(bsp_btn_t btn, bsp_btn_ev_t ev) {
    // 分贝仪无需方向键操作;长按 OK 已由 main 统一拦截返回首页。
    (void)btn;
    (void)ev;
}