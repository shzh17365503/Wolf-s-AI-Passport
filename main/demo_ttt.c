// main/demo_ttt.c —— 井字棋(Tic-Tac-Toe)游戏页。
//
// 进入先显示二级设置菜单(UP/DOWN 移动光标,OK 选中项进入编辑 / 开始):
//   ① OPPONENT  选择 vs 电脑(VS CPU)或双人(2 PLAYERS)
//   ② BOARD     选择棋盘大小 3x3 / 4x4 / 5x5(胜负条件统一:3 子连成一线)
//   ③ VOLUME    音量 0-100,实时生效(有试音)
//   ④ START     开始游戏
// 编辑态:UP/DOWN 改值,OK 返回导航(音量项编辑时 UP/DOWN 调音量并实时应用)。
//
// 对局:UP/DOWN 移动光标(自动跳过已被占用的格子),OK 落子。
//   - VS CPU:玩家执 X 先手,AI 执 O,采用"能赢则赢、能堵则堵、贴近中心"启发式。
//   - 2 PLAYERS:P1 执 X(先手)/ P2 执 O,落子后顶栏提示交给对方。
// 结束:OK 同设置再开一局。音量/棋盘/对手记忆到 NVS。长按 OK 返回首页(main.c 拦截)。
//
// 渲染:复用打飞机/反弹球架构——裸写 RGB565 draw_buf(180x240),经 lv_image 拉伸铺
// 满全屏,规避 C3 内存压力。仅落子/移动/状态变化时重绘。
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

// ── 逻辑画布尺寸(竖屏 3:4,拉伸到 240x320 不变形)──────────────
#define TTT_PF_W 180
#define TTT_PF_H 240

#define COLOR_BG     0x0A1424
#define COLOR_CELL   0x12223C
#define COLOR_TEXT   0xEAF3FF
#define COLOR_DIM    0x7F92AA
#define COLOR_X      0x31D7F2   // X 用青色
#define COLOR_O      0xFFA3B3   // O 用蜜桃色
#define COLOR_CURSOR 0xFFE066   // 光标高亮用亮黄

#define C565(rgb) ((uint16_t)( (((uint32_t)(rgb) >> 16) & 0xF8) << 8 \
                            | (((uint32_t)(rgb) >>  8) & 0xFC) << 3 \
                            |  ((uint32_t)(rgb)        & 0xFF) >> 3 ))

#define SFX_SELECT  "sel:d=32,o=7,b=320:c"
#define SFX_PLACE   "place:d=24,o=6,b=280:e5"
#define SFX_WIN     "win:d=16,o=5,b=220:c,e,g,c6"
#define SFX_DRAW    "draw:d=12,o=5,b=200:g,e,c"

#define GAP         4
#define TOP_H       40   // 棋盘区顶部状态条占用的逻辑高度

#define BOARD_MAX 5            // 最大 5x5
#define BOARD_CELLS (BOARD_MAX * BOARD_MAX)

// ── 状态 ─────────────────────────────────────────────────────────
enum { TTT_CELL_EMPTY = 0, TTT_X = 1, TTT_O = 2 };
enum { TTT_SETUP = 0, TTT_PLAY, TTT_DONE };
enum { TTT_VSCPU = 0, TTT_VSP2 };

// 设置菜单行(0=对手 1=棋盘 2=音量 3=开始)
enum { ROW_OPPONENT = 0, ROW_BOARD, ROW_VOLUME, ROW_START };
#define ROW_COUNT 4

typedef struct {
    bsp_btn_t btn;
    bsp_btn_ev_t ev;
} ttt_input_t;

// 3 连候选线段[a][b][c]
static int  s_tris[BOARD_CELLS * 4][3];
static int  s_tris_cnt;

static uint8_t  s_board[BOARD_CELLS];
static int      s_n;             // 当前棋盘边长 3/4/5
static int      s_state;         // TTT_SETUP / TTT_PLAY / TTT_DONE
static int      s_mode;          // TTT_VSCPU / TTT_VSP2
static int      s_cursor;        // 当前选中格
static int      s_turn;          // TTT_X / TTT_O
static int      s_winner;        // 0=无 1/2=胜者 3=平局
static int      s_winline[3];    // 获胜的三格
static int      s_setup_sel;     // 设置菜单光标行
static int      s_edit_row;      // -1=导航, >=0=正在编辑的行
static uint8_t  s_volume;
static bool     s_dirty;

