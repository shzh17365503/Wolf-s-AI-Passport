// main/demo_gomoku.c —— 五子棋(Gomoku / Gobang)。
//
// 参考规则(中国五子棋竞赛规则 2025 / theworldatplay PDF):标准棋盘 15x15 交叉点
// (共 225 点),黑方先行、双方轮流落子于交叉点;横/竖/斜任意方向连成连续 5 子
// (长连 6+ 也视为胜,基础玩法无禁手)即获胜,棋盘填满仍无人连五判和。
// 本实现保留规则档位 "无禁手"(默认):连 5 或以上即胜。
//
// 操作:进入先显示二级设置菜单(与井字棋一致)——UP/DOWN 移动光标,OK 进入编辑:
//   ① OPPONENT  vs 电脑 / 双人
//   ② BOARD     9x9 / 13x13 / 15x15(默认 15)
//   ③ VOLUME    0-100 实时生效
//   ④ START     开始
// 对局:方向键移动光标——短按一步,按住连续移动(跳过已落子点),OK 落子。
//   - VS CPU:玩家执黑先手,AI 执白,"能赢则赢、能堵则堵、攻防加权评分"。
//   - 2 PLAYERS:黑先 / 白后,交替落子,顶栏提示交给对方。
// 结束:OK 同设置再来一局;音量/棋盘/对手记忆到 NVS("gomoku")。长按 OK 返回首页。
//
// 渲染:RGB565 draw_buf(180x240) 拉伸铺满全屏,规避 C3 内存压力。仅落子/移动时重绘。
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
#include "ui_pixel.h"

// ── 逻辑画布(竖屏 3:4,拉伸到 240x320 不变形)──────────────
#define GM_PF_W 180
#define GM_PF_H 240

#define COLOR_BG     0x0A1424   // 画布四周背景(深蓝,托盘边框)
#define COLOR_BG2    0xA6D8A4   // 棋盘底色(淡绿)
#define COLOR_LINE   0x2E7A3C   // 网格线/星点(深绿)
#define COLOR_TEXT   0xEAF3FF
#define COLOR_DIM    0x7F92AA
#define COLOR_BLACK  0x101317   // 黑子
#define COLOR_WHITE  0xFAFBFE   // 白子
#define COLOR_CURSOR 0xC96A00   // 光标(琥珀橙,淡绿上醒目)
#define COLOR_WINDA  0xE0332B   // 获胜高亮(红环)

#define C565(rgb) ((uint16_t)( (((uint32_t)(rgb) >> 16) & 0xF8) << 8 \
                            | (((uint32_t)(rgb) >>  8) & 0xFC) << 3 \
                            |  ((uint32_t)(rgb)        & 0xFF) >> 3 ))

#define SFX_SELECT  "sel:d=32,o=7,b=320:c"
#define SFX_PLACE   "place:d=24,o=6,b=280:e5"
#define SFX_WIN     "win:d=16,o=5,b=220:c,e,g,c6"
#define SFX_DRAW    "draw:d=12,o=5,b=200:g,e,c"

#define TOP_H 40

#define BOARD_MAX 15            // 最大 15x15
#define BOARD_CELLS (BOARD_MAX * BOARD_MAX)

// 连发参数
#define HOLD_DELAY_US 350000u    // 按住 350ms 后进入连发
#define HOLD_REPEAT_US 65000u    // 连发每 65ms 走一步

// ── 状态 ─────────────────────────────────────────────────────────
enum { CELL_EMPTY = 0, CELL_BLACK = 1, CELL_WHITE = 2 };
enum { GM_SETUP = 0, GM_PLAY, GM_DONE };
enum { GM_VSCPU = 0, GM_VSP2 };

enum { ROW_OPPONENT = 0, ROW_BOARD, ROW_VOLUME, ROW_START };
#define ROW_COUNT 4

typedef struct {
    bsp_btn_t btn;
    bsp_btn_ev_t ev;
} gm_input_t;

static uint8_t  s_board[BOARD_CELLS];
static int      s_n;             // 边长 9/13/15
static int      s_state;
static int      s_mode;
static int      s_cursor;
static int      s_turn;          // CELL_BLACK / CELL_WHITE
static int      s_winner;        // 0=无 CELL_BLACK/WHITE=胜者 3=平局
static int      s_winline[5];    // 获胜的 5 个交叉点(或更多前5个)
static int      s_win_cnt;
static int      s_setup_sel;
static int      s_edit_row;
static uint8_t  s_volume;
static bool     s_dirty;

