// main/demo_reversi.c —— 黑白棋(Reversi / Othello / 奥赛罗)。
//
// 参考规则(US Othello Association / World Othello / reversi.pro):
//   - 棋盘 8x8(G 本实现可选 6x6 / 8x8 / 10x10,默认 8),64 颗两面棋子。
//   - 初始:中央四子对角交替(D4白 / E4黑 / D5黑 / E5白),黑方先行。
//   - 落子:放在空格,并沿 8 个方向(横/竖/斜)之一,使新子与己方已有子之间
//     夹住一列或多列连续的对方棋子;所有被夹住的子必须同时翻转(无连锁)。
//   - 无合法走法时必须跳过回合交给对方;双方均无可走即终局(可能满盘前结束)。
//   - 终局数子:子多者胜,相等判和;一方被吃光则对方胜。
//
// 操作(与井字棋/五子棋统一):二级设置菜单 → CONTROLO:
//   ① OPPONENT  vs 电脑 / 双人
//   ② BOARD     6x6 / 8x8 / 10x10(默认 8)
//   ③ VOLUME    0-100 实时生效
//   ④ START     开始
// 对局:方向键移动光标(短按一步/按住连发,跳过非法格),OK 落子。
//   - VS CPU:玩家执黑先手,AI 执白,基于"位置权重 + 翻转情况"的一步评估。
//   - 2 PLAYERS:黑先 / 白后,无合法走法自动 PASS,顶栏提示交给对方。
// 结束:OK 同设置再来一局;音量/棋盘/对手记忆到 NVS("reversi")。长按 OK 返回首页。
//
// 渲染:RGB565 draw_buf(180x240) 拉伸铺满全屏,规避 C3 内存压力。仅变化时重绘。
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
#define RV_PF_W 180
#define RV_PF_H 240

#define COLOR_BG     0x0A1424   // 画布四周背景(深蓝托盘)
#define COLOR_BG2    0xA6D8A4   // 棋盘底色(淡绿,传统绿色棋盘)
#define COLOR_LINE   0x2E7A3C   // 网格线(深绿)
#define COLOR_TEXT   0xEAF3FF
#define COLOR_DIM    0x7F92AA
#define COLOR_BLACK  0x101317   // 黑子
#define COLOR_WHITE  0xFAFBFE   // 白子
#define COLOR_CURSOR 0xC96A00   // 光标(琥珀橙)
#define COLOR_HINT   0x2E7A3C   // 合法落点提示点(深绿)

#define C565(rgb) ((uint16_t)( (((uint32_t)(rgb) >> 16) & 0xF8) << 8 \
                            | (((uint32_t)(rgb) >>  8) & 0xFC) << 3 \
                            |  ((uint32_t)(rgb)        & 0xFF) >> 3 ))

#define SFX_SELECT  "sel:d=32,o=7,b=320:c"
#define SFX_PLACE   "place:d=24,o=6,b=280:e5"
#define SFX_WIN     "win:d=16,o=5,b=220:c,e,g,c6"
#define SFX_DRAW    "draw:d=12,o=5,b=200:g,e,c"
#define SFX_PASS    "pass:d=16,o=6,b=260:g"

#define TOP_H 40

#define BOARD_MAX 10            // 最大 10x10
#define BOARD_CELLS (BOARD_MAX * BOARD_MAX)

#define HOLD_DELAY_US 350000u
#define HOLD_REPEAT_US 65000u

// ── 状态 ─────────────────────────────────────────────────────────
enum { CELL_EMPTY = 0, CELL_BLACK = 1, CELL_WHITE = 2 };
enum { RV_SETUP = 0, RV_PLAY, RV_DONE };
enum { RV_VSCPU = 0, RV_VSP2 };

enum { ROW_OPPONENT = 0, ROW_BOARD, ROW_VOLUME, ROW_START };
#define ROW_COUNT 4

