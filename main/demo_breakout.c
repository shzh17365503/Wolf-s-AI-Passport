// main/demo_breakout.c —— 反弹球(打砖块)游戏页。
// 按键语义:
//   UP/DOWN  按住 = 反弹板上下移动(松开即停)
//   OK       短按 = 开始 / 暂停 / 继续;  长按 = 回首页(main.c 全局拦截,本页不处理)
// 复用打飞机架构:输入经队列转交 lv_timer,渲染在独立任务裸写 RGB565 framebuf,
// 经 lv_image 拉伸铺满整屏,音效用 rtttl_player。逻辑 180x240(约 86KB,规避 C3 大分配)。
#include "demo.h"

#include "bsp_audio.h"
#include "bsp_display.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "rtttl_player.h"
#include "breakout_model.h"

#define COLOR_BG      0x0A1020
#define COLOR_TEXT    0xEAF3FF
#define COLOR_DIM     0x7F92AA
#define COLOR_ACCENT  0x31D7F2

// RGB565 颜色。与 destructor 的 canvas 同格式,flush 可 memcpy,跳过逐像素转换。
#define C565(rgb) ((uint16_t)( (((uint32_t)(rgb) >> 16) & 0xF8) << 8 \
                            | (((uint32_t)(rgb) >>  8) & 0xFC) << 3 \
                            |  ((uint32_t)(rgb)        & 0xFF) >> 3 ))

// 方块颜色(macaron 马卡龙,按 hp_max 1..4):薄荷/淡紫/蜜桃/樱粉
#define BLOCK_C1 C565(0x8FE8C8)
#define BLOCK_C2 C565(0xC7B8EA)
#define BLOCK_C3 C565(0xFFC7A5)
#define BLOCK_C4 C565(0xFFA3B3)
static const uint16_t BLOCK_COL[5] = { C565(0xFFFFFF), BLOCK_C1, BLOCK_C2, BLOCK_C3, BLOCK_C4 };

#define COL_PADDLE      C565(0x31D7F2)
#define COL_PADDLE_GLOW C565(0x144B6E)
#define COL_BALL        C565(0xFFF6D8)
#define COL_BALL_POWER  C565(0xFFB23E)   // 10 倍攻击时球的颜色
#define COL_WALL        0    // 占位(实际用墙线色)

#define SFX_START      "start:d=16,o=5,b=168:c,e,g,c6,e6"
#define SFX_KEY        "key:d=32,o=7,b=320:c"
#define SFX_PAUSE      "pause:d=32,o=5,b=200:c"
#define SFX_LAUNCH     "launch:d=24,o=6,b=280:e5"
#define SFX_BOUNCE     "bounce:d=24,o=6,b=300:e5"
#define SFX_BLOCK_HIT  "bhit:d=24,o=5,b=240:g"
#define SFX_BLOCK_KILL "bkill:d=20,o=6,b=260:c,e"
#define SFX_POWERUP    "power:d=16,o=6,b=240:c,g,e,c6"
#define SFX_LOSE       "lose:d=24,o=4,b=200:c,a"
#define SFX_GAMEOVER   "over:d=8,o=5,b=100:g,f,e,d,c,p,g,f,e,d,4c"
#define SFX_LEVELUP    "lvl:d=16,o=6,b=220:c,e,g,c6,e6,g6"

typedef struct {
    bsp_btn_t btn;
    bsp_btn_ev_t ev;
} brk_input_t;

#define BRK_FB_BYTES ((uint32_t)BREAKOUT_PF_W * BREAKOUT_PF_H * 2)
static lv_draw_buf_t *s_pf_buf = NULL;
static uint16_t      *s_fb     = NULL;
static lv_image_dsc_t s_fb_img = {0};
static TaskHandle_t   s_render_task = NULL;
static volatile bool  s_render_requested = false;
static uint16_t       s_render_div = 0;

static brk_model_t s_model;
static lv_obj_t *s_scr;
static lv_obj_t *s_canvas;
static lv_obj_t *s_score_label;
static lv_obj_t *s_info_label;
static lv_obj_t *s_status_label;
static lv_timer_t *s_timer;
static QueueHandle_t s_input_queue;
static bool s_held[2];   // UP/DOWN
static uint32_t s_hi_score = 0;
static uint8_t s_volume = 70;
static bool s_nvs_inited = false;

static const char *TAG = "breakout";

static void ensure_nvs(void) {
    if (s_nvs_inited) return;
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        err = nvs_flash_init();
    }
    s_nvs_inited = (err == ESP_OK);
    if (!s_nvs_inited) ESP_LOGW(TAG, "nvs init %s, hi-score won't persist", esp_err_to_name(err));
}