static int      s_hold_dir;          // 方向键按住方向 -1/0/+1
static int64_t  s_hold_ts;           // 按住开始时间(us)
static int64_t  s_last_rep;          // 上次连发时间(us)

static lv_obj_t      *s_scr;
static lv_obj_t      *s_canvas;
static lv_obj_t      *s_status_lbl;
static lv_obj_t      *s_hint_lbl;
static lv_obj_t      *s_title_lbl;
static lv_obj_t      *s_opt_pnl[ROW_COUNT];
static lv_obj_t      *s_opt_lbl[ROW_COUNT];
static lv_draw_buf_t *s_pf_buf;
static uint16_t      *s_fb;
static lv_image_dsc_t s_fb_img;
static lv_timer_t    *s_timer;
static QueueHandle_t  s_input_queue;

static uint32_t s_rng = 0x13579BDF;
static bool s_nvs_inited = false;

static const char *TAG = "gomoku";

static void update_status_text(void);
static void update_hint_text(void);

// ── NVS ──────────────────────────────────────────────────────────
static void ensure_nvs(void) {
    if (s_nvs_inited) return;
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        err = nvs_flash_init();
    }
    s_nvs_inited = (err == ESP_OK);
    if (!s_nvs_inited) ESP_LOGW(TAG, "nvs init %s, settings won't persist", esp_err_to_name(err));
}

static void load_settings(void) {
    s_volume = 70; s_n = 15; s_mode = GM_VSCPU;
    ensure_nvs();
    if (!s_nvs_inited) return;
    nvs_handle_t h;
    if (nvs_open("gomoku", NVS_READONLY, &h) == ESP_OK) {
        uint8_t v;
        if (nvs_get_u8(h, "vol", &v) == ESP_OK) s_volume = v;
        if (nvs_get_u8(h, "size", &v) == ESP_OK && (v == 9 || v == 13 || v == 15)) s_n = v;
        if (nvs_get_u8(h, "mode", &v) == ESP_OK && (v == GM_VSCPU || v == GM_VSP2)) s_mode = v;
        nvs_close(h);
    }
}

static void save_settings(void) {
    if (!s_nvs_inited) return;
    nvs_handle_t h;
    if (nvs_open("gomoku", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "vol", s_volume);
        nvs_set_u8(h, "size", (uint8_t)s_n);
        nvs_set_u8(h, "mode", (uint8_t)s_mode);
        nvs_commit(h);
        nvs_close(h);
    }
}

static void apply_volume(void) { bsp_audio_set_volume(s_volume); }

