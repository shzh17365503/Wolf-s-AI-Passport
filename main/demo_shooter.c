// main/demo_shooter.c —— 打飞机游戏页(三键控制)。
// 按键语义:
//   UP/DOWN  持续按 = 左/右移动(按下即走,松开即停)
//   OK       短按 = 暂停/继续;  长按 = 回首页(由 main.c 全局拦截,本页不处理)
// 复用 tetris 的模式:输入经队列转交 lv_timer,渲染用 I4 索引 canvas,音效用 rtttl_player。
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
#include "shooter_model.h"

#define COLOR_BG       0x070A11
#define COLOR_PANEL    0x101724
#define COLOR_BORDER   0x2A3850
#define COLOR_TEXT     0xEAF3FF
#define COLOR_DIM      0x7F92AA
#define COLOR_ACCENT   0x31D7F2

// I4 调色板索引
#define PAL_BG          0
#define PAL_PBODY       1
#define PAL_PCOCKPIT    2
#define PAL_PENGINE     3
#define PAL_PBULLET     4
#define PAL_ENEMY1      5
#define PAL_ENEMY2      6
#define PAL_ENEMY3      7
#define PAL_EBULLET     8
#define PAL_STAR_DIM    9
#define PAL_STAR_BRIGHT 10
#define PAL_EXPLODE     11

// RGB565 颜色。同格式 canvas:flush 退化为 memcpy,跳过 I4→ARGB8888 逐像素转换。
// 用宏(编译期常量)以便初始化静态数组。
#define C565(rgb) ((uint16_t)( (((uint32_t)(rgb) >> 16) & 0xF8) << 8 \
                            | (((uint32_t)(rgb) >>  8) & 0xFC) << 3 \
                            |  ((uint32_t)(rgb)        & 0xFF) >> 3 ))
static const uint16_t PAL565[16] = {
    C565(COLOR_BG),  C565(0x31D7F2), C565(0xFFE964), C565(0xFF8A24),
    C565(0xFFE964),  C565(0xFF4A57), C565(0x46E46F), C565(0xB56BFF),
    C565(0xFF8A24),  C565(0x2A3850), C565(0x7F92AA), C565(0xFFF8D8),
    C565(COLOR_BG),  C565(COLOR_BG), C565(COLOR_BG), C565(COLOR_BG),
};

// 屏幕布局:竖屏,不做显示旋转。游戏逻辑为“变相横屏”——
// 敌人从左往右飞、玩家守右墙、玩家子弹右→左、贴图旋转 90°。
// 关键:不用全屏大画布(240x320 RGB565 = 150KB,C3 分配 150KB 连续堆会失败/黑屏)。
// 改为 180x240 小 framebuf(约 86KB),渲染后经 lv_image 1.5 倍拉伸铺满整屏(240x320),
// 物理窗口恒在 240x320 范围内,较旧的 120x160(2 倍拉伸)视野更开阔、敌我距离更长。
// 渲染在独立渲染任务裸写 framebuf,只在画完后短锁 invalidate,避免逐帧重绘霸占 LVGL 锁。

static const char *TAG = "shooter";
static const char *SFX_START     = "start:d=16,o=5,b=168:c,e,g,c6,e6";
static const char *SFX_KEY       = "key:d=32,o=7,b=320:c";
static const char *SFX_PAUSE     = "pause:d=32,o=5,b=200:c";
static const char *SFX_FIRE      = "fire:d=32,o=7,b=400:c";
static const char *SFX_HIT       = "hit:d=32,o=6,b=240:c,p";
static const char *SFX_KILL      = "kill:d=16,o=6,b=280:c,e,g,c6";
static const char *SFX_PLAYER    = "phit:d=8,o=4,b=200:g,c,p,a";
static const char *SFX_GAME_OVER = "over:d=8,o=5,b=100:g,f,e,d,c,p,g,f,e,d,4c";
static const char *SFX_LEVEL_UP  = "lvl:d=16,o=6,b=200:c,e,g,c6,e6,g6";
static const char *SFX_PICKUP     = "pick:d=16,o=6,b=240:c,g,e,c6";
static const char *SFX_BOSS_KILL  = "bkill:d=8,o=5,b=160:c,e,g,c6,e6,g6,c7";

// 玩家像素 sprite(原始 11x9,绘制时逆时针旋转 90°)。'.' = 透明,数字 = 调色板索引。
static const char *const PLAYER_SPRITE[9] = {
    ".....2.....",
    "....121....",
    "...11211...",
    "..1111111..",
    ".111313111.",
    ".1.13131.1.",
    "....131....",
    "....3.3....",
    "....3.3....",
};