static lv_obj_t      *s_scr;
static lv_obj_t      *s_canvas;
static lv_obj_t      *s_status_lbl;     // 对局顶栏
static lv_obj_t      *s_hint_lbl;       // 对局底部提示
static lv_obj_t      *s_title_lbl;      // 设置屏标题
static lv_obj_t      *s_opt_pnl[ROW_COUNT];
static lv_obj_t      *s_opt_lbl[ROW_COUNT];
static lv_draw_buf_t *s_pf_buf;
static uint16_t      *s_fb;
static lv_image_dsc_t s_fb_img;
static lv_timer_t    *s_timer;
static QueueHandle_t  s_input_queue;

static uint32_t s_rng = 0x12345678;
static bool s_nvs_inited = false;

static const char *TAG = "ttt";

static void update_status_text(void);   // forward
static void update_hint_text(void);     // forward

// ── NVS 持久化(音量/棋盘/对手)────────────────────────────────────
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
    s_volume = 70; s_n = 3; s_mode = TTT_VSCPU;
    ensure_nvs();
    if (!s_nvs_inited) return;
    nvs_handle_t h;
    if (nvs_open("ttt", NVS_READONLY, &h) == ESP_OK) {
        uint8_t v;
        if (nvs_get_u8(h, "vol", &v) == ESP_OK) s_volume = v;
        if (nvs_get_u8(h, "size", &v) == ESP_OK && (v == 3 || v == 4 || v == 5)) s_n = v;
        if (nvs_get_u8(h, "mode", &v) == ESP_OK && (v == TTT_VSCPU || v == TTT_VSP2)) s_mode = v;
        nvs_close(h);
    }
}