typedef struct {
    bsp_btn_t btn;
    bsp_btn_ev_t ev;
} rv_input_t;

// 8 个方向
static const int DIRS[8][2] = {{1,0},{-1,0},{0,1},{0,-1},{1,1},{1,-1},{-1,1},{-1,-1}};

static uint8_t  s_board[BOARD_CELLS];
static int      s_n;

static int      s_state;
static int      s_mode;
static int      s_cursor;
static int      s_turn;          // CELL_BLACK / CELL_WHITE
static int      s_winner;        // 0=进行 CELL_BLACK/CELL_WHITE=胜者 3=平局
static int      s_cnt_b, s_cnt_w;
static int      s_setup_sel;
static int      s_edit_row;
static uint8_t  s_volume;
static bool     s_dirty;

static int      s_hold_dir;
static int64_t  s_hold_ts, s_last_rep;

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

static uint32_t s_rng = 0x55AA0F0F;
static bool s_nvs_inited = false;

static const char *TAG = "reversi";

// ── NVS ──────────────────────────────────────────────────────────
static void ensure_nvs(void) {
    if (s_nvs_inited) return;
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        err = nvs_flash_init();
    }
    s_nvs_inited = (err == ESP_OK);
    if (!s_nvs_inited) ESP_LOGW(TAG, "nvs init %s", esp_err_to_name(err));
}

static void load_settings(void) {
    s_volume = 70; s_n = 8; s_mode = RV_VSCPU;
    ensure_nvs();
    if (!s_nvs_inited) return;
    nvs_handle_t h;
    if (nvs_open("reversi", NVS_READONLY, &h) == ESP_OK) {
        uint8_t v;
        if (nvs_get_u8(h, "vol", &v) == ESP_OK) s_volume = v;
        if (nvs_get_u8(h, "size", &v) == ESP_OK && (v == 6 || v == 8 || v == 10)) s_n = v;
        if (nvs_get_u8(h, "mode", &v) == ESP_OK && (v == RV_VSCPU || v == RV_VSP2)) s_mode = v;
        nvs_close(h);
    }
}

static void save_settings(void) {
    if (!s_nvs_inited) return;
    nvs_handle_t h;
    if (nvs_open("reversi", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "vol", s_volume);
        nvs_set_u8(h, "size", (uint8_t)s_n);
        nvs_set_u8(h, "mode", (uint8_t)s_mode);
        nvs_commit(h); nvs_close(h);
    }
}

static void apply_volume(void) { bsp_audio_set_volume(s_volume); }