static void play_evt(int idx) {
    switch (idx) {
        case 0: rtttl_player_play(SFX_SELECT); break;
        case 1: rtttl_player_play(SFX_PLACE); break;
        case 2: rtttl_player_play(SFX_WIN); break;
        case 3: rtttl_player_play(SFX_DRAW); break;
        default: break;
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

// ── 像素写入 ─────────────────────────────────────────────────────
static inline void px(int x, int y, uint16_t c) {
    if (!s_fb) return;
    if ((uint16_t)x >= GM_PF_W || (uint16_t)y >= GM_PF_H) return;
    s_fb[(uint32_t)y * GM_PF_W + x] = c;
}

static void fill_rect(int x, int y, int w, int h, uint16_t c) {
    if (!s_fb) return;
    for (int j = 0; j < h; j++) {
        int yy = y + j;
        if (yy < 0 || yy >= GM_PF_H) continue;
        for (int i = 0; i < w; i++) {
            int xx = x + i;
            if (xx < 0 || xx >= GM_PF_W) continue;
            s_fb[(uint32_t)yy * GM_PF_W + xx] = c;
        }
    }
}

static void fill_circle(int cx, int cy, int r, uint16_t c) {
    for (int y = -r; y <= r; y++)
        for (int x = -r; x <= r; x++)
            if (x * x + y * y <= r * r) px(cx + x, cy + y, c);
}

static void draw_ring(int cx, int cy, int r, uint16_t c) {
    for (int y = -r; y <= r; y++)
        for (int x = -r; x <= r; x++) {
            int d2 = x * x + y * y, ri = r * r, ro = (r + 2) * (r + 2);
            if (d2 >= ri && d2 <= ro) px(cx + x, cy + y, c);
        }
}

// 交叉点几何(checkerboard)
static void geo(int *gx, int *gy, int *d) {
    int N = s_n;
    int avH = GM_PF_W - 14, avV = GM_PF_H - TOP_H - 22;
    int dd = (avH < avV ? avH : avV) / (N - 1);
    if (dd < 7) dd = 7;
    int side = (N - 1) * dd;
    *gx = (GM_PF_W - side) / 2;
    *gy = TOP_H + ((GM_PF_H - TOP_H - 22 - side) / 2);
    *d = dd;
}

static void cell_pt(int i, int *x, int *y) {
    int gx, gy, d; geo(&gx, &gy, &d);
    *x = gx + (i % s_n) * d;
    *y = gy + (i / s_n) * d;
}

static bool is_win_cell(int i) {
    for (int k = 0; k < s_win_cnt; k++) if (s_winline[k] == i) return true;
    return false;
}

static void render(void) {
    if (!s_fb || s_state == GM_SETUP) return;
    int gx, gy, d; geo(&gx, &gy, &d);
    int N = s_n;
    int side = (N - 1) * d;

    for (uint32_t i = 0; i < (uint32_t)GM_PF_W * GM_PF_H; i++) s_fb[i] = C565(COLOR_BG);
    fill_rect(0, 0, GM_PF_W, TOP_H, C565(0x10203A));
    fill_rect(gx - d / 2, gy - d / 2, side + d, side + d, C565(COLOR_BG2));

    // 网格线
    for (int k = 0; k < N; k++) {
        fill_rect(gx, gy + k * d, side, 1, C565(COLOR_LINE));      // 水平
        fill_rect(gx + k * d, gy, 1, side, C565(COLOR_LINE));      // 竖直
    }

    // 天元/星点
    fill_circle(gx + (N / 2) * d, gy + (N / 2) * d, 2, C565(COLOR_LINE));
    if (N == 15) {
        static const int cs[4] = {3, 11};
        for (int a = 0; a < 2; a++) for (int b = 0; b < 2; b++)
            fill_circle(gx + cs[a] * d, gy + cs[b] * d, 2, C565(COLOR_LINE));
    }

    // 棋子
    int r = d / 2 - 1; if (r < 2) r = 2;
    for (int i = 0; i < N * N; i++) {
        if (s_board[i] == CELL_EMPTY) continue;
        int x, y; cell_pt(i, &x, &y);
        uint16_t col = (s_board[i] == CELL_BLACK) ? C565(COLOR_BLACK) : C565(COLOR_WHITE);
        fill_circle(x, y, r, col);
        if (is_win_cell(i)) draw_ring(x, y, r + 2, C565(COLOR_WINDA));
    }

    // 光标(十字,PLAY 态)
    if (s_state == GM_PLAY) {
        int x, y; cell_pt(s_cursor, &x, &y);
        int hl = r + 2;
        fill_rect(x - hl, y - 1, hl * 2 + 1, 2, C565(COLOR_CURSOR));
        fill_rect(x - 1, y - hl, 2, hl * 2 + 1, C565(COLOR_CURSOR));
    }
}

// ── 方向探测:自 i 起沿 (dx,dy) 双向连续同色长度──────────────
static int seg_len(int i, int dx, int dy, uint8_t color) {
    int N = s_n, len = 0, k = i;
    // 正向
    int c = k % N, r = k / N;
    while (c >= 0 && c < N && r >= 0 && r < N && s_board[k] == color) {
        len++; c += dx; r += dy;
        if (c < 0 || c >= N || r < 0 || r >= N) break;
        k = r * N + c;
    }
    // 反向(i 的前一格开始)
    c = (i % N) - dx; r = (i / N) - dy;
    if (c >= 0 && c < N && r >= 0 && r < N) {
        k = r * N + c;
        while (c >= 0 && c < N && r >= 0 && r < N && s_board[k] == color) {
            len++; c -= dx; r -= dy;
            if (c < 0 || c >= N || r < 0 || r >= N) break;
            k = r * N + c;
        }
    }
    return len;
}

// 胜利检测:返回 0=未结束,胜方色,3=平局
static int check_result(void) {
    static const int DXDY[4][2] = {{1,0},{0,1},{1,1},{1,-1}};
    for (int i = 0; i < s_n * s_n; i++) {
        if (s_board[i] == CELL_EMPTY) continue;
        uint8_t col = s_board[i];
        for (int dir = 0; dir < 4; dir++) {
            int len = seg_len(i, DXDY[dir][0], DXDY[dir][1], col);
            if (len >= 5) {
                s_win_cnt = 0;
                // 收集一条含 i 的 len 长线段中居中的 5 点作为高亮
                int c = i % s_n, r = i / s_n;
                int back = (len - 5) / 2;
                c = c - back * DXDY[dir][0];
                r = r - back * DXDY[dir][1];
                for (int k = 0; k < 5; k++) {
                    s_winline[k] = r * s_n + c;
                    c += DXDY[dir][0]; r += DXDY[dir][1];
                }
                s_win_cnt = 5;
                return col;
            }
        }
    }
    for (int i = 0; i < s_n * s_n; i++) if (s_board[i] == CELL_EMPTY) return 0;
    return 3;
}

static uint32_t rng_next(void) { s_rng = s_rng * 1664525u + 1013904223u; return s_rng; }

// 试放式胜负判定(纯查询,不改棋盘),供 ai_move 使用;定义见下
static int check_result_now(void);

// 在 pos 放置 color 后,该点的攻击估值(对方向最大连续 + 收紧)
static int place_score(int pos, uint8_t color) {
    static const int DXDY[4][2] = {{1,0},{0,1},{1,1},{1,-1}};
    int strength = 0;
    for (int dir = 0; dir < 4; dir++) {
        int len = seg_len(pos, DXDY[dir][0], DXDY[dir][1], color);
        if (len >= 5) return 100000;
        int w = 1;
        if (len >= 4) w = 1000; else if (len == 3) w = 120; else if (len == 2) w = 14;
        strength += len * w;
    }
    return strength;
}

// AI 落子(白)。返回落点,无处可下返回 -1
static int ai_move(void) {
    int N = s_n, total = N * N;
    int best = -1, bestScore = -2000000000;
    for (int i = 0; i < total; i++) {
        if (s_board[i] != CELL_EMPTY) continue;
        // 直接赢?
        s_board[i] = CELL_WHITE;
        if (check_result_now()) { s_board[i] = CELL_EMPTY; return i; }
        s_board[i] = CELL_EMPTY;
        // 直接堵(对手落此成5)
        s_board[i] = CELL_BLACK;
        if (check_result_now()) { s_board[i] = CELL_EMPTY; return i; }
        s_board[i] = CELL_EMPTY;
        // 攻防评分
        int attack = place_score(i, CELL_WHITE);
        int defend = place_score(i, CELL_BLACK);
        int cc = N / 2;
        int c = i % N, r = i / N;
        int center = 4 * (N - (abs(c - cc) + abs(r - cc)));
        int score = attack * 10 + defend * 13 + center;
        if (score > bestScore || (score == bestScore && (rng_next() & 1))) {
            bestScore = score; best = i;
        }
    }
    return best;
}

// ── 状态文本/收尾 ─────────────────────────────────────────────────
static void update_status_text(void) {
    const char *who;
    if (s_turn == CELL_BLACK) who = "BLACK";
    else                      who = (s_mode == GM_VSCPU) ? "CPU WHITE" : "WHITE";
    lv_label_set_text_fmt(s_status_lbl, "%s TURN", who);
}

static void update_hint_text(void) {
    lv_label_set_text(s_hint_lbl, "HOLD KEY TO MOVE  OK PLACE");
}

static void after_place(void) {
    int r = check_result();
    if (r != 0) {
        s_winner = r;
        if (r == CELL_BLACK || r == CELL_WHITE) {
            const char *w = (r == CELL_BLACK)
                ? (s_mode == GM_VSCPU ? "YOU WIN!" : "BLACK WINS!")
                : (s_mode == GM_VSCPU ? "CPU WINS" : "WHITE WINS!");
            lv_label_set_text(s_status_lbl, w);
            play_evt(2);
        } else {
            lv_label_set_text(s_status_lbl, "DRAW");
            play_evt(3);
        }
        lv_label_set_text(s_hint_lbl, "OK RESTART");
        s_state = GM_DONE;
    } else {
        s_turn = (s_turn == CELL_BLACK) ? CELL_WHITE : CELL_BLACK;
        update_status_text();
    }
    s_dirty = true;
}

static void do_place(int cell) {
    if (cell < 0 || s_board[cell] != CELL_EMPTY) return;
    s_board[cell] = (uint8_t)s_turn;
    play_evt(1);
    after_place();
}

static void reset_board(void) {
    s_rng = (uint32_t)esp_timer_get_time();
    s_win_cnt = 0;
    for (int i = 0; i < s_n * s_n; i++) s_board[i] = CELL_EMPTY;
    s_cursor = (s_n / 2) * s_n + (s_n / 2);   // 起点天元
    s_winner = 0;
    s_turn = CELL_BLACK;
    s_dirty = true;
}

static void move_cursor(int step) {
    int total = s_n * s_n, guard = 0;
    do {
        s_cursor = (s_cursor + step + total) % total;
    } while (++guard <= total && s_board[s_cursor] != CELL_EMPTY);
}

// ── 设置菜单 ─────────────────────────────────────────────────────
static void setup_refresh(void) {
    const char *opp = (s_mode == GM_VSCPU) ? "VS CPU" : "2 PLAYERS";
    char b[16]; snprintf(b, sizeof(b), "%d x %d", s_n, s_n);
    char v[16]; snprintf(v, sizeof(v), "VOLUME  %d%%", s_volume);
    lv_label_set_text_fmt(s_opt_lbl[ROW_OPPONENT], "OPPONENT: %s", opp);
    lv_label_set_text_fmt(s_opt_lbl[ROW_BOARD], "BOARD: %s", b);
    lv_label_set_text(s_opt_lbl[ROW_VOLUME], v);
    lv_label_set_text_fmt(s_opt_lbl[ROW_START], "%c START %c",
                          (s_edit_row == ROW_START) ? '<' : ' ', (s_edit_row == ROW_START) ? '>' : ' ');
    for (int i = 0; i < ROW_COUNT; i++)
        ui_pixel_set_selected(s_opt_pnl[i], i == s_setup_sel, true);
}

// ── 输入处理 ─────────────────────────────────────────────────────
static void handle_key(bsp_btn_t btn, bsp_btn_ev_t ev) {
    if (s_state == GM_SETUP) {
        if (s_edit_row >= 0) {
            if ((btn == BSP_BTN_UP || btn == BSP_BTN_DOWN) && ev == BSP_BTN_CLICK) {
                int d = (btn == BSP_BTN_UP) ? -1 : 1;
                if (s_edit_row == ROW_OPPONENT) s_mode = (s_mode == GM_VSCPU) ? GM_VSP2 : GM_VSCPU;
                else if (s_edit_row == ROW_BOARD) {
                    const int sizes[3] = {9, 13, 15};
                    for (int i = 0; i < 3; i++) if (s_n == sizes[i]) { s_n = sizes[(i + 3 + d) % 3]; break; }
                } else if (s_edit_row == ROW_VOLUME) {
                    int nv = (int)s_volume + d * 10;
                    if (nv < 0) nv = 0;
                    if (nv > 100) nv = 100;
                    s_volume = (uint8_t)nv; apply_volume();
                }
                play_evt(0); setup_refresh();
            } else if (btn == BSP_BTN_OK && ev == BSP_BTN_CLICK) {
                s_edit_row = -1; setup_refresh();
            }
        } else {
            if ((btn == BSP_BTN_UP || btn == BSP_BTN_DOWN) && ev == BSP_BTN_CLICK) {
                s_setup_sel = (s_setup_sel + ((btn == BSP_BTN_UP) ? ROW_COUNT - 1 : 1)) % ROW_COUNT;
                setup_refresh(); play_evt(0);
            } else if (btn == BSP_BTN_OK && ev == BSP_BTN_CLICK) {
                if (s_setup_sel == ROW_START) {
                    save_settings();
                    for (int i = 0; i < ROW_COUNT; i++) lv_obj_add_flag(s_opt_pnl[i], LV_OBJ_FLAG_HIDDEN);
                    lv_obj_add_flag(s_title_lbl, LV_OBJ_FLAG_HIDDEN);
                    lv_obj_remove_flag(s_canvas, LV_OBJ_FLAG_HIDDEN);
                    lv_obj_remove_flag(s_status_lbl, LV_OBJ_FLAG_HIDDEN);
                    lv_obj_remove_flag(s_hint_lbl, LV_OBJ_FLAG_HIDDEN);
                    reset_board();
                    update_status_text(); update_hint_text();
                    s_state = GM_PLAY; s_dirty = true; play_evt(1);
                } else {
                    s_edit_row = s_setup_sel; setup_refresh(); play_evt(0);
                }
            }
        }
        return;
    }

    if (s_state == GM_DONE) {
        if (btn == BSP_BTN_OK && ev == BSP_BTN_CLICK) {
            reset_board(); update_status_text(); update_hint_text();
            s_state = GM_PLAY; play_evt(0);
        }
        return;
    }

    // GM_PLAY
    if (btn == BSP_BTN_UP || btn == BSP_BTN_DOWN) {
        if (ev == BSP_BTN_PRESS) {
            s_hold_dir = (btn == BSP_BTN_UP) ? -1 : 1;
            s_hold_ts = s_last_rep = esp_timer_get_time();
            move_cursor(s_hold_dir); s_dirty = true; play_evt(0);
        } else if (ev == BSP_BTN_RELEASE) {
            s_hold_dir = 0;
        } else if (ev == BSP_BTN_CLICK) {
            // 已由 PRESS 处理,忽略,避免双步
        }
    } else if (btn == BSP_BTN_OK && ev == BSP_BTN_CLICK) {
        s_hold_dir = 0;
        do_place(s_cursor);
    }
}

static void timer_cb(lv_timer_t *timer) {
    (void)timer;
    gm_input_t input;
    while (s_input_queue && xQueueReceive(s_input_queue, &input, 0) == pdTRUE)
        handle_key(input.btn, input.ev);

    // 连发移动
    if (s_hold_dir != 0 && s_state == GM_PLAY) {
        int64_t now = esp_timer_get_time();
        if (now - s_hold_ts > HOLD_DELAY_US && now - s_last_rep >= HOLD_REPEAT_US) {
            s_last_rep = now;
            move_cursor(s_hold_dir); s_dirty = true;
        }
    }

    // VS CPU:轮到 CPU 自动落子
    if (s_state == GM_PLAY && s_mode == GM_VSCPU && s_turn == CELL_WHITE) {
        int m = ai_move();
        if (m >= 0) do_place(m);
    }

    if (s_dirty) { s_dirty = false; render(); if (s_canvas) lv_obj_invalidate(s_canvas); }
}

// ── 模拟落子胜负判定(供 ai_move 试放)──────────────────────────
static int check_result_now(void) {
    static const int DXDY[4][2] = {{1,0},{0,1},{1,1},{1,-1}};
    for (int i = 0; i < s_n * s_n; i++) {
        if (s_board[i] == CELL_EMPTY) continue;
        for (int dir = 0; dir < 4; dir++) {
            if (seg_len(i, DXDY[dir][0], DXDY[dir][1], s_board[i]) >= 5) return s_board[i];
        }
    }
    for (int i = 0; i < s_n * s_n; i++) if (s_board[i] == CELL_EMPTY) return 0;
    return 3;
}

// ── demo 接口 ─────────────────────────────────────────────────────
void demo_gomoku_enter(void) {
    s_input_queue = xQueueCreate(8, sizeof(gm_input_t));
    if (!s_input_queue) ESP_LOGE(TAG, "input queue allocation failed");
    s_state = GM_SETUP;
    s_setup_sel = 0; s_edit_row = -1;
    s_winner = 0; s_dirty = false;
    s_hold_dir = 0;
    load_settings();

    if (bsp_audio_set_format(16000, 16, 1) == ESP_OK && rtttl_player_start() == ESP_OK) {
    } else { ESP_LOGW(TAG, "audio unavailable, game runs silent"); }
    apply_volume();

    s_scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_scr, lv_color_hex(COLOR_BG), 0);
    lv_obj_set_style_bg_opa(s_scr, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_scr, 0, 0);
    lv_obj_set_style_pad_all(s_scr, 0, 0);
    lv_obj_clear_flag(s_scr, LV_OBJ_FLAG_SCROLLABLE);

    s_title_lbl = label_create(s_scr, &lv_font_montserrat_20, COLOR_TEXT, 0, 0);
    lv_obj_set_style_text_align(s_title_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(s_title_lbl, 240);
    lv_label_set_text(s_title_lbl, "GOMOKU");
    lv_obj_align(s_title_lbl, LV_ALIGN_TOP_MID, 0, 34);

    static const int rows_y[ROW_COUNT] = { 76, 126, 176, 236 };
    for (int i = 0; i < ROW_COUNT; i++) {
        s_opt_pnl[i] = ui_pixel_panel_create(s_scr, 12, rows_y[i], 216, 44, 0x1A3A5C);
        s_opt_lbl[i] = lv_label_create(s_opt_pnl[i]);
        lv_obj_set_style_text_font(s_opt_lbl[i], &lv_font_montserrat_16, 0);
        lv_obj_set_style_text_color(s_opt_lbl[i], lv_color_hex(COLOR_TEXT), 0);
        lv_obj_center(s_opt_lbl[i]);
    }
    setup_refresh();

    s_fb = NULL;
    s_pf_buf = lv_draw_buf_create(GM_PF_W, GM_PF_H, LV_COLOR_FORMAT_RGB565, 0);
    if (!s_pf_buf) ESP_LOGE(TAG, "画布缓冲分配失败(%dx%d)", GM_PF_W, GM_PF_H);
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
        s_fb_img.header.w = GM_PF_W;
        s_fb_img.header.h = GM_PF_H;
        s_fb_img.header.stride = GM_PF_W * 2;
        s_fb_img.data_size = (uint32_t)GM_PF_W * GM_PF_H * 2;
        s_fb_img.data = (const uint8_t *)s_fb;
        lv_image_set_src(s_canvas, &s_fb_img);
    }
    lv_obj_add_flag(s_canvas, LV_OBJ_FLAG_HIDDEN);

    s_status_lbl = lv_label_create(s_scr);
    lv_obj_set_style_text_font(s_status_lbl, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_align(s_status_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(s_status_lbl, 240);
    lv_obj_set_style_text_color(s_status_lbl, lv_color_hex(COLOR_TEXT), 0);
    lv_obj_align(s_status_lbl, LV_ALIGN_TOP_MID, 0, 10);
    lv_obj_add_flag(s_status_lbl, LV_OBJ_FLAG_HIDDEN);

    s_hint_lbl = lv_label_create(s_scr);
    lv_obj_set_style_text_font(s_hint_lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_align(s_hint_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(s_hint_lbl, 240);
    lv_obj_set_style_text_color(s_hint_lbl, lv_color_hex(COLOR_DIM), 0);
    lv_obj_align(s_hint_lbl, LV_ALIGN_BOTTOM_MID, 0, -6);
    lv_obj_add_flag(s_hint_lbl, LV_OBJ_FLAG_HIDDEN);

    s_timer = lv_timer_create(timer_cb, 16, NULL);
    lv_screen_load(s_scr);
}

void demo_gomoku_exit(void) {
    rtttl_player_stop();
    if (s_timer) { lv_timer_delete(s_timer); s_timer = NULL; }
    if (s_scr) { lv_obj_delete(s_scr); s_scr = NULL; }
    if (s_input_queue) { vQueueDelete(s_input_queue); s_input_queue = NULL; }
    if (s_pf_buf) { lv_draw_buf_destroy(s_pf_buf); s_pf_buf = NULL; }
    s_fb = NULL;
    s_canvas = s_status_lbl = s_hint_lbl = s_title_lbl = NULL;
    for (int i = 0; i < ROW_COUNT; i++) { s_opt_pnl[i] = NULL; s_opt_lbl[i] = NULL; }
}

void demo_gomoku_key(bsp_btn_t btn, bsp_btn_ev_t ev) {
    if (!s_input_queue) return;
    gm_input_t input = { .btn = btn, .ev = ev };
    if (xQueueSend(s_input_queue, &input, 0) != pdTRUE)
        ESP_LOGW(TAG, "input queue full: btn=%d ev=%d", btn, ev);
}