static void load_settings(void) {
    ensure_nvs();
    if (!s_nvs_inited) return;
    nvs_handle_t h;
    if (nvs_open("breakout", NVS_READONLY, &h) == ESP_OK) {
        uint32_t v = 0;
        if (nvs_get_u32(h, "hi", &v) == ESP_OK) s_hi_score = v;
        uint8_t vol = 70;
        if (nvs_get_u8(h, "vol", &vol) == ESP_OK) s_volume = vol;
        nvs_close(h);
    }
}

static void save_settings(void) {
    if (!s_nvs_inited) return;
    nvs_handle_t h;
    if (nvs_open("breakout", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u32(h, "hi", s_hi_score);
        nvs_set_u8(h, "vol", s_volume);
        nvs_commit(h);
        nvs_close(h);
    }
}

static void apply_volume(void) { bsp_audio_set_volume(s_volume); }

static void play_evt(brk_event_t evt) {
    const char *song = NULL;
    switch (evt) {
        case BRK_EVT_LAUNCH:     song = SFX_LAUNCH;     break;
        case BRK_EVT_PADDLE:     song = SFX_BOUNCE;     break;
        case BRK_EVT_WALL:       song = SFX_BOUNCE;     break;
        case BRK_EVT_BLOCK_HIT:  song = SFX_BLOCK_HIT;  break;
        case BRK_EVT_BLOCK_KILL: song = SFX_BLOCK_KILL; break;
        case BRK_EVT_LEVEL_UP:   song = SFX_LEVELUP;    break;
        case BRK_EVT_LOSE_LIFE:  song = SFX_LOSE;       break;
        case BRK_EVT_GAME_OVER:  song = SFX_GAMEOVER;   break;
        case BRK_EVT_POWERUP:    song = SFX_POWERUP;    break;
        default: break;
    }
    if (song && rtttl_player_play(song) != ESP_OK) ESP_LOGW(TAG, "sound busy evt=%d", evt);
}

static lv_obj_t *label_create(lv_obj_t *parent, const lv_font_t *font,
                              uint32_t color, int x, int y) {
    lv_obj_t *label = lv_label_create(parent);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
    lv_obj_set_pos(label, x, y);
    return label;
}

// 像素写入全走裸 framebuf(纯内存写,可在独立渲染任务执行,不占 LVGL 锁)。
static inline void px(int x, int y, uint16_t c) {
    if (!s_fb) return;
    if ((uint16_t)x >= BREAKOUT_PF_W || (uint16_t)y >= BREAKOUT_PF_H) return;
    s_fb[(uint32_t)y * BREAKOUT_PF_W + x] = c;
}

static void fill_rect(int x, int y, int w, int h, uint16_t c) {
    if (!s_fb) return;
    for (int j = 0; j < h; j++) {
        int yy = y + j;
        if (yy < 0 || yy >= BREAKOUT_PF_H) continue;
        for (int i = 0; i < w; i++) {
            int xx = x + i;
            if (xx < 0 || xx >= BREAKOUT_PF_W) continue;
            s_fb[(uint32_t)yy * BREAKOUT_PF_W + xx] = c;
        }
    }
}

// 反弹板:柔和光晕 + 亮青主干部。
static void draw_paddle(void) {
    int py = s_model.paddle_y, pl = s_model.paddle_len;
    fill_rect(BREAKOUT_PADDLE_X - 2, py - 2, BREAKOUT_PADDLE_W + 4, pl + 4, COL_PADDLE_GLOW);
    fill_rect(BREAKOUT_PADDLE_X,     py,     BREAKOUT_PADDLE_W,     pl,     COL_PADDLE);
    // 板心亮条
    fill_rect(BREAKOUT_PADDLE_X + 2, py + 2, BREAKOUT_PADDLE_W - 4, pl - 4, C565(0xB8F4FF));
}

// 球:6x6 圆角亮块,带高光核心。
static void draw_ball(const brk_ball_t *b) {
    uint16_t c = (s_model.power_ticks > 0) ? COL_BALL_POWER : COL_BALL;
    px(b->x + 3, b->y,     c);
    px(b->x + 2, b->y + 1, c); px(b->x + 3, b->y + 1, c); px(b->x + 4, b->y + 1, c);
    px(b->x + 1, b->y + 2, c); px(b->x + 2, b->y + 2, c); px(b->x + 3, b->y + 2, c); px(b->x + 4, b->y + 2, c);
    px(b->x + 1, b->y + 3, c); px(b->x + 2, b->y + 3, C565(0xFFFFFF)); px(b->x + 3, b->y + 3, C565(0xFFFFFF)); px(b->x + 4, b->y + 3, c);
    px(b->x + 2, b->y + 4, c); px(b->x + 3, b->y + 4, c); px(b->x + 4, b->y + 4, c);
    px(b->x + 3, b->y + 5, c);
}

// 方块:按 hp_max 上色;受击过后(hp<hp_max)略微加深内里。
static void draw_block(const brk_block_t *b) {
    uint16_t c = BLOCK_COL[b->hp_max & 0x0F];
    if (c == 0) c = BLOCK_C1;
    fill_rect(b->x, b->y, b->w, b->h, c);
    // 顶部高光、底部阴影,增强立体感
    fill_rect(b->x, b->y, b->w, 2, C565(0xFFFFFF));
    fill_rect(b->x, b->y + b->h - 2, b->w, 2, C565(0x44506B));
    // 受击标记:剩余 hp 的白色小点(右上角)
    if (b->hp < b->hp_max) {
        for (int i = 0; i < (int)(b->hp_max - b->hp); i++)
            px(b->x + b->w - 4 - i * 3, b->y + 4, C565(0xFFFFFF));
    }
}

// 道具:菱形,按类型配色。
static void draw_power(const brk_power_t *p) {
    uint16_t c;
    switch (p->type) {
        case PT_MULTI: c = C565(0x9F7BE1); break;  // 淡紫 - 分裂
        case PT_POWER: c = C565(0xFFB23E); break;  // 橙 - 10 倍攻击
        case PT_WIDE:  c = C565(0x46E46F); break;  // 绿 - 变宽
        default:       c = C565(0xFF4A57); break;  // 红 - 变窄(负面)
    }
    int cx = p->x + BREAKOUT_POWER_W / 2;
    int cy = p->y + BREAKOUT_POWER_H / 2;
    px(cx,     p->y,     c);
    px(cx - 1, p->y + 1, c); px(cx, p->y + 1, c); px(cx + 1, p->y + 1, c);
    px(cx - 2, p->y + 2, c); px(cx - 1, p->y + 2, c); px(cx, p->y + 2, c); px(cx + 1, p->y + 2, c); px(cx + 2, p->y + 2, c);
    px(cx - 2, p->y + 3, c); px(cx - 1, p->y + 3, c); px(cx, p->y + 3, c); px(cx + 1, p->y + 3, c); px(cx + 2, p->y + 3, c);
    px(cx - 1, p->y + 4, c); px(cx, p->y + 4, c); px(cx + 1, p->y + 4, c);
    px(cx,     p->y + 5, c);
}

static void render_frame(void) {
    if (!s_fb) return;
    for (uint32_t i = 0; i < (uint32_t)BREAKOUT_PF_W * BREAKOUT_PF_H; i++) s_fb[i] = C565(COLOR_BG);

    // 背景网格(轻点缀,增强科技感)
    for (int gy = 8; gy < BREAKOUT_PF_H; gy += 24)
        fill_rect(0, gy, BREAKOUT_PF_W, 1, C565(0x141F36));

    for (int i = 0; i < BREAKOUT_MAX_BLOCKS; i++)
        if (s_model.blocks[i].active) draw_block(&s_model.blocks[i]);
    for (int i = 0; i < BREAKOUT_MAX_POWERS; i++)
        if (s_model.powers[i].active) draw_power(&s_model.powers[i]);
    draw_paddle();
    for (int i = 0; i < BREAKOUT_MAX_BALLS; i++)
        if (s_model.balls[i].active) draw_ball(&s_model.balls[i]);
}

static void render_task(void *arg) {
    (void)arg;
    for (;;) {
        if (s_render_requested) {
            s_render_requested = false;
            render_frame();
            if (s_canvas && bsp_lvgl_lock(50)) {
                lv_obj_invalidate(s_canvas);
                bsp_lvgl_unlock();
            }
        }
        vTaskDelay(pdMS_TO_TICKS(16));
    }
}

static void update_hud(void) {
    if (s_score_label)
        lv_label_set_text_fmt(s_score_label, "BRK %06lu", (unsigned long)s_model.score);
    if (s_info_label) {
        const char *pfx = (s_model.power_ticks > 0) ? "X10 " : "";
        lv_label_set_text_fmt(s_info_label, "%sLV%u x%u HI%06lu", pfx,
                              (unsigned)s_model.level, (unsigned)s_model.lives,
                              (unsigned long)s_hi_score);
    }
}

static void refresh_status(void) {
    if (!s_status_label) return;
    if (s_model.state == BRK_READY) {
        lv_label_set_text(s_status_label, "BREAKOUT\nREADY\nOK START\nUP/DN MOVE");
        lv_obj_remove_flag(s_status_label, LV_OBJ_FLAG_HIDDEN);
    } else if (s_model.state == BRK_PAUSED) {
        lv_label_set_text(s_status_label, "PAUSED\nOK RESUME");
        lv_obj_remove_flag(s_status_label, LV_OBJ_FLAG_HIDDEN);
    } else if (s_model.state == BRK_GAME_OVER) {
        lv_label_set_text(s_status_label, "GAME OVER\nOK RESTART");
        lv_obj_remove_flag(s_status_label, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_status_label, LV_OBJ_FLAG_HIDDEN);
    }
}

static void handle_key(bsp_btn_t btn, bsp_btn_ev_t ev) {
    if (s_model.state == BRK_READY) {
        if (btn == BSP_BTN_OK && ev == BSP_BTN_CLICK) {
            save_settings();
            s_model.state = BRK_PLAYING;
            refresh_status();
            rtttl_player_play(SFX_START);
        }
        return;
    }
    if (s_model.state == BRK_GAME_OVER) {
        if (btn == BSP_BTN_OK && ev == BSP_BTN_CLICK) {
            breakout_model_reset(&s_model);
            s_model.state = BRK_READY;
            refresh_status();
            update_hud();
            rtttl_player_play(SFX_START);
        }
        return;
    }
    if (ev == BSP_BTN_PRESS) {
        if (btn == BSP_BTN_UP)      { s_held[BSP_BTN_UP] = true;  breakout_model_set_move(&s_model, -1); }
        else if (btn == BSP_BTN_DOWN){ s_held[BSP_BTN_DOWN] = true; breakout_model_set_move(&s_model, +1); }
    } else if (ev == BSP_BTN_RELEASE) {
        if (btn == BSP_BTN_UP)      { s_held[BSP_BTN_UP] = false;
                                      breakout_model_set_move(&s_model, s_held[BSP_BTN_DOWN] ? +1 : 0); }
        else if (btn == BSP_BTN_DOWN){ s_held[BSP_BTN_DOWN] = false;
                                      breakout_model_set_move(&s_model, s_held[BSP_BTN_UP] ? -1 : 0); }
    } else if (ev == BSP_BTN_CLICK) {
        if (btn == BSP_BTN_OK) {
            if (breakout_model_toggle_pause(&s_model)) { rtttl_player_play(SFX_PAUSE); refresh_status(); }
        }
    }
}

static void timer_cb(lv_timer_t *timer) {
    (void)timer;
    brk_input_t input;
    while (s_input_queue && xQueueReceive(s_input_queue, &input, 0) == pdTRUE)
        handle_key(input.btn, input.ev);

    brk_event_t evt = breakout_model_step(&s_model);
    if (evt != BRK_EVT_NONE) {
        if (evt == BRK_EVT_GAME_OVER) {
            if (s_model.score > s_hi_score) { s_hi_score = s_model.score; save_settings(); }
            refresh_status(); update_hud();
        } else if (evt == BRK_EVT_LOSE_LIFE || evt == BRK_EVT_LEVEL_UP ||
                   evt == BRK_EVT_POWERUP || evt == BRK_EVT_BLOCK_KILL) {
            update_hud();
            play_evt(evt);
        } else {
            play_evt(evt);
        }
    }

    if (++s_render_div >= 2) { s_render_div = 0; s_render_requested = true; }
}

void demo_breakout_enter(void) {
    s_input_queue = xQueueCreate(8, sizeof(brk_input_t));
    if (!s_input_queue) ESP_LOGE(TAG, "input queue allocation failed");
    breakout_model_init(&s_model, (uint32_t)esp_timer_get_time());
    s_model.state = BRK_READY;
    load_settings();
    apply_volume();
    for (int i = 0; i < 2; i++) s_held[i] = false;
    s_render_div = 0;

    if (bsp_audio_set_format(16000, 16, 1) == ESP_OK && rtttl_player_start() == ESP_OK) {
        // 音频就绪
    } else {
        ESP_LOGW(TAG, "audio unavailable, game runs silent");
    }

    s_scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_scr, lv_color_hex(COLOR_BG), 0);
    lv_obj_set_style_bg_opa(s_scr, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_scr, 0, 0);
    lv_obj_set_style_pad_all(s_scr, 0, 0);
    lv_obj_clear_flag(s_scr, LV_OBJ_FLAG_SCROLLABLE);

    s_fb = NULL;
    s_pf_buf = lv_draw_buf_create(BREAKOUT_PF_W, BREAKOUT_PF_H, LV_COLOR_FORMAT_RGB565, 0);
    if (!s_pf_buf) ESP_LOGE(TAG, "画布缓冲分配失败(%dx%d = %uB)", BREAKOUT_PF_W, BREAKOUT_PF_H, (unsigned)BRK_FB_BYTES);
    else s_fb = (uint16_t *)s_pf_buf->data;

    s_canvas = lv_image_create(s_scr);
    lv_obj_set_size(s_canvas, 240, 320);
    lv_obj_set_pos(s_canvas, 0, 0);
    lv_image_set_inner_align(s_canvas, LV_IMAGE_ALIGN_STRETCH);
    lv_image_set_antialias(s_canvas, false);
    if (s_fb) {
        s_fb_img.header.magic  = LV_IMAGE_HEADER_MAGIC;
        s_fb_img.header.cf     = LV_COLOR_FORMAT_RGB565;
        s_fb_img.header.flags  = 0;
        s_fb_img.header.w      = BREAKOUT_PF_W;
        s_fb_img.header.h      = BREAKOUT_PF_H;
        s_fb_img.header.stride = BREAKOUT_PF_W * 2;
        s_fb_img.data_size     = BRK_FB_BYTES;
        s_fb_img.data          = (const uint8_t *)s_fb;
        lv_image_set_src(s_canvas, &s_fb_img);
    }

    s_score_label = label_create(s_scr, &lv_font_montserrat_14, COLOR_TEXT, 2, 2);
    s_info_label = label_create(s_scr, &lv_font_montserrat_14, COLOR_TEXT, 78, 2);
    lv_obj_set_style_text_align(s_info_label, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_width(s_info_label, 160);
    lv_obj_set_style_text_color(s_info_label, lv_color_hex(COLOR_DIM), 0);

    s_status_label = lv_label_create(s_scr);
    lv_obj_set_size(s_status_label, 180, 90);
    lv_obj_align(s_status_label, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_style_text_align(s_status_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(s_status_label, lv_color_hex(COLOR_TEXT), 0);
    lv_obj_set_style_bg_color(s_status_label, lv_color_hex(0x0B111C), 0);
    lv_obj_set_style_bg_opa(s_status_label, LV_OPA_90, 0);
    lv_obj_set_style_border_color(s_status_label, lv_color_hex(COLOR_ACCENT), 0);
    lv_obj_set_style_border_width(s_status_label, 2, 0);
    lv_obj_set_style_pad_top(s_status_label, 10, 0);
    // “横屏”覆盖层:与横向逻辑呼应,逆时针旋转 90°,横屏观看时文字正立。
    // 绕对象中心(180x90 中心 = (90,45))旋转,保持居中;±900 可交换方向。
    lv_obj_set_style_transform_pivot_x(s_status_label, 90, 0);
    lv_obj_set_style_transform_pivot_y(s_status_label, 45, 0);
    lv_obj_set_style_transform_rotation(s_status_label, -900, 0);

    update_hud();
    refresh_status();
    s_timer = lv_timer_create(timer_cb, 20, NULL);
    lv_screen_load(s_scr);

    s_render_requested = true;
    if (xTaskCreate(render_task, "brk_rnd", 4096, NULL, 5, &s_render_task) != pdPASS) {
        ESP_LOGE(TAG, "创建渲染任务失败,游戏将停止刷新");
        s_render_task = NULL;
    }
}

void demo_breakout_exit(void) {
    rtttl_player_stop();
    s_render_requested = false;
    if (s_render_task) { vTaskDelete(s_render_task); s_render_task = NULL; }
    if (s_timer) { lv_timer_delete(s_timer); s_timer = NULL; }
    if (s_scr) { lv_obj_delete(s_scr); s_scr = NULL; }
    if (s_input_queue) { vQueueDelete(s_input_queue); s_input_queue = NULL; }
    if (s_pf_buf) { lv_draw_buf_destroy(s_pf_buf); s_pf_buf = NULL; }
    s_fb = NULL;
    s_canvas = s_score_label = s_info_label = s_status_label = NULL;
}

void demo_breakout_key(bsp_btn_t btn, bsp_btn_ev_t ev) {
    if (!s_input_queue) return;
    brk_input_t input = { .btn = btn, .ev = ev };
    if (xQueueSend(s_input_queue, &input, 0) != pdTRUE)
        ESP_LOGW(TAG, "input queue full: btn=%d ev=%d", btn, ev);
}