static void save_settings(void) {
    if (!s_nvs_inited) return;
    nvs_handle_t h;
    if (nvs_open("ttt", NVS_READWRITE, &h) == ESP_OK) {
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

// ── 像素写入(目标 RGB565)────────────────────────────────────────
static inline void px(int x, int y, uint16_t c) {
    if (!s_fb) return;
    if ((uint16_t)x >= TTT_PF_W || (uint16_t)y >= TTT_PF_H) return;
    s_fb[(uint32_t)y * TTT_PF_W + x] = c;
}

static void fill_rect(int x, int y, int w, int h, uint16_t c) {
    if (!s_fb) return;
    for (int j = 0; j < h; j++) {
        int yy = y + j;
        if (yy < 0 || yy >= TTT_PF_H) continue;
        for (int i = 0; i < w; i++) {
            int xx = x + i;
            if (xx < 0 || xx >= TTT_PF_W) continue;
            s_fb[(uint32_t)yy * TTT_PF_W + xx] = c;
        }
    }
}

static void draw_line(int x0, int y0, int x1, int y1, uint16_t c) {
    int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
    int dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    for (;;) {
        px(x0, y0, c);
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

static void draw_ring(int cx, int cy, int r, uint16_t c) {
    for (int y = cy - r; y <= cy + r; y++) {
        for (int x = cx - r; x <= cx + r; x++) {
            int d2 = (x - cx) * (x - cx) + (y - cy) * (y - cy);
            int ri = r * r, ro = (r + 2) * (r + 2);
            if (d2 >= ri && d2 <= ro) px(x, y, c);
        }
    }
}

// 棋盘几何(自适应边长;画布 180x240)
static void board_geometry(int *gx, int *gy, int *cell) {
    int N = s_n;
    int availH = TTT_PF_W - 12;            // 横向留 6px 边距
    int availV = TTT_PF_H - TOP_H - 24;    // 纵向:顶条 40 + 底提示 24
    int fit = availH < availV ? availH : availV;
    int c_ = (fit - (N - 1) * GAP) / N;
    if (c_ < 8) c_ = 8;
    int side = N * c_ + (N - 1) * GAP;
    *gx = (TTT_PF_W - side) / 2;
    *gy = TOP_H + ((TTT_PF_H - TOP_H - 24 - side) / 2);
    *cell = c_;
}

static void cell_rect(int i, int *x, int *y, int *s) {
    int gx, gy, cell; board_geometry(&gx, &gy, &cell);
    int col = i % s_n, row = i / s_n;
    *x = gx + col * (cell + GAP);
    *y = gy + row * (cell + GAP);
    *s = cell;
}

static void draw_symbol(int i) {
    uint8_t m = s_board[i];
    if (m == TTT_CELL_EMPTY) return;
    int x, y, s; cell_rect(i, &x, &y, &s);
    int cx = x + s / 2, cy = y + s / 2;
    uint16_t col = (m == TTT_X) ? C565(COLOR_X) : C565(COLOR_O);
    if (m == TTT_X) {
        int m2 = (s > 40) ? 12 : (s > 28 ? 9 : 6);
        draw_line(x + m2, y + m2, x + s - m2, y + s - m2, col);
        draw_line(x + s - m2, y + m2, x + m2, y + s - m2, col);
    } else {
        draw_ring(cx, cy, (s / 2) - (s > 40 ? 8 : 5), col);
    }
}

static void render(void) {
    if (!s_fb || s_state == TTT_SETUP) return;
    for (uint32_t i = 0; i < (uint32_t)TTT_PF_W * TTT_PF_H; i++) s_fb[i] = C565(COLOR_BG);

    // 顶部状态条
    fill_rect(0, 0, TTT_PF_W, TOP_H, C565(0x10203A));

    int gx, gy, cell; board_geometry(&gx, &gy, &cell);
    int side = s_n * cell + (s_n - 1) * GAP;
    // 棋盘外框(网格线)
    fill_rect(gx, gy, side, side, C565(0x2A4A70));

    // 格 + 棋子
    for (int i = 0; i < s_n * s_n; i++) {
        int x, y, s; cell_rect(i, &x, &y, &s);
        // 获胜格:绿色底
        bool iswin = (s_winner == 1 || s_winner == 2) &&
                     (i == s_winline[0] || i == s_winline[1] || i == s_winline[2]);
        fill_rect(x, y, s, s, C565(iswin ? 0x163B28 : COLOR_CELL));
        draw_symbol(i);
    }

    // 光标高亮(PLAY 态且未结束)
    if (s_state == TTT_PLAY) {
        int x, y, s; cell_rect(s_cursor, &x, &y, &s);
        fill_rect(x - 2, y - 2, s + 4, 2, C565(COLOR_CURSOR));
        fill_rect(x - 2, y + s, s + 4, 2, C565(COLOR_CURSOR));
        fill_rect(x - 2, y, 2, s, C565(COLOR_CURSOR));
        fill_rect(x + s, y, 2, s, C565(COLOR_CURSOR));
    }
}

// ── 3 连候选线段构建 ─────────────────────────────────────────────
static void build_tris(void) {
    int N = s_n, t = 0;
    // 水平
    for (int r = 0; r < N; r++)
        for (int c = 0; c + 2 < N; c++) { s_tris[t][0] = r * N + c; s_tris[t][1] = r * N + c + 1; s_tris[t][2] = r * N + c + 2; t++; }
    // 垂直
    for (int c = 0; c < N; c++)
        for (int r = 0; r + 2 < N; r++) { s_tris[t][0] = r * N + c; s_tris[t][1] = (r + 1) * N + c; s_tris[t][2] = (r + 2) * N + c; t++; }
    // 右下对角线
    for (int r = 0; r + 2 < N; r++)
        for (int c = 0; c + 2 < N; c++) { s_tris[t][0] = r * N + c; s_tris[t][1] = (r + 1) * N + c + 1; s_tris[t][2] = (r + 2) * N + c + 2; t++; }
    // 左下对角线
    for (int r = 0; r + 2 < N; r++)
        for (int c = 2; c < N; c++) { s_tris[t][0] = r * N + c; s_tris[t][1] = (r + 1) * N + c - 1; s_tris[t][2] = (r + 2) * N + c - 2; t++; }
    s_tris_cnt = t;
}

// ── 胜负检测 ─────────────────────────────────────────────────────
// 返回 0=未结束 1/2=胜者 3=平局
static int check_result(void) {
    for (int t = 0; t < s_tris_cnt; t++) {
        uint8_t a = s_board[s_tris[t][0]], b = s_board[s_tris[t][1]], c = s_board[s_tris[t][2]];
        if (a != TTT_CELL_EMPTY && a == b && b == c) {
            s_winline[0] = s_tris[t][0]; s_winline[1] = s_tris[t][1]; s_winline[2] = s_tris[t][2];
            return a;
        }
    }
    for (int i = 0; i < s_n * s_n; i++) if (s_board[i] == TTT_CELL_EMPTY) return 0;
    return 3;
}

static uint32_t rng_next(void) {
    s_rng = s_rng * 1664525u + 1013904223u;
    return s_rng;
}

// ── AI 落子(O 方)─────────────────────────────────────────────────
static int ai_move(void) {
    int total = s_n * s_n;
    // 1. 能赢则赢
    for (int t = 0; t < s_tris_cnt; t++) {
        int empty = -1, cntO = 0;
        for (int k = 0; k < 3; k++) {
            int i = s_tris[t][k];
            if (s_board[i] == TTT_O) cntO++;
            else if (s_board[i] == TTT_CELL_EMPTY) empty = i;
            else { empty = -1; break; }
        }
        if (cntO == 2 && empty >= 0) return empty;
    }
    // 2. 能堵则堵
    for (int t = 0; t < s_tris_cnt; t++) {
        int empty = -1, cntX = 0;
        for (int k = 0; k < 3; k++) {
            int i = s_tris[t][k];
            if (s_board[i] == TTT_X) cntX++;
            else if (s_board[i] == TTT_CELL_EMPTY) empty = i;
            else { empty = -1; break; }
        }
        if (cntX == 2 && empty >= 0) return empty;
    }
    // 3. 贴近中心的空格(评分取最大,平手随机)
    int cc = s_n / 2;
    int best = -1, bestScore = -1 << 30;
    for (int i = 0; i < total; i++) {
        if (s_board[i] != TTT_CELL_EMPTY) continue;
        int col = i % s_n, row = i / s_n;
        int score = -(abs(col - cc) + abs(row - cc));
        // 平手用随机打破,避免每次都相同
        if (score > bestScore || (score == bestScore && (rng_next() & 1))) {
            bestScore = score; best = i;
        }
    }
    return best;   // 全满时返回 -1,由调用方忽略
}

// ── 落子收尾 ─────────────────────────────────────────────────────
static void update_status_text(void) {
    const char *who;
    if (s_turn == TTT_X) who = "P1 X";
    else                 who = (s_mode == TTT_VSCPU) ? "CPU O" : "P2 O";
    lv_label_set_text_fmt(s_status_lbl, "%s TURN", who);
}

static void update_hint_text(void) {
    lv_label_set_text(s_hint_lbl, "UP/DN MOVE  OK PLACE");
}

static void after_place(void) {
    int r = check_result();
    if (r != 0) {
        s_winner = r;
        if (r == 1 || r == 2) {
            lv_label_set_text(s_status_lbl, (s_mode == TTT_VSCPU)
                                ? ((r == 1) ? "YOU WIN!" : "CPU WINS")
                                : ((r == 1) ? "P1 X WINS!" : "P2 O WINS!"));
            play_evt(2);
        } else {
            lv_label_set_text(s_status_lbl, "DRAW");
            play_evt(3);
        }
        lv_label_set_text(s_hint_lbl, "OK RESTART");
        s_state = TTT_DONE;
    } else {
        s_turn = (s_turn == TTT_X) ? TTT_O : TTT_X;
        update_status_text();
    }
    s_dirty = true;
}

static void do_place(int cell) {
    if (cell < 0 || s_board[cell] != TTT_CELL_EMPTY) return;
    s_board[cell] = (uint8_t)s_turn;
    play_evt(1);
    after_place();
}

static void reset_board(void) {
    build_tris();
    s_rng = (uint32_t)esp_timer_get_time();
    for (int i = 0; i < s_n * s_n; i++) s_board[i] = TTT_CELL_EMPTY;
    s_cursor = 0;
    s_winner = 0;
    s_turn = TTT_X;
    s_dirty = true;
}

// 光标移动,自动跳过已占用格
static void move_cursor(int step) {
    int total = s_n * s_n, guard = 0;
    do {
        s_cursor = (s_cursor + step + total) % total;
    } while (++guard <= total && s_board[s_cursor] != TTT_CELL_EMPTY);
}

// ── 设置菜单刷新 ─────────────────────────────────────────────────
static void setup_refresh(void) {
    const char *opp = (s_mode == TTT_VSCPU) ? "VS CPU" : "2 PLAYERS";
    char b[16]; snprintf(b, sizeof(b), "%d x %d", s_n, s_n);
    char v[16]; snprintf(v, sizeof(v), "VOLUME  %d%%", s_volume);

    lv_label_set_text_fmt(s_opt_lbl[ROW_OPPONENT], "OPPONENT: %s", opp);
    lv_label_set_text_fmt(s_opt_lbl[ROW_BOARD],    "BOARD: %s", b);
    lv_label_set_text(s_opt_lbl[ROW_VOLUME], v);
    // 开始行:编辑态显示 "<",否则显示空格对齐
    lv_label_set_text_fmt(s_opt_lbl[ROW_START],    "%c START %c",
                          (s_edit_row == ROW_START) ? '<' : ' ', (s_edit_row == ROW_START) ? '>' : ' ');

    for (int i = 0; i < ROW_COUNT; i++) {
        bool sel = (i == s_setup_sel);
        ui_pixel_set_selected(s_opt_pnl[i], sel, true);
    }
}

// ── 输入处理(在 lv_timer 上下文,持锁)────────────────────────────
static void handle_key(bsp_btn_t btn, bsp_btn_ev_t ev) {
    if (btn != BSP_BTN_OK && btn != BSP_BTN_UP && btn != BSP_BTN_DOWN) return;
    if (ev != BSP_BTN_CLICK) return;

    if (s_state == TTT_SETUP) {
        if (s_edit_row >= 0) {
            // 编辑态:UP/DOWN 改值,OK 返回导航
            if (btn == BSP_BTN_UP || btn == BSP_BTN_DOWN) {
                int d = (btn == BSP_BTN_UP) ? -1 : 1;
                if (s_edit_row == ROW_OPPONENT) {
                    s_mode = (s_mode == TTT_VSCPU) ? TTT_VSP2 : TTT_VSCPU;
                } else if (s_edit_row == ROW_BOARD) {
                    if (d < 0) s_n = (s_n == 3) ? 5 : (s_n == 4 ? 3 : 4);
                    else       s_n = (s_n == 5) ? 3 : s_n + 1;
                } else if (s_edit_row == ROW_VOLUME) {
                    int nv = (int)s_volume + d * 10;
                    if (nv < 0) nv = 0;
                    if (nv > 100) nv = 100;
                    s_volume = (uint8_t)nv;
                    apply_volume();
                }
                play_evt(0);
                setup_refresh();
            } else if (btn == BSP_BTN_OK) {
                s_edit_row = -1;
                setup_refresh();
                // OK 在 START 行编辑确认 = 返回导航即可(开始动作在导航态触发)
            }
        } else {
            // 导航态:UP/DOWN 在 4 行间移动(含 START),OK 选中项
            if (btn == BSP_BTN_UP)      { s_setup_sel = (s_setup_sel + ROW_COUNT - 1) % ROW_COUNT; setup_refresh(); play_evt(0); }
            else if (btn == BSP_BTN_DOWN) { s_setup_sel = (s_setup_sel + 1) % ROW_COUNT; setup_refresh(); play_evt(0); }
            else if (btn == BSP_BTN_OK) {
                if (s_setup_sel == ROW_START) {
                    // 开始游戏
                    save_settings();
                    for (int i = 0; i < ROW_COUNT; i++) {
                        lv_obj_add_flag(s_opt_pnl[i], LV_OBJ_FLAG_HIDDEN);
                    }
                    lv_obj_add_flag(s_title_lbl, LV_OBJ_FLAG_HIDDEN);
                    lv_obj_remove_flag(s_canvas, LV_OBJ_FLAG_HIDDEN);
                    lv_obj_remove_flag(s_status_lbl, LV_OBJ_FLAG_HIDDEN);
                    lv_obj_remove_flag(s_hint_lbl, LV_OBJ_FLAG_HIDDEN);
                    reset_board();
                    update_status_text();
                    update_hint_text();
                    s_state = TTT_PLAY;
                    s_dirty = true;
                    play_evt(1);
                } else {
                    s_edit_row = s_setup_sel;
                    setup_refresh();
                    play_evt(0);
                }
            }
        }
        return;
    }

    if (s_state == TTT_DONE) {
        if (btn == BSP_BTN_OK) {
            reset_board();
            update_status_text();
            update_hint_text();
            s_state = TTT_PLAY;
            play_evt(0);
        }
        return;
    }

    // TTT_PLAY
    if (btn == BSP_BTN_UP)       { move_cursor(-1); s_dirty = true; play_evt(0); }
    else if (btn == BSP_BTN_DOWN){ move_cursor(1);  s_dirty = true; play_evt(0); }
    else if (btn == BSP_BTN_OK)  { do_place(s_cursor); }

    // VS CPU:轮到 CPU 且未结束
    if (s_mode == TTT_VSCPU && s_state == TTT_PLAY && s_turn == TTT_O) {
        int m = ai_move();
        if (m >= 0) do_place(m);
    }
}

static void timer_cb(lv_timer_t *timer) {
    (void)timer;
    ttt_input_t input;
    while (s_input_queue && xQueueReceive(s_input_queue, &input, 0) == pdTRUE)
        handle_key(input.btn, input.ev);

    if (s_dirty) {
        s_dirty = false;
        render();
        if (s_canvas) lv_obj_invalidate(s_canvas);
    }
}

// ── demo 接口 ─────────────────────────────────────────────────────
void demo_ttt_enter(void) {
    s_input_queue = xQueueCreate(8, sizeof(ttt_input_t));
    if (!s_input_queue) ESP_LOGE(TAG, "input queue allocation failed");
    s_state = TTT_SETUP;
    s_setup_sel = 0;
    s_edit_row = -1;
    s_winner = 0;
    s_dirty = false;
    load_settings();

    if (bsp_audio_set_format(16000, 16, 1) == ESP_OK && rtttl_player_start() == ESP_OK) {
        // 音频就绪
    } else {
        ESP_LOGW(TAG, "audio unavailable, game runs silent");
    }
    apply_volume();

    s_scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_scr, lv_color_hex(COLOR_BG), 0);
    lv_obj_set_style_bg_opa(s_scr, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_scr, 0, 0);
    lv_obj_set_style_pad_all(s_scr, 0, 0);
    lv_obj_clear_flag(s_scr, LV_OBJ_FLAG_SCROLLABLE);

    // 设置屏标题
    s_title_lbl = label_create(s_scr, &lv_font_montserrat_20, COLOR_TEXT, 0, 0);
    lv_obj_set_style_text_align(s_title_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(s_title_lbl, 240);
    lv_label_set_text(s_title_lbl, "TIC-TAC-TOE");
    lv_obj_align(s_title_lbl, LV_ALIGN_TOP_MID, 0, 34);

    // 设置菜单
    static const int rows_y[ROW_COUNT] = { 76, 126, 176, 236 };
    for (int i = 0; i < ROW_COUNT; i++) {
        s_opt_pnl[i] = ui_pixel_panel_create(s_scr, 12, rows_y[i], 216, 44, 0x1A3A5C);
        s_opt_lbl[i] = lv_label_create(s_opt_pnl[i]);
        lv_obj_set_style_text_font(s_opt_lbl[i], &lv_font_montserrat_16, 0);
        lv_obj_set_style_text_color(s_opt_lbl[i], lv_color_hex(COLOR_TEXT), 0);
        lv_obj_center(s_opt_lbl[i]);
    }
    setup_refresh();

    // 棋盘画布(初始隐藏)
    s_fb = NULL;
    s_pf_buf = lv_draw_buf_create(TTT_PF_W, TTT_PF_H, LV_COLOR_FORMAT_RGB565, 0);
    if (!s_pf_buf) ESP_LOGE(TAG, "画布缓冲分配失败(%dx%d)", TTT_PF_W, TTT_PF_H);
    else s_fb = (uint16_t *)s_pf_buf->data;

    s_canvas = lv_image_create(s_scr);
    lv_obj_set_size(s_canvas, 240, 320);
    lv_obj_set_pos(s_canvas, 0, 0);
    lv_image_set_inner_align(s_canvas, LV_IMAGE_ALIGN_STRETCH);
    lv_image_set_antialias(s_canvas, false);
    if (s_fb) {
        memset(&s_fb_img, 0, sizeof(s_fb_img));
        s_fb_img.header.magic  = LV_IMAGE_HEADER_MAGIC;
        s_fb_img.header.cf     = LV_COLOR_FORMAT_RGB565;
        s_fb_img.header.flags  = 0;
        s_fb_img.header.w      = TTT_PF_W;
        s_fb_img.header.h      = TTT_PF_H;
        s_fb_img.header.stride = TTT_PF_W * 2;
        s_fb_img.data_size     = (uint32_t)TTT_PF_W * TTT_PF_H * 2;
        s_fb_img.data          = (const uint8_t *)s_fb;
        lv_image_set_src(s_canvas, &s_fb_img);
    }
    lv_obj_add_flag(s_canvas, LV_OBJ_FLAG_HIDDEN);

    // 对局顶栏状态(初始隐藏)
    s_status_lbl = lv_label_create(s_scr);
    lv_obj_set_style_text_font(s_status_lbl, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_align(s_status_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(s_status_lbl, 240);
    lv_obj_set_style_text_color(s_status_lbl, lv_color_hex(COLOR_TEXT), 0);
    lv_obj_align(s_status_lbl, LV_ALIGN_TOP_MID, 0, 10);
    lv_obj_add_flag(s_status_lbl, LV_OBJ_FLAG_HIDDEN);

    // 对局底部提示(初始隐藏)
    s_hint_lbl = lv_label_create(s_scr);
    lv_obj_set_style_text_font(s_hint_lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_align(s_hint_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(s_hint_lbl, 240);
    lv_obj_set_style_text_color(s_hint_lbl, lv_color_hex(COLOR_DIM), 0);
    lv_obj_align(s_hint_lbl, LV_ALIGN_BOTTOM_MID, 0, -6);
    lv_obj_add_flag(s_hint_lbl, LV_OBJ_FLAG_HIDDEN);

    s_timer = lv_timer_create(timer_cb, 30, NULL);
    lv_screen_load(s_scr);
}

void demo_ttt_exit(void) {
    rtttl_player_stop();
    if (s_timer) { lv_timer_delete(s_timer); s_timer = NULL; }
    if (s_scr) { lv_obj_delete(s_scr); s_scr = NULL; }
    if (s_input_queue) { vQueueDelete(s_input_queue); s_input_queue = NULL; }
    if (s_pf_buf) { lv_draw_buf_destroy(s_pf_buf); s_pf_buf = NULL; }
    s_fb = NULL;
    s_canvas = s_status_lbl = s_hint_lbl = s_title_lbl = NULL;
    for (int i = 0; i < ROW_COUNT; i++) { s_opt_pnl[i] = NULL; s_opt_lbl[i] = NULL; }
}

void demo_ttt_key(bsp_btn_t btn, bsp_btn_ev_t ev) {
    if (!s_input_queue) return;
    ttt_input_t input = { .btn = btn, .ev = ev };
    if (xQueueSend(s_input_queue, &input, 0) != pdTRUE)
        ESP_LOGW(TAG, "input queue full: btn=%d ev=%d", btn, ev);
}