typedef struct {
    bsp_btn_t btn;
    bsp_btn_ev_t ev;
} shooter_input_t;

// RGB565 framebuf(96x128 = 24KB)。canvas 的 draw_buf 用于展示,像素写入放到独立
// 渲染任务 s_render_task 里【裸写】这块地址(纯内存写,不需要 LVGL 锁);每帧画完才
// 短锁 invalidate,由 LVGL 异步刷屏。缓冲按需分配,退出时释放。
#define SHOOTER_FB_BYTES ((uint32_t)SHOOTER_PF_W * SHOOTER_PF_H * 2)
static lv_draw_buf_t *s_pf_buf = NULL;
static uint16_t      *s_fb     = NULL;   // = s_pf_buf->data,渲染任务裸写
static lv_image_dsc_t s_fb_img = {0};    // 把 s_fb 包成 image dsc,交给 lv_image 2x 拉伸铺满整屏
static TaskHandle_t   s_render_task = NULL;
static volatile bool  s_render_requested = false;
static uint16_t       s_render_div = 0;   // 逻辑 tick 计数,每 2 tick 申请一帧

static shooter_model_t s_model;
static lv_obj_t *s_scr;
static lv_obj_t *s_canvas;
static lv_obj_t *s_score_label;
static lv_obj_t *s_lives_label;
static lv_obj_t *s_status_label;
static lv_timer_t *s_timer;
static QueueHandle_t s_input_queue;
static bool s_held[3];            // UP/DOWN 当前是否按住(ADC 共用,同时只可能一个)
static uint64_t s_last_press_ms[3];
static bool s_press_seen[3];
static uint32_t s_hi_score = 0;   // NVS 持久化的历史最高分
static uint8_t s_volume = 70;     // 扬声器音量(0..100%),NVS 持久化
uint16_t game_speed = 100;        // 敌人一方速度倍率(50..300%,默认100),NVS 持久化;shooter_model.c extern 引用
// READY 界面调整项:OK 依次切换 VOL→SPEED→START(按下开始)
typedef enum { R_ADJ_VOL = 0, R_ADJ_SPEED, R_START } shooter_ready_mode_t;
static shooter_ready_mode_t s_ready_mode = R_ADJ_VOL;
static bool s_nvs_inited = false;

static uint64_t now_ms(void) {
    return (uint64_t)esp_timer_get_time() / 1000ULL;
}

// NVS 最高分持久化。nvs 分区由默认 singleapp 分区表提供。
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

static void load_hi_score(void) {
    ensure_nvs();
    if (!s_nvs_inited) return;
    nvs_handle_t h;
    if (nvs_open("shooter", NVS_READONLY, &h) == ESP_OK) {
        uint32_t v = 0;
        if (nvs_get_u32(h, "hi", &v) == ESP_OK) s_hi_score = v;
        uint8_t vol = 70;
        if (nvs_get_u8(h, "vol", &vol) == ESP_OK) s_volume = vol;
        uint16_t spd = 100;
        if (nvs_get_u16(h, "spd", &spd) == ESP_OK) game_speed = spd;
        if (game_speed < 50) game_speed = 50;
        if (game_speed > 300) game_speed = 300;
        nvs_close(h);
    }
}