static void play_evt(int idx) {
    switch (idx) {
        case 0: rtttl_player_play(SFX_SELECT); break;
        case 1: rtttl_player_play(SFX_PLACE);  break;
        case 2: rtttl_player_play(SFX_WIN);    break;
        case 3: rtttl_player_play(SFX_DRAW);   break;
        case 4: rtttl_player_play(SFX_PASS);   break;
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
    if ((uint16_t)x >= RV_PF_W || (uint16_t)y >= RV_PF_H) return;
    s_fb[(uint32_t)y * RV_PF_W + x] = c;
}

static void fill_rect(int x, int y, int w, int h, uint16_t c) {
    if (!s_fb) return;
    for (int j = 0; j < h; j++) {
        int yy = y + j;
        if (yy < 0 || yy >= RV_PF_H) continue;
        for (int i = 0; i < w; i++) {
            int xx = x + i;
            if (xx < 0 || xx >= RV_PF_W) continue;
            s_fb[(uint32_t)yy * RV_PF_W + xx] = c;
        }
    }
}

static void fill_circle(int cx, int cy, int r, uint16_t c) {
    for (int y = -r; y <= r; y++)
        for (int x = -r; x <= r; x++)
            if (x * x + y * y <= r * r) px(cx + x, cy + y, c);
}

// 格盘几何(NxN)
static void geo(int *gx, int *gy, int *d) {
    int N = s_n;
    int avH = RV_PF_W - 14, avV = RV_PF_H - TOP_H - 22;
    int dd = (avH < avV ? avH : avV) / N;
    if (dd < 6) dd = 6;
    int side = N * dd;
    *gx = (RV_PF_W - side) / 2;
    *gy = TOP_H + ((RV_PF_H - TOP_H - 22 - side) / 2);
    *d = dd;
}

static void cell_geo(int i, int *x, int *y, int *s) {
    int gx, gy, d; geo(&gx, &gy, &d);
    *x = gx + (i % s_n) * d;
    *y = gy + (i / s_n) * d;
    *s = d;
}

// ── 规则:合法检测 / 翻转 ─────────────────────────────────────────
static int8_t flip_len(const uint8_t *b, int N, int pos, int dx, int dy, uint8_t mine) {
    int r = pos / N, c = pos % N;
    int n = 0;
    r += dy; c += dx;
    while (r >= 0 && r < N && c >= 0 && c < N) {
        int idx = r * N + c;
        if (b[idx] == CELL_EMPTY) return 0;
        if (b[idx] == mine) return n;        // 遇到己方,中间 n(>0) 个被夹
        n++; r += dy; c += dx;
    }
    return 0;
}

// pos 是否对 color 合法(至少一个方向能夹)
static bool is_legal(const uint8_t *b, int N, int pos, uint8_t color) {
    if (b[pos] != CELL_EMPTY) return false;
    for (int k = 0; k < 8; k++)
        if (flip_len(b, N, pos, DIRS[k][0], DIRS[k][1], color) > 0) return true;
    return false;
}

// color 是否还有合法走法
static bool has_legal(const uint8_t *b, int N, uint8_t color) {
    for (int i = 0; i < N * N; i++)
        if (is_legal(b, N, i, color)) return true;
    return false;
}

// 在 pos 落 color 并翻转(严格调用方:pos 已确认合法)。返回翻转数。
static int apply_move(uint8_t *b, int N, int pos, uint8_t color) {
    b[pos] = color;
    int flipped = 0;
    for (int k = 0; k < 8; k++) {
        int dx = DIRS[k][0], dy = DIRS[k][1];
        int len = flip_len((const uint8_t *)b, N, pos, dx, dy, color);
        int r = pos / N, c = pos % N;
        for (int s = 1; s <= len; s++)
            b[(r + dy * s) * N + (c + dx * s)] = color;
        flipped += len;
    }
    return flipped;
}

static void count_discs(void) {
    s_cnt_b = 0; s_cnt_w = 0;
    for (int i = 0; i < s_n * s_n; i++) {
        if (s_board[i] == CELL_BLACK) s_cnt_b++;
        else if (s_board[i] == CELL_WHITE) s_cnt_w++;
    }
}

// 位置权重(通用,随边长缩放):角最重要,边其次,角邻危险
static int cell_w(int i, int N) {
    int r = i / N, c = i % N;
    bool corner = ((r == 0 || r == N - 1) && (c == 0 || c == N - 1));
    if (corner) return 100;
    bool side = (r == 0 || r == N - 1 || c == 0 || c == N - 1);
    if (side) return 20;
    int mr = r < N - 1 - r ? r : N - 1 - r;
    int mc = c < N - 1 - c ? c : N - 1 - c;
    if (mr <= 1 || mc <= 1) return 5;
    return 0;
}

// 盘面加权差(正=利于 color)
static int eval_board(const uint8_t *b, uint8_t color, int scaled) {
    int s = 0;
    for (int i = 0; i < scaled * scaled; i++) {
        if (b[i] == CELL_EMPTY) continue;
        int w = cell_w(i, scaled);
        s += (b[i] == color) ? w : -w;
    }
    return s;
}

static uint32_t rng_next(void);   // 定义见下

// AI(白)。选"落子后盘面差"最大的一步,平手随机。
static int ai_move(void) {
    int N = s_n, total = N * N;
    int best = -1, bestScore = -2000000000;
    for (int i = 0; i < total; i++) {
        uint8_t copy[BOARD_CELLS];
        if (!is_legal(s_board, N, i, CELL_WHITE)) continue;
        memcpy(copy, s_board, (size_t)total);
        apply_move(copy, N, i, CELL_WHITE);
        int diff = eval_board(copy, CELL_WHITE, N);
        // 小幅偏好更多翻转(换更稳) + 随机打破平手
        if (diff > bestScore || (diff == bestScore && (rng_next() & 1))) {
            bestScore = diff; best = i;
        }
    }
    return best;
}

static uint32_t rng_next(void) { s_rng = s_rng * 1664525u + 1013904223u; return s_rng; }

// ── 渲染 ─────────────────────────────────────────────────────────
static void render(void) {
    if (!s_fb || s_state == RV_SETUP) return;
    int N = s_n;
    int gx, gy, d; geo(&gx, &gy, &d);
    int side = N * d;

    for (uint32_t i = 0; i < (uint32_t)RV_PF_W * RV_PF_H; i++) s_fb[i] = C565(COLOR_BG);
    fill_rect(0, 0, RV_PF_W, TOP_H, C565(0x10203A));
    fill_rect(gx, gy, side, side, C565(COLOR_BG2));

    // 网格线
    for (int k = 0; k <= N; k++) {
        fill_rect(gx, gy + k * d, side, 1, C565(COLOR_LINE));
        fill_rect(gx + k * d, gy, 1, side, C565(COLOR_LINE));
    }

    int r = d / 2 - 2; if (r < 2) r = 2;

    // 合法落点提示
    if (s_state == RV_PLAY) {
        for (int i = 0; i < N * N; i++) {
            if (!is_legal(s_board, N, i, (uint8_t)s_turn)) continue;
            int x, y, s; cell_geo(i, &x, &y, &s);
            fill_circle(x + s / 2, y + s / 2, 2, C565(COLOR_HINT));
        }
    }

    // 棋子
    for (int i = 0; i < N * N; i++) {
        if (s_board[i] == CELL_EMPTY) continue;
        int x, y, s; cell_geo(i, &x, &y, &s);
        uint16_t col = (s_board[i] == CELL_BLACK) ? C565(COLOR_BLACK) : C565(COLOR_WHITE);
        fill_circle(x + s / 2, y + s / 2, r, col);
    }

    // 光标(PLAY)
    if (s_state == RV_PLAY) {
        int x, y, s; cell_geo(s_cursor, &x, &y, &s);
        fill_rect(x, y, s, 2, C565(COLOR_CURSOR));
        fill_rect(x, y + s - 2, s, 2, C565(COLOR_CURSOR));
        fill_rect(x, y, 2, s, C565(COLOR_CURSOR));
        fill_rect(x + s - 2, y, 2, s, C565(COLOR_CURSOR));
    }
}

// ── 状态/收尾 ─────────────────────────────────────────────────────
static void refresh_status(void) {
    if (s_state == RV_DONE) return;
    const char *tn = (s_turn == CELL_BLACK) ? "BLACK" : "WHITE";
    lv_label_set_text_fmt(s_status_lbl, "%s TURN  B%d W%d", tn, s_cnt_b, s_cnt_w);
}

static void update_hint_text(void) {
    lv_label_set_text(s_hint_lbl, "HOLD MOTION  OK PLACE");
}

static void end_game(void) {
    count_discs();
    if (s_cnt_b > s_cnt_w)      { lv_label_set_text_fmt(s_status_lbl, "BLACK WINS  B%d W%d", s_cnt_b, s_cnt_w); s_winner = CELL_BLACK; play_evt(2); }
    else if (s_cnt_w > s_cnt_b) { lv_label_set_text_fmt(s_status_lbl, "WHITE WINS  B%d W%d", s_cnt_b, s_cnt_w); s_winner = CELL_WHITE; play_evt(2); }
    else                        { lv_label_set_text_fmt(s_status_lbl, "DRAW  B%d W%d", s_cnt_b, s_cnt_w); s_winner = 3; play_evt(3); }
    lv_label_set_text(s_hint_lbl, "OK RESTART");
    s_state = RV_DONE;
    s_dirty = true;
}

// 落子后决定下一方(处理 PASS);given 谁刚落子
static void after_place(int mover) {
    count_discs();
    int other = (mover == CELL_BLACK) ? CELL_WHITE : CELL_BLACK;
    if (has_legal(s_board, s_n, other)) {
        s_turn = other;
    } else if (has_legal(s_board, s_n, mover)) {
        // 对方无合法走法 → PASS,回本家
        s_turn = mover;
        play_evt(4);
        lv_label_set_text_fmt(s_status_lbl, "%s PASS  B%d W%d",
                              (other == CELL_BLACK) ? "BLACK" : "WHITE", s_cnt_b, s_cnt_w);
        s_dirty = true;
        return;
    } else {
        end_game();
        return;
    }
    refresh_status();
    s_dirty = true;
}

static void do_place(int pos) {
    if (pos < 0 || s_board[pos] != CELL_EMPTY) return;
    if (!is_legal(s_board, s_n, pos, (uint8_t)s_turn)) {
        // 非法落点:轻微提示,不翻转
        play_evt(4);
        return;
    }
    int mover = s_turn;
    apply_move(s_board, s_n, pos, (uint8_t)s_turn);
    play_evt(1);
    after_place(mover);
}

static void reset_board(void) {
    s_rng = (uint32_t)esp_timer_get_time();
    for (int i = 0; i < s_n * s_n; i++) s_board[i] = CELL_EMPTY;
    int r0 = s_n / 2 - 1, c0 = s_n / 2 - 1;
    s_board[r0 * s_n + c0]         = CELL_WHITE;   // D4 白
    s_board[r0 * s_n + c0 + 1]     = CELL_BLACK;   // E4 黑
    s_board[(r0 + 1) * s_n + c0]   = CELL_BLACK;   // D5 黑
    s_board[(r0 + 1) * s_n + c0 + 1] = CELL_WHITE; // E5 白
    s_cursor = (s_n / 2) * s_n + (s_n / 2);
    s_winner = 0;
    s_turn = CELL_BLACK;
    count_discs();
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
    const char *opp = (s_mode == RV_VSCPU) ? "VS CPU" : "2 PLAYERS";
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

// ── 输入 ─────────────────────────────────────────────────────────
static void handle_key(bsp_btn_t btn, bsp_btn_ev_t ev) {
    if (s_state == RV_SETUP) {
        if (s_edit_row >= 0) {
            if ((btn == BSP_BTN_UP || btn == BSP_BTN_DOWN) && ev == BSP_BTN_CLICK) {
                int d = (btn == BSP_BTN_UP) ? -1 : 1;
                if (s_edit_row == ROW_OPPONENT) s_mode = (s_mode == RV_VSCPU) ? RV_VSP2 : RV_VSCPU;
                else if (s_edit_row == ROW_BOARD) {
                    const int sizes[3] = {6, 8, 10};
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
                    reset_board(); refresh_status(); update_hint_text();
                    s_state = RV_PLAY; s_dirty = true; play_evt(1);
                } else {
                    s_edit_row = s_setup_sel; setup_refresh(); play_evt(0);
                }
            }
        }
        return;
    }

    if (s_state == RV_DONE) {
        if (btn == BSP_BTN_OK && ev == BSP_BTN_CLICK) {
            reset_board(); refresh_status(); update_hint_text();
            s_state = RV_PLAY; play_evt(0);
        }
        return;
    }

    // RV_PLAY
    if (btn == BSP_BTN_UP || btn == BSP_BTN_DOWN) {
        if (ev == BSP_BTN_PRESS) {
            s_hold_dir = (btn == BSP_BTN_UP) ? -1 : 1;
            s_hold_ts = s_last_rep = esp_timer_get_time();
            move_cursor(s_hold_dir); s_dirty = true; play_evt(0);
        } else if (ev == BSP_BTN_RELEASE) {
            s_hold_dir = 0;
        }
    } else if (btn == BSP_BTN_OK && ev == BSP_BTN_CLICK) {
        s_hold_dir = 0;
        do_place(s_cursor);
    }
}

static void timer_cb(lv_timer_t *timer) {
    (void)timer;
    rv_input_t input;
    while (s_input_queue && xQueueReceive(s_input_queue, &input, 0) == pdTRUE)
        handle_key(input.btn, input.ev);

    if (s_hold_dir != 0 && s_state == RV_PLAY) {
        int64_t now = esp_timer_get_time();
        if (now - s_hold_ts > HOLD_DELAY_US && now - s_last_rep >= HOLD_REPEAT_US) {
            s_last_rep = now;
            move_cursor(s_hold_dir); s_dirty = true;
        }
    }

    // VS CPU:轮到白自动落子
    if (s_state == RV_PLAY && s_mode == RV_VSCPU && s_turn == CELL_WHITE) {
        int m = ai_move();
        if (m >= 0) do_place(m);
    }

    if (s_dirty) { s_dirty = false; render(); if (s_canvas) lv_obj_invalidate(s_canvas); }
}

// ── demo 接口 ─────────────────────────────────────────────────────
void demo_reversi_enter(void) {
    s_input_queue = xQueueCreate(8, sizeof(rv_input_t));
    if (!s_input_queue) ESP_LOGE(TAG, "input queue allocation failed");
    s_state = RV_SETUP;
    s_setup_sel = 0; s_edit_row = -1;
    s_winner = 0; s_dirty = false;
    s_hold_dir = 0;
    load_settings();

    if (bsp_audio_set_format(16000, 16, 1) == ESP_OK && rtttl_player_start() == ESP_OK) {
    } else { ESP_LOGW(TAG, "audio unavailable"); }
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
    lv_label_set_text(s_title_lbl, "REVERSI");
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
    s_pf_buf = lv_draw_buf_create(RV_PF_W, RV_PF_H, LV_COLOR_FORMAT_RGB565, 0);
    if (!s_pf_buf) ESP_LOGE(TAG, "画布缓冲分配失败(%dx%d)", RV_PF_W, RV_PF_H);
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
        s_fb_img.header.w = RV_PF_W;
        s_fb_img.header.h = RV_PF_H;
        s_fb_img.header.stride = RV_PF_W * 2;
        s_fb_img.data_size = (uint32_t)RV_PF_W * RV_PF_H * 2;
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

void demo_reversi_exit(void) {
    rtttl_player_stop();
    if (s_timer) { lv_timer_delete(s_timer); s_timer = NULL; }
    if (s_scr) { lv_obj_delete(s_scr); s_scr = NULL; }
    if (s_input_queue) { vQueueDelete(s_input_queue); s_input_queue = NULL; }
    if (s_pf_buf) { lv_draw_buf_destroy(s_pf_buf); s_pf_buf = NULL; }
    s_fb = NULL;
    s_canvas = s_status_lbl = s_hint_lbl = s_title_lbl = NULL;
    for (int i = 0; i < ROW_COUNT; i++) { s_opt_pnl[i] = NULL; s_opt_lbl[i] = NULL; }
}

void demo_reversi_key(bsp_btn_t btn, bsp_btn_ev_t ev) {
    if (!s_input_queue) return;
    rv_input_t input = { .btn = btn, .ev = ev };
    if (xQueueSend(s_input_queue, &input, 0) != pdTRUE)
        ESP_LOGW(TAG, "input queue full: btn=%d ev=%d", btn, ev);
}