static void save_hi_score(void) {
    if (!s_nvs_inited) return;
    nvs_handle_t h;
    if (nvs_open("shooter", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u32(h, "hi", s_hi_score);
        nvs_set_u8(h, "vol", s_volume);
        nvs_set_u16(h, "spd", game_speed);
        nvs_commit(h);
        nvs_close(h);
    }
}

static void apply_volume(void) {
    bsp_audio_set_volume(s_volume);
}

static void play_event_sound(shooter_event_t evt) {
    const char *song = NULL;
    switch (evt) {
        case SHOOTER_EVT_FIRED:      song = SFX_FIRE;      break;
        case SHOOTER_EVT_HIT:        song = SFX_HIT;       break;
        case SHOOTER_EVT_KILL:       song = SFX_KILL;      break;
        case SHOOTER_EVT_PLAYER_HIT: song = SFX_PLAYER;    break;
        case SHOOTER_EVT_GAME_OVER:  song = SFX_GAME_OVER; break;
        case SHOOTER_EVT_LEVEL_UP:   song = SFX_LEVEL_UP;  break;
        case SHOOTER_EVT_BOSS_KILL:  song = SFX_BOSS_KILL; break;
        case SHOOTER_EVT_PICKUP:     song = SFX_PICKUP;    break;
        default: break;
    }
    if (song && rtttl_player_play(song) != ESP_OK) {
        ESP_LOGW(TAG, "sound queue busy evt=%d", evt);
    }
}

static lv_obj_t *label_create(lv_obj_t *parent, const lv_font_t *font,
                              uint32_t color, int x, int y) {
    lv_obj_t *label = lv_label_create(parent);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
    lv_obj_set_pos(label, x, y);
    return label;
}

// 像素写入全部走【裸 framebuf】,不经过 lv_canvas API:纯内存写,可在独立渲染任务
// (不持有 LVGL 锁)里执行,避免全屏重绘霸占 LVGL 锁导致按键全失。canvas 参数仅保留
// 以匹配调用处,实际写到 s_fb 指向的 draw_buf。
static void canvas_px(lv_obj_t *canvas, int x, int y, uint16_t color) {
    (void)canvas;
    if (!s_fb) return;
    if (x < 0 || y < 0 || x >= SHOOTER_PF_W || y >= SHOOTER_PF_H) return;
    s_fb[(uint32_t)y * SHOOTER_PF_W + x] = color;
}

static void canvas_fill_rect(lv_obj_t *canvas, int x, int y, int w, int h, uint16_t color) {
    (void)canvas;
    if (!s_fb) return;
    for (int j = 0; j < h; j++) {
        int yy = y + j;
        if (yy < 0 || yy >= SHOOTER_PF_H) continue;
        for (int i = 0; i < w; i++) {
            int xx = x + i;
            if (xx < 0 || xx >= SHOOTER_PF_W) continue;
            s_fb[(uint32_t)yy * SHOOTER_PF_W + xx] = color;
        }
    }
}

static void draw_player(void) {
    // 无敌期间闪烁:每 4 tick 画/不画交替
    if (s_model.invuln && ((s_model.invuln >> 2) & 1)) return;
    // 原始 sprite 11(宽)×9(高),机头朝上;逆时针旋转 90° → 输出 9×11,机头朝左。
    // 输出像素 (rx,ry) 读原 sp[rx][11-1-ry]。
    for (int rx = 0; rx < SHOOTER_PLAYER_W; rx++) {       // 输出宽 9 = 原高
        for (int ry = 0; ry < SHOOTER_PLAYER_H; ry++) {   // 输出高 11 = 原宽
            char c = PLAYER_SPRITE[rx][11 - 1 - ry];
            if (c == '.') continue;
            canvas_px(s_canvas, s_model.player_x + rx, s_model.player_y + ry,
                      PAL565[c - '0']);
        }
    }
}

// 敌人像素 sprite(原始 11x8,3 种造型,绘制时逆时针旋转 90°,机头朝右)。
// '.' 透明,'1' 主色(随 type 变),'2' 高亮(白)。
static const char *const ENEMY_SPRITE[3][8] = {
    {   // type1:小兵,倒三角带翼(红)
        ".....1.....",
        "....1.1....",
        "...1.1.1...",
        "..1111111..",
        ".111112111.",
        "111.111.111",
        "1.1.....1.1",
        "...........",
    },
    {   // type2:中型,梯形带眼(绿)
        "...11111...",
        ".111111111.",
        "11111111111",
        "11211111211",
        "11111111111",
        ".111111111.",
        "..1111111..",
        "...........",
    },
    {   // type3:精英,蝶形带眼(紫)
        "1...111...1",
        "11.11111.11",
        "11111111111",
        "11211111211",
        "11111111111",
        ".111111111.",
        "..1111111..",
        "...11111...",
    },
};

static void draw_enemy(const shooter_enemy_t *e) {
    uint16_t main_col = PAL565[PAL_ENEMY1 + (e->type - 1)];
    uint16_t acc_col = PAL565[PAL_EXPLODE];
    const char *const *sp = ENEMY_SPRITE[e->type - 1];
    // 原始 11×8,逆时针旋转 90° → 输出 8×11,机头朝右。输出 (rx,ry) 读原 sp[rx][10-ry]。
    for (int rx = 0; rx < SHOOTER_ENEMY_W; rx++) {       // 输出宽 8 = 原高
        for (int ry = 0; ry < SHOOTER_ENEMY_H; ry++) {   // 输出高 11 = 原宽
            char c = sp[rx][11 - 1 - ry];
            if (c == '1')      canvas_px(s_canvas, e->x + rx, e->y + ry, main_col);
            else if (c == '2') canvas_px(s_canvas, e->x + rx, e->y + ry, acc_col);
        }
    }
}

// 爆炸:三阶段(白闪光→橙扩散→暗烟),半径随 age 增长,中心+八方向粒子。
static void draw_explosion(const shooter_exp_t *ex) {
    uint8_t a = ex->age;
    uint16_t c;
    if (a < 3)      c = PAL565[PAL_EXPLODE];    // 亮白
    else if (a < 7) c = PAL565[PAL_PENGINE];    // 橙
    else            c = PAL565[PAL_STAR_DIM];   // 暗灰残烟
    int r = a / 2 + 1;
    canvas_px(s_canvas, ex->x, ex->y, c);
    for (int d = 1; d <= r; d++) {
        canvas_px(s_canvas, ex->x + d, ex->y,     c);
        canvas_px(s_canvas, ex->x - d, ex->y,     c);
        canvas_px(s_canvas, ex->x,     ex->y + d, c);
        canvas_px(s_canvas, ex->x,     ex->y - d, c);
        if (d > 1) {
            canvas_px(s_canvas, ex->x + d, ex->y + d, c);
            canvas_px(s_canvas, ex->x - d, ex->y - d, c);
            canvas_px(s_canvas, ex->x + d, ex->y - d, c);
            canvas_px(s_canvas, ex->x - d, ex->y + d, c);
        }
    }
}

// 奖励掉落物:7x7,边框色按类型,中心色按类型区分。
static void draw_powerup(const shooter_powerup_t *p) {
    uint16_t col, center;
    switch (p->type) {
        case PU_SHOTGUN: col = PAL565[PAL_PENGINE];   center = PAL565[PAL_EXPLODE];  break; // 橙框白心
        case PU_BOUNCE:  col = PAL565[PAL_PBODY];     center = PAL565[PAL_EXPLODE];  break; // 青框白心
        case PU_TRIPLE:  col = PAL565[PAL_ENEMY3];    center = PAL565[PAL_EXPLODE];  break; // 紫框白心
        case PU_RAPID:   col = PAL565[PAL_PCOCKPIT];  center = PAL565[PAL_PENGINE];  break; // 黄框橙心
        case PU_LASER:   col = PAL565[PAL_EXPLODE];   center = PAL565[PAL_PBODY];    break; // 白框青心
        default:         col = PAL565[PAL_STAR_DIM];  center = PAL565[PAL_EXPLODE];  break;
    }
    canvas_fill_rect(s_canvas, p->x, p->y, 7, 7, col);
    canvas_fill_rect(s_canvas, p->x + 2, p->y + 2, 3, 3, center);
}

// 激光:从玩家(右墙)向左延伸的水平连续光束(青色辉光 + 白色核心)。
static void draw_laser(void) {
    int16_t ly = s_model.player_y + SHOOTER_PLAYER_H / 2;
    // 青色辉光(4px 高)
    canvas_fill_rect(s_canvas, 0, ly - 2, s_model.player_x, 4, PAL565[PAL_PBODY]);
    // 白色核心(2px 高,脉冲闪烁)
    uint16_t core = ((s_model.tick >> 1) & 1) ? PAL565[PAL_EXPLODE] : PAL565[PAL_STAR_BRIGHT];
    canvas_fill_rect(s_canvas, 0, ly - 1, s_model.player_x, 2, core);
}

// BOSS:程序化绘制(20x32,竖立于左墙,机头朝右),主体+翼+双眼+右向炮口。
static void draw_boss(const shooter_boss_t *bs) {
    uint16_t body = PAL565[PAL_ENEMY1];     // 红
    uint16_t eye  = PAL565[PAL_EXPLODE];    // 白
    uint16_t gun  = PAL565[PAL_PENGINE];    // 橙炮口
    int x = bs->x, y = bs->y;
    // 主体:纵向竖条,机头朝右(右侧炮口)
    canvas_fill_rect(s_canvas, x + 5, y + 6, 11, 20, body);  // 主体
    canvas_fill_rect(s_canvas, x,      y + 3,  5,  5, body); // 上翼
    canvas_fill_rect(s_canvas, x,      y + 24, 5,  5, body); // 下翼
    canvas_fill_rect(s_canvas, x + 16, y + 9,  3,  3, eye);  // 上眼
    canvas_fill_rect(s_canvas, x + 16, y + 20, 3,  3, eye);  // 下眼
    canvas_fill_rect(s_canvas, x + 17, y + 13, 3,  6, gun);  // 炮口(朝右)
}

static void render_frame(void) {
    if (!s_fb) return;
    // 背景直接裸写整块 framebuf(纯内存写)。全屏 150KB 的 memset 在独立渲染任务里做,
    // 不霸占 LVGL 锁。
    for (uint32_t i = 0; i < (uint32_t)SHOOTER_PF_W * SHOOTER_PF_H; i++) {
        s_fb[i] = C565(COLOR_BG);
    }

    for (int i = 0; i < SHOOTER_MAX_STARS; i++) {
        canvas_px(s_canvas, s_model.star_x[i], s_model.star_y[i],
                  PAL565[s_model.star_spd[i] > 1 ? PAL_STAR_BRIGHT : PAL_STAR_DIM]);
    }
    for (int i = 0; i < SHOOTER_MAX_ENEMIES; i++) {
        if (s_model.enemies[i].active) draw_enemy(&s_model.enemies[i]);
    }
    // BOSS 画在敌人之上、敌弹之下(BOSS 体积大,避免被敌弹遮挡)
    if (s_model.boss.active) draw_boss(&s_model.boss);
    for (int i = 0; i < SHOOTER_MAX_EBULLETS; i++) {
        if (!s_model.ebullets[i].active) continue;
        canvas_fill_rect(s_canvas, s_model.ebullets[i].x, s_model.ebullets[i].y,
                         SHOOTER_BULLET_W, SHOOTER_BULLET_H, PAL565[PAL_EBULLET]);
    }
    for (int i = 0; i < SHOOTER_MAX_BULLETS; i++) {
        if (!s_model.bullets[i].active) continue;
        canvas_fill_rect(s_canvas, s_model.bullets[i].x, s_model.bullets[i].y,
                         SHOOTER_BULLET_W, SHOOTER_BULLET_H, PAL565[PAL_PBULLET]);
    }
    // 奖励掉落物:画在子弹层之上,方便玩家识别拾取
    for (int i = 0; i < SHOOTER_MAX_POWERUPS; i++) {
        if (s_model.powerups[i].active) draw_powerup(&s_model.powerups[i]);
    }
    for (int i = 0; i < SHOOTER_MAX_EXPLOSIONS; i++) {
        if (s_model.explosions[i].active) draw_explosion(&s_model.explosions[i]);
    }
    // 激光光束(在玩家之下、其他实体之上)
    if (s_model.bullet_mode == BM_LASER && s_model.state == SHOOTER_PLAYING) {
        draw_laser();
    }
    if (s_model.state != SHOOTER_GAME_OVER) draw_player();
    // 注意:不在这里 invalidate。每帧画完后由独立渲染任务短锁 invalidate,
    // 把这块 draw_buf 交给 LVGL 异步刷屏,避免全屏重绘占着 LVGL 锁。
}

// 独立渲染任务:全屏 framebuf 的裸写在这里做(纯内存写,不持 LVGL 锁),
// 只在画完后短锁 invalidate 让 LVGL 刷屏。这样 LVGL 任务每 tick 只做
// 输入+逻辑(微秒级),按键响应保持灵敏;全屏 150KB 的重绘/刷屏压力移到
// 这个任务和 LVGL 的 DMA 刷屏上。
static void render_task(void *arg) {
    (void)arg;
    for (;;) {
        if (s_render_requested) {
            s_render_requested = false;
            render_frame();                       // 裸写 framebuf,无需 LVGL 锁
            if (s_canvas && bsp_lvgl_lock(50)) {  // 短锁:仅 invalidate + 解锁
                lv_obj_invalidate(s_canvas);
                bsp_lvgl_unlock();
            }
        }
        vTaskDelay(pdMS_TO_TICKS(16));
    }
}

static void update_hud(void) {
    // 子弹模式字母:N=普通 S=散弹 B=反弹 T=三向 R=速射 L=激光
    static const char mode_ch[SHOOTER_BM_COUNT] = { 'N', 'S', 'B', 'T', 'R', 'L' };
    uint8_t bm = s_model.bullet_mode;
    char mc = (bm < SHOOTER_BM_COUNT) ? mode_ch[bm] : '?';
    if (s_score_label)
        lv_label_set_text_fmt(s_score_label, "SCORE %06lu W:%c",
                              (unsigned long)s_model.score, mc);
    if (s_lives_label)
        lv_label_set_text_fmt(s_lives_label, "x%u HI%06lu LV%u",
                              (unsigned)s_model.lives, (unsigned long)s_hi_score,
                              (unsigned)s_model.level);
}

static void refresh_status(void) {
    if (!s_status_label) return;
    if (s_model.state == SHOOTER_READY) {
        switch (s_ready_mode) {
            case R_ADJ_VOL:
                lv_label_set_text_fmt(s_status_label,
                    "SHOOTER\nVOL %u%%\nOK SPEED\nUP/DN VOL", (unsigned)s_volume);
                break;
            case R_ADJ_SPEED:
                lv_label_set_text_fmt(s_status_label,
                    "SHOOTER\nSPEED %u%%\nOK START\nUP/DN SPD", (unsigned)game_speed);
                break;
            default:   // R_START
                lv_label_set_text(s_status_label,
                    "SHOOTER\nREADY\nOK START\nUP/DN ---");
                break;
        }
        lv_obj_remove_flag(s_status_label, LV_OBJ_FLAG_HIDDEN);
    } else if (s_model.state == SHOOTER_PAUSED) {
        lv_label_set_text(s_status_label, "PAUSED\nOK RESUME");
        lv_obj_remove_flag(s_status_label, LV_OBJ_FLAG_HIDDEN);
    } else if (s_model.state == SHOOTER_GAME_OVER) {
        lv_label_set_text(s_status_label, "GAME OVER\nOK RESTART");
        lv_obj_remove_flag(s_status_label, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_status_label, LV_OBJ_FLAG_HIDDEN);
    }
}

static void handle_key(bsp_btn_t btn, bsp_btn_ev_t ev) {
    uint64_t t = now_ms();

    // READY(初始界面):UP/DOWN 调当前项(VOL/SPEED),OK 切换下一项,到 START 项再按 OK 开始
    if (s_model.state == SHOOTER_READY) {
        if (ev == BSP_BTN_CLICK) {
            if (btn == BSP_BTN_UP) {
                if (s_ready_mode == R_ADJ_VOL) {
                    s_volume = (s_volume >= 100) ? 100 : (uint8_t)(s_volume + 10);
                    apply_volume();
                } else if (s_ready_mode == R_ADJ_SPEED) {
                    game_speed = (game_speed >= 300) ? 300 : (uint16_t)(game_speed + 10);
                }
                refresh_status();
                rtttl_player_play(SFX_KEY);
            } else if (btn == BSP_BTN_DOWN) {
                if (s_ready_mode == R_ADJ_VOL) {
                    s_volume = (s_volume <= 0) ? 0 : (uint8_t)(s_volume - 10);
                    apply_volume();
                } else if (s_ready_mode == R_ADJ_SPEED) {
                    game_speed = (game_speed <= 50) ? 50 : (uint16_t)(game_speed - 10);
                }
                refresh_status();
                rtttl_player_play(SFX_KEY);
            } else if (btn == BSP_BTN_OK) {
                if (s_ready_mode == R_START) {
                    save_hi_score();           // 持久化音量 + 速度到 NVS
                    s_model.state = SHOOTER_PLAYING;
                    refresh_status();
                    rtttl_player_play(SFX_START);
                } else {
                    s_ready_mode = (shooter_ready_mode_t)(s_ready_mode + 1);   // VOL→SPEED→START
                    refresh_status();
                    rtttl_player_play(SFX_KEY);
                }
            }
        }
        return;
    }

    if (s_model.state == SHOOTER_GAME_OVER) {
        // 游戏结束:OK 短按回到初始界面(可调音量后再开始)。OK 长按仍由 main.c 拦截回首页。
        if (btn == BSP_BTN_OK && ev == BSP_BTN_CLICK) {
            shooter_model_reset(&s_model);
            s_model.state = SHOOTER_READY;   // 回到初始界面,不直接开始
            s_ready_mode = R_ADJ_VOL;        // 回到 VOL 调整项
            refresh_status();
            update_hud();
            rtttl_player_play(SFX_START);
        }
        return;
    }

    if (ev == BSP_BTN_PRESS) {
        if ((unsigned)btn < 3U) {
            s_press_seen[btn] = true;
            s_last_press_ms[btn] = t;
        }
        if (btn == BSP_BTN_UP) {
            s_held[BSP_BTN_UP] = true;
            shooter_model_set_move(&s_model, -1);   // UP = 上移
            rtttl_player_play(SFX_KEY);
        } else if (btn == BSP_BTN_DOWN) {
            s_held[BSP_BTN_DOWN] = true;
            shooter_model_set_move(&s_model, +1);   // DOWN = 下移
            rtttl_player_play(SFX_KEY);
        }
    } else if (ev == BSP_BTN_RELEASE) {
        // 松开移动键:立即停止该方向的移动。长按/短按松开都会触发,
        // 修正"松开键后飞机仍一直移动"的问题——按住=持续移动,松开即停。
        if (btn == BSP_BTN_UP) {
            s_held[BSP_BTN_UP] = false;
            if (s_model.move_dir == -1)
                shooter_model_set_move(&s_model, s_held[BSP_BTN_DOWN] ? +1 : 0);
        } else if (btn == BSP_BTN_DOWN) {
            s_held[BSP_BTN_DOWN] = false;
            if (s_model.move_dir == +1)
                shooter_model_set_move(&s_model, s_held[BSP_BTN_UP] ? -1 : 0);
        }
    } else if (ev == BSP_BTN_CLICK) {
        if (btn == BSP_BTN_OK) {
            if (shooter_model_toggle_pause(&s_model)) {
                rtttl_player_play(SFX_PAUSE);
                refresh_status();
            }
        }
    }
    (void)t;  // 预留:可用于去抖
}

static void timer_cb(lv_timer_t *timer) {
    (void)timer;
    shooter_input_t input;
    while (s_input_queue && xQueueReceive(s_input_queue, &input, 0) == pdTRUE) {
        handle_key(input.btn, input.ev);
    }

    // 始终推进模型(星空/爆炸在任意状态下都演进);仅 PLAYING 时处理事件
    shooter_event_t evt = shooter_model_step(&s_model);
    if (s_model.state == SHOOTER_PLAYING) {
        play_event_sound(evt);
        if (evt == SHOOTER_EVT_GAME_OVER) {
            if (s_model.score > s_hi_score) { s_hi_score = s_model.score; save_hi_score(); }
            refresh_status(); update_hud();
        }
        else if (evt == SHOOTER_EVT_PLAYER_HIT || evt == SHOOTER_EVT_KILL ||
                 evt == SHOOTER_EVT_LEVEL_UP || evt == SHOOTER_EVT_PICKUP ||
                 evt == SHOOTER_EVT_BOSS_KILL) update_hud();
    }

    // 逻辑 50fps;渲染交给独立渲染任务,这里只每 2 tick 置一帧请求(~25fps)。
    // 重绘与刷屏都在 LVGL 锁之外/做成异步,LVGL 任务不再被全屏渲染拖住。
    if (++s_render_div >= 2) { s_render_div = 0; s_render_requested = true; }
}

void demo_shooter_enter(void) {
    s_input_queue = xQueueCreate(8, sizeof(shooter_input_t));
    if (!s_input_queue) ESP_LOGE(TAG, "input queue allocation failed");
    shooter_model_init(&s_model, (uint32_t)esp_timer_get_time());
    s_model.state = SHOOTER_READY;   // 初始界面:先调音量/速度再开始
    s_ready_mode = R_ADJ_VOL;
    load_hi_score();   // 进页加载历史最高分 + 音量(NVS)
    apply_volume();    // 应用 NVS 中的音量到扬声器
    for (int i = 0; i < 3; i++) { s_held[i] = false; s_press_seen[i] = false; s_last_press_ms[i] = 0; }
    s_render_div = 0;

    if (bsp_audio_set_format(16000, 16, 1) == ESP_OK && rtttl_player_start() == ESP_OK) {
        // 音频就绪,等待用户在初始界面按 OK 开始
    } else {
        ESP_LOGW(TAG, "audio unavailable, game runs silent");
    }

    s_scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_scr, lv_color_hex(COLOR_BG), 0);
    lv_obj_set_style_bg_opa(s_scr, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_scr, 0, 0);
    lv_obj_set_style_pad_all(s_scr, 0, 0);
    lv_obj_clear_flag(s_scr, LV_OBJ_FLAG_SCROLLABLE);

    // “变相横屏”:屏幕保持竖屏,不做显示旋转;游戏逻辑与贴图在 demo_shooter.c /
    // shooter_model.c 里做 90° 处理。画布直接铺满 240x320(物理窗口恒在范围内)。

    // 画布铺底(RGB565)。像素输入全部由独立渲染任务裸写,LVGL 只负责刷屏,
    // 避免大画布在 LVGL 锁内重绘导致按键失。缓冲按需分配,退出时释放。
    s_fb = NULL;
    s_pf_buf = lv_draw_buf_create(SHOOTER_PF_W, SHOOTER_PF_H, LV_COLOR_FORMAT_RGB565, 0);
    if (!s_pf_buf) {
        ESP_LOGE(TAG, "画布缓冲分配失败(%dx%d RGB565 = %uB)", SHOOTER_PF_W, SHOOTER_PF_H,
                 (unsigned)SHOOTER_FB_BYTES);
    } else {
        s_fb = (uint16_t *)s_pf_buf->data;
    }
    // 用 lv_image 代替大画布:把小 framebuf 包成 RGB565 image dsc(逻辑 180x240),
    // 经 LVGL 拉伸铺满 240x320 整屏。避免在 C3 上分配 150KB 全屏画布。
    s_canvas = lv_image_create(s_scr);
    lv_obj_set_size(s_canvas, 240, 320);                       // 铺满物理屏
    lv_obj_set_pos(s_canvas, 0, 0);
    lv_image_set_inner_align(s_canvas, LV_IMAGE_ALIGN_STRETCH); // 拉伸填满控件区域
    lv_image_set_antialias(s_canvas, false);                    // 伪整数倍拉伸,关闭 AA 省 CPU/内存
    if (s_fb) {
        s_fb_img.header.magic  = LV_IMAGE_HEADER_MAGIC;
        s_fb_img.header.cf     = LV_COLOR_FORMAT_RGB565;
        s_fb_img.header.flags  = 0;
        s_fb_img.header.w      = SHOOTER_PF_W;
        s_fb_img.header.h      = SHOOTER_PF_H;
        s_fb_img.header.stride = SHOOTER_PF_W * 2;
        s_fb_img.data_size     = SHOOTER_FB_BYTES;
        s_fb_img.data          = (const uint8_t *)s_fb;
        lv_image_set_src(s_canvas, &s_fb_img);
    }

    // HUD 半透明叠加在屏幕顶部(竖屏:左上分数、右上命/最高分/关卡)
    s_score_label = label_create(s_scr, &lv_font_montserrat_14, COLOR_TEXT, 2, 2);
    lv_obj_set_style_bg_color(s_score_label, lv_color_hex(0x0B111C), 0);
    lv_obj_set_style_bg_opa(s_score_label, LV_OPA_70, 0);
    lv_obj_set_style_pad_hor(s_score_label, 4, 0);
    lv_obj_set_style_pad_ver(s_score_label, 1, 0);

    s_lives_label = label_create(s_scr, &lv_font_montserrat_14, COLOR_TEXT, 78, 2);
    lv_obj_set_style_text_align(s_lives_label, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_width(s_lives_label, 160);
    lv_obj_set_style_bg_color(s_lives_label, lv_color_hex(0x0B111C), 0);
    lv_obj_set_style_bg_opa(s_lives_label, LV_OPA_70, 0);
    lv_obj_set_style_pad_hor(s_lives_label, 4, 0);
    lv_obj_set_style_pad_ver(s_lives_label, 1, 0);

    // 初始界面/暂停/结束覆盖层(居中屏幕)
    s_status_label = lv_label_create(s_scr);
    lv_obj_set_size(s_status_label, 180, 90);
    lv_obj_align(s_status_label, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_style_text_align(s_status_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(s_status_label, lv_color_hex(COLOR_TEXT), 0);
    lv_obj_set_style_bg_color(s_status_label, lv_color_hex(0x0B111C), 0);
    lv_obj_set_style_bg_opa(s_status_label, LV_OPA_90, 0);
    lv_obj_set_style_border_color(s_status_label, lv_color_hex(COLOR_ACCENT), 0);
    lv_obj_set_style_border_width(s_status_label, 2, 0);
    lv_obj_set_style_pad_top(s_status_label, 8, 0);
    // “横屏”覆盖层:整块提示(音量/速度调整)逆时针旋转 90°,与游横向逻辑呼应。
    // 绕对象中心(180x90 中心 = (90,45))旋转,保持居中;±900 可交换方向。
    lv_obj_set_style_transform_pivot_x(s_status_label, 90, 0);
    lv_obj_set_style_transform_pivot_y(s_status_label, 45, 0);
    lv_obj_set_style_transform_rotation(s_status_label, -900, 0);

    update_hud();
    refresh_status();
    s_timer = lv_timer_create(timer_cb, 20, NULL);
    lv_screen_load(s_scr);

    s_render_requested = true;   // 让渲染任务先画一帧铺底
    if (xTaskCreate(render_task, "shooter_rnd", 4096, NULL, 5, &s_render_task) != pdPASS) {
        ESP_LOGE(TAG, "创建渲染任务失败,游戏将停止刷新");
        s_render_task = NULL;
    }

    lv_mem_monitor_t memory;
    lv_mem_monitor(&memory);
    ESP_LOGI(TAG, "ready: %u bytes LVGL free, %u%% fragmented",
             (unsigned)memory.free_size, memory.frag_pct);
}

void demo_shooter_exit(void) {
    rtttl_player_stop();
    s_render_requested = false;
    if (s_render_task) { vTaskDelete(s_render_task); s_render_task = NULL; }
    if (s_timer) { lv_timer_delete(s_timer); s_timer = NULL; }
    if (s_scr) { lv_obj_delete(s_scr); s_scr = NULL; }
    if (s_input_queue) { vQueueDelete(s_input_queue); s_input_queue = NULL; }
    if (s_pf_buf) { lv_draw_buf_destroy(s_pf_buf); s_pf_buf = NULL; }  // 释放画布,内存让给 BLE
    s_fb = NULL;
    s_canvas = s_score_label = s_lives_label = s_status_label = NULL;
}

void demo_shooter_key(bsp_btn_t btn, bsp_btn_ev_t ev) {
    if (!s_input_queue) return;
    shooter_input_t input = { .btn = btn, .ev = ev };
    if (xQueueSend(s_input_queue, &input, 0) != pdTRUE) {
        ESP_LOGW(TAG, "input queue full: btn=%d ev=%d", btn, ev);
    }
}
