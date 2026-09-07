// main/main.c —— Wolf.Shi: 新首页(时间/电量/Token/双卡片) + 二级菜单。
//
// 按键语义(全局统一):
//   上/下 短按   首页=切换选中项;菜单中=移动选中项;演示页中=该页自定义
//   确定  短按   首页=进入选中项;菜单中=进入选中项;演示页中=该页自定义
//   确定  长按   演示页中=返回首页;二级菜单中=返回首页
#include "bsp_i2c.h"
#include "bsp_display.h"
#include "bsp_button.h"
#include "bsp_audio.h"
#include "bsp_battery.h"
#include "bsp_pins.h"
#include "demo.h"
#include "ui_pixel.h"
#include "lvgl.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "driver/rtc_io.h"
#include <time.h>
#include <sys/time.h>
#include "wifi_http.h"   /* wifi_http_restore_tz/time: 开机恢复时区与上次同步时间 */
#include <stdio.h>
#include <string.h>

static const char *TAG = "main";

// ── 演示页注册表 ──────────────────────────────────────────────────
static const demo_entry_t DEMOS[] = {
    { "Display",   demo_display_enter, demo_display_exit, demo_display_key },
    { "Button",    demo_button_enter,  demo_button_exit,  demo_button_key  },
    { "Audio",     demo_audio_enter,   demo_audio_exit,   demo_audio_key   },
    { "Battery",   demo_battery_enter, demo_battery_exit, demo_battery_key },
    { "Shooter",   demo_shooter_enter, demo_shooter_exit, demo_shooter_key },
    { "Set Time",  demo_settime_enter, demo_settime_exit, demo_settime_key },
    { "RetireCalc",demo_retire_calc_enter, demo_retire_calc_exit, demo_retire_calc_key },
    { "Breakout",  demo_breakout_enter, demo_breakout_exit, demo_breakout_key },
    { "TicTacToe", demo_ttt_enter,    demo_ttt_exit,     demo_ttt_key     },
    { "Gomoku",    demo_gomoku_enter,  demo_gomoku_exit,  demo_gomoku_key  },
    { "Reversi",   demo_reversi_enter, demo_reversi_exit, demo_reversi_key  },
    { "SoundMeter",demo_soundmeter_enter, demo_soundmeter_exit, demo_soundmeter_key },
    { "PPT Remote",demo_ppt_enter, demo_ppt_exit, demo_ppt_key },
    { "Badge",     demo_badge_enter, demo_badge_exit, demo_badge_key },
    { "Albums",    demo_albums_enter, demo_albums_exit, demo_albums_key },
};
#define DEMO_COUNT (sizeof(DEMOS) / sizeof(DEMOS[0]))
static bool s_ok[DEMO_COUNT];
// 索引表:0 Display / 1 Button / 2 Audio / 3 Battery / 4 Shooter / 5 SetTime
//        6 RetireCalc / 7 Breakout / 8 TicTacToe / 9 Gomoku / 10 Reversi
//        11 SoundMeter / 12 PPT Remote / 13 Badge / 14 Albums
#define ALBUMS_DEMO_IDX 14   // 相册是首页左下角直接进入的演示页(不经过二级菜单)

// ── 二级菜单分组 ──────────────────────────────────────────────────
static const int SETTINGS_IDX[] = {0, 1, 2, 3, 5};
static const int GAMES_IDX[]    = {4, 7, 8, 9, 10};   // Shooter / Breakout / TicTacToe / Gomoku / Reversi
static const int PROGRAMS_IDX[] = {6, 11, 12, 13};            // RetireCalc(养老金计算) / SoundMeter(分贝仪) / PPT Remote / Badge(电子工牌)
#define SETTINGS_COUNT ((int)(sizeof(SETTINGS_IDX) / sizeof(SETTINGS_IDX[0])))
#define GAMES_COUNT    ((int)(sizeof(GAMES_IDX) / sizeof(GAMES_IDX[0])))
#define PROGRAMS_COUNT ((int)(sizeof(PROGRAMS_IDX) / sizeof(PROGRAMS_IDX[0])))

// 首页四卡片:左上 GAMES / 右上 PROGRAMS / 左下 ALBUMS / 右下 SETTINGS
// 枚举值 == 卡片数组索引(即屏幕方向:0左上,1右上,2左下,3右下)
typedef enum { HOME_GAMES = 0, HOME_PROGRAMS, HOME_ALBUMS, HOME_SETTINGS } home_sel_t;
#define HOME_CARDS 4

// ── 首页 UI 元素 ──────────────────────────────────────────────────
// 马卡龙配色(柔和粉彩,配深色底保证可读)
#define MC_MINT   0x8FE8C8   // 薄荷绿
#define MC_LAV    0xC7B8EA   // 淡紫
#define MC_PEACH  0xFFC7A5   // 蜜桃
#define MC_CREAM  0xFFF5D1   // 奶油
#define MC_PINK   0xFFC1CC   // 樱粉

static lv_obj_t *s_home_scr;
static lv_obj_t *s_time_label;
static lv_obj_t *s_weekday_label;
static lv_obj_t *s_batt_label;
static lv_obj_t *s_batt_body;   // 电池外框
static lv_obj_t *s_batt_fill;   // 电池内部绿色填充条
static lv_obj_t *s_logo_label;      // 名字 Wolf.Shi(右侧)
static lv_obj_t *s_homepage_label;  // HomePage(名字下方)
static lv_obj_t *s_github_label;    // GitHub(HomePage下方)
static lv_obj_t *s_fw_label;        // Firmware版本号(GitHub下方,编译时间)
static lv_obj_t *s_avatar;          // 卡通头像(左侧)
static lv_obj_t *s_cards[HOME_CARDS];      // GAMES / SETTINGS / WIFI / PROGRAMS
static lv_obj_t *s_card_rows[HOME_CARDS];  // 卡片文字
static lv_obj_t *s_card_icons[HOME_CARDS]; // 卡片图标
static home_sel_t s_home_sel = HOME_GAMES;

// ── 二级菜单状态 ──────────────────────────────────────────────────
typedef enum { LVL_HOME, LVL_SUB } menu_lvl_t;
// 子菜单种类:对应首页四卡片
typedef enum { SUB_GAMES = 0, SUB_SETTINGS, SUB_WIFI, SUB_PROGRAMS } sub_menu_t;
static menu_lvl_t s_level = LVL_HOME;
static int  s_sub_sel  = 0;
static int  s_active   = -1;
static sub_menu_t s_sub_kind = SUB_GAMES;

static lv_obj_t *s_sub_scr;
static lv_obj_t *s_sub_cards[8];
static lv_obj_t *s_sub_rows[8];

// ── 时间更新 ──────────────────────────────────────────────────────
// ── Firmware 版本号:用编译时间(__DATE__/__TIME__)生成 "Fireware:YYYYMMDDHHMM" ─
static const char *fw_version_string(void) {
    // 每次编译预处理器都会更新 __DATE__(如 "Aug 31 2026")与 __TIME__(如 "17:15:00")
    static const char *mon_names[] = {"Jan","Feb","Mar","Apr","May","Jun",
                                      "Jul","Aug","Sep","Oct","Nov","Dec"};
    static char ver[32];
    char m[4];
    int day = 0, year = 0, hh = 0, mm = 0, ss = 0;
    int month_idx = 0, i;

    if (sscanf(__DATE__, "%3s %d %d", m, &day, &year) == 3) {
        for (i = 0; i < 12; i++) {
            if (memcmp(m, mon_names[i], 3) == 0) { month_idx = i + 1; break; }
        }
        if (sscanf(__TIME__, "%d:%d:%d", &hh, &mm, &ss) != 3) { hh = 0; mm = 0; }
        snprintf(ver, sizeof(ver), "Fireware:%04d%02d%02d%02d%02d",
                 year, month_idx, day, hh, mm);
    } else {
        snprintf(ver, sizeof(ver), "Fireware:000000000000");
    }
    return ver;
}

static void update_time(void) {
    if (!s_time_label || !s_weekday_label) return;
    time_t now = time(NULL);
    struct tm t;
    localtime_r(&now, &t);
    static const char *wd[] = {"SUN","MON","TUE","WED","THU","FRI","SAT"};
    lv_label_set_text_fmt(s_time_label, "%02d:%02d", t.tm_hour, t.tm_min);
    lv_label_set_text(s_weekday_label, wd[t.tm_wday]);
}

static void update_battery(void) {
    if (!s_batt_label) return;
    int soc = bsp_battery_soc_est();
    if (soc < 0) lv_label_set_text(s_batt_label, "--%");   // 读不到(芯片/电压都无),如实显示
    else         lv_label_set_text_fmt(s_batt_label, "%d%%", soc);

    // 电池图标:内部绿色填充条宽度随电量,电量低(<=20%)用蜜桃色警示,未知(--%)填充隐藏
    if (s_batt_fill) {
        int clamp = soc < 0 ? 0 : (soc > 100 ? 100 : soc);
        int w = (clamp * 14 + 99) / 100;   // 内部可填充宽度 14,取整
        if (w < 0) w = 0;
        lv_obj_set_width(s_batt_fill, w);
        uint32_t color = (soc >= 0 && soc <= 20) ? 0xFF9A6B : 0x35F0A6;  // 低电用蜜桃橙,正常薄荷绿
        lv_obj_set_style_bg_color(s_batt_fill, lv_color_hex(color), 0);
    }
}

// ── 首页构建 ──────────────────────────────────────────────────────
// 四卡片均可导航到选中
static const home_sel_t HOME_NAV[] = { HOME_GAMES, HOME_PROGRAMS, HOME_SETTINGS, HOME_ALBUMS };
#define HOME_NAV_COUNT ((int)(sizeof(HOME_NAV) / sizeof(HOME_NAV[0])))

static void force_whole_redraw(void) {
    /* 相册等演示用 esp_lcd_panel_draw_bitmap 直接写屏、绕过 LVGL,导致 LVGL 的显示缓冲
     * 残留上一画面。页面切换/进入新演示后强制整屏重绘,避免深蓝色块/黑屏等残留。 */
    lv_obj_invalidate(lv_screen_active());
    lv_refr_now(lv_display_get_default());
}

static void home_refresh(void) {
    update_time();
    update_battery();
    for (int i = 0; i < HOME_CARDS; i++) {
        ui_pixel_set_selected(s_cards[i], (int)s_home_sel == i, true);
    }
}

static void home_move(int dir) {
    int cur = 0;
    for (int i = 0; i < HOME_NAV_COUNT; i++) {
        if (HOME_NAV[i] == s_home_sel) { cur = i; break; }
    }
    cur = (cur + dir + HOME_NAV_COUNT) % HOME_NAV_COUNT;
    s_home_sel = HOME_NAV[cur];
    home_refresh();
}

static void home_build(void) {
    if (s_home_scr) { lv_obj_delete(s_home_scr); s_home_scr = NULL; }

    // 深色背景
    s_home_scr = lv_obj_create(NULL);
    lv_obj_set_size(s_home_scr, 240, 320);
    lv_obj_set_style_bg_color(s_home_scr, lv_color_hex(0x0D1B2A), 0);
    lv_obj_set_style_bg_opa(s_home_scr, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(s_home_scr, 0, 0);
    lv_obj_set_style_border_width(s_home_scr, 0, 0);
    lv_obj_clear_flag(s_home_scr, LV_OBJ_FLAG_SCROLLABLE);

    // ── 上方信息区(统一底色条):时间 | 星期 | 剩余电量 | 电池图标,同字号同行高,颜色各异 ──
    lv_obj_t *top_bar = lv_obj_create(s_home_scr);
    lv_obj_remove_flag(top_bar, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(top_bar, 0, 0);
    lv_obj_set_size(top_bar, 240, 28);
    lv_obj_set_style_bg_color(top_bar, lv_color_hex(0x1A2F45), 0);
    lv_obj_set_style_bg_opa(top_bar, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(top_bar, 0, 0);
    lv_obj_set_style_border_width(top_bar, 0, 0);
    lv_obj_set_style_pad_all(top_bar, 0, 0);

    s_time_label = lv_label_create(top_bar);
    lv_obj_set_style_text_font(s_time_label, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_time_label, lv_color_hex(MC_MINT), 0);
    lv_obj_align(s_time_label, LV_ALIGN_LEFT_MID, 10, 0);

    s_weekday_label = lv_label_create(top_bar);
    lv_obj_set_style_text_font(s_weekday_label, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_weekday_label, lv_color_hex(MC_LAV), 0);
    lv_obj_align(s_weekday_label, LV_ALIGN_LEFT_MID, 60, 0);

    // 电池图标(最右,与电量文字紧邻在左)
    s_batt_body = lv_obj_create(top_bar);
    lv_obj_remove_flag(s_batt_body, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(s_batt_body, 26, 13);
    lv_obj_set_style_bg_color(s_batt_body, lv_color_hex(0x0D1B2A), 0);
    lv_obj_set_style_radius(s_batt_body, 3, 0);
    lv_obj_set_style_border_color(s_batt_body, lv_color_hex(0x66748A), 0);
    lv_obj_set_style_border_width(s_batt_body, 2, 0);
    lv_obj_set_style_pad_all(s_batt_body, 0, 0);
    lv_obj_align(s_batt_body, LV_ALIGN_RIGHT_MID, -10, 0);

    // 正极凸起
    lv_obj_t *batt_cap = lv_obj_create(s_batt_body);
    lv_obj_remove_flag(batt_cap, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(batt_cap, 4, 4);
    lv_obj_set_style_bg_color(batt_cap, lv_color_hex(0x66748A), 0);
    lv_obj_set_style_radius(batt_cap, 1, 0);
    lv_obj_set_style_border_width(batt_cap, 0, 0);
    lv_obj_align(batt_cap, LV_ALIGN_TOP_LEFT, -4, 2);

    // 内部填充条(update_battery 里动态改宽度和颜色)
    s_batt_fill = lv_obj_create(s_batt_body);
    lv_obj_remove_flag(s_batt_fill, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(s_batt_fill, 14, 7);
    lv_obj_set_style_bg_color(s_batt_fill, lv_color_hex(0x35F0A6), 0);
    lv_obj_set_style_radius(s_batt_fill, 1, 0);
    lv_obj_set_style_border_width(s_batt_fill, 0, 0);
    lv_obj_set_style_pad_all(s_batt_fill, 0, 0);
    lv_obj_align(s_batt_fill, LV_ALIGN_LEFT_MID, 2, 0);

    // 剩余电量文字:紧贴电池图标左侧,字号与时间一致(16)
    s_batt_label = lv_label_create(top_bar);
    lv_obj_set_style_text_font(s_batt_label, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_batt_label, lv_color_hex(MC_PEACH), 0);
    lv_obj_align_to(s_batt_label, s_batt_body, LV_ALIGN_OUT_LEFT_MID, -2, 0);

    // ── 下方设备介绍区(统一底色块):左机器人 + 右 Wolf.Shi / 首页 / GitHub ──
    lv_obj_t *info = lv_obj_create(s_home_scr);
    lv_obj_remove_flag(info, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(info, 0, 28);
    lv_obj_set_size(info, 240, 116);  // 加高到容纳底部 Fireware 版本号,避免被裁剪
    lv_obj_set_style_bg_color(info, lv_color_hex(0x14263B), 0);
    lv_obj_set_style_bg_opa(info, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(info, 0, 0);
    lv_obj_set_style_border_width(info, 0, 0);
    lv_obj_set_style_pad_all(info, 0, 0);

    s_avatar = ui_pixel_avatar_create(info, 20, 6);

    s_logo_label = lv_label_create(info);
    lv_label_set_text(s_logo_label, "Wolf.Shi");
    lv_obj_set_style_text_font(s_logo_label, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(s_logo_label, lv_color_hex(MC_CREAM), 0);
    lv_obj_align(s_logo_label, LV_ALIGN_TOP_RIGHT, -16, 18);

    s_homepage_label = lv_label_create(info);
    lv_label_set_text(s_homepage_label, "www.wolfshi.ltd");
    lv_obj_set_style_text_font(s_homepage_label, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_homepage_label, lv_color_hex(MC_PINK), 0);
    lv_obj_align(s_homepage_label, LV_ALIGN_TOP_RIGHT, -16, 44);

    // GitHub 项目地址(HomePage 下方,薄荷绿)
    s_github_label = lv_label_create(info);
    lv_label_set_text(s_github_label, "github.com/shzh17365503");
    lv_obj_set_style_text_font(s_github_label, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_github_label, lv_color_hex(MC_MINT), 0);
    lv_obj_align(s_github_label, LV_ALIGN_TOP_RIGHT, -16, 70);

    // Firmware 版本号(GitHub 下方,用编译时间 @ 每次编译自动更新)
    s_fw_label = lv_label_create(info);
    lv_label_set_text(s_fw_label, fw_version_string());
    lv_obj_set_style_text_font(s_fw_label, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_fw_label, lv_color_hex(MC_PEACH), 0);
    lv_obj_align(s_fw_label, LV_ALIGN_TOP_RIGHT, -16, 92);

    // ── 四模块入口(整体下移,下方贴近屏幕底边仅留 6px):
    //    左上 GAMES / 右上 PROGRAMS / 左下 WIFI / 右下 SETTINGS
    // GAMES - 左上
    s_cards[0] = ui_pixel_panel_create(s_home_scr, 18, 178, 100, 64, 0x1A3A5C);
    s_card_icons[0] = lv_label_create(s_cards[0]);
    lv_label_set_text(s_card_icons[0], LV_SYMBOL_PLAY);
    lv_obj_set_style_text_font(s_card_icons[0], &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(s_card_icons[0], lv_color_hex(0x88CCFF), 0);
    lv_obj_align(s_card_icons[0], LV_ALIGN_TOP_MID, 0, 2);
    s_card_rows[0] = lv_label_create(s_cards[0]);
    lv_label_set_text(s_card_rows[0], "GAMES");
    lv_obj_set_style_text_font(s_card_rows[0], &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_card_rows[0], lv_color_hex(0xFFFFFF), 0);
    lv_obj_align(s_card_rows[0], LV_ALIGN_BOTTOM_MID, 0, -2);

    // PROGRAMS - 右上(养老金计算等工具)
    s_cards[1] = ui_pixel_panel_create(s_home_scr, 126, 178, 100, 64, 0x1A3A5C);
    s_card_icons[1] = lv_label_create(s_cards[1]);
    lv_label_set_text(s_card_icons[1], LV_SYMBOL_EDIT);
    lv_obj_set_style_text_font(s_card_icons[1], &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(s_card_icons[1], lv_color_hex(0x88CCFF), 0);
    lv_obj_align(s_card_icons[1], LV_ALIGN_TOP_MID, 0, 2);
    s_card_rows[1] = lv_label_create(s_cards[1]);
    lv_label_set_text(s_card_rows[1], "PROGRAMS");
    lv_obj_set_style_text_font(s_card_rows[1], &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_card_rows[1], lv_color_hex(0xFFFFFF), 0);
    lv_obj_align(s_card_rows[1], LV_ALIGN_BOTTOM_MID, 0, -2);

    // ALBUMS - 左下(相册:照片上传/浏览/轮播)
    s_cards[2] = ui_pixel_panel_create(s_home_scr, 18, 250, 100, 64, 0x1A3A5C);
    s_card_icons[2] = lv_label_create(s_cards[2]);
    lv_label_set_text(s_card_icons[2], LV_SYMBOL_IMAGE);
    lv_obj_set_style_text_font(s_card_icons[2], &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(s_card_icons[2], lv_color_hex(0x88CCFF), 0);
    lv_obj_align(s_card_icons[2], LV_ALIGN_TOP_MID, 0, 2);
    s_card_rows[2] = lv_label_create(s_cards[2]);
    lv_label_set_text(s_card_rows[2], "ALBUMS");
    lv_obj_set_style_text_font(s_card_rows[2], &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_card_rows[2], lv_color_hex(0xFFFFFF), 0);
    lv_obj_align(s_card_rows[2], LV_ALIGN_BOTTOM_MID, 0, -2);

    // SETTINGS - 右下
    s_cards[3] = ui_pixel_panel_create(s_home_scr, 126, 250, 100, 64, 0x1A3A5C);
    s_card_icons[3] = lv_label_create(s_cards[3]);
    lv_label_set_text(s_card_icons[3], LV_SYMBOL_SETTINGS);
    lv_obj_set_style_text_font(s_card_icons[3], &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(s_card_icons[3], lv_color_hex(0x88CCFF), 0);
    lv_obj_align(s_card_icons[3], LV_ALIGN_TOP_MID, 0, 2);
    s_card_rows[3] = lv_label_create(s_cards[3]);
    lv_label_set_text(s_card_rows[3], "SETTING");
    lv_obj_set_style_text_font(s_card_rows[3], &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_card_rows[3], lv_color_hex(0xFFFFFF), 0);
    lv_obj_align(s_card_rows[3], LV_ALIGN_BOTTOM_MID, 0, -2);

    home_refresh();
    lv_screen_load(s_home_scr);
}

// ── 二级菜单构建 ──────────────────────────────────────────────────
static const int *sub_list(int *count) {
    switch (s_sub_kind) {
        case SUB_SETTINGS: *count = SETTINGS_COUNT; return SETTINGS_IDX;
        case SUB_PROGRAMS: *count = PROGRAMS_COUNT; return PROGRAMS_IDX;
        case SUB_WIFI:     *count = 0;              return NULL;   /* WiFi 直接在首页进入,不显示二级菜单 */
        default:           *count = GAMES_COUNT;    return GAMES_IDX;
    }
}

static void sub_refresh(void) {
    int count;
    const int *idx = sub_list(&count);
    for (int i = 0; i < count; i++) {
        int d = idx[i];
        lv_label_set_text_fmt(s_sub_rows[i], "%s%s",
                              DEMOS[d].name, s_ok[d] ? "" : " [FAIL]");
        ui_pixel_set_selected(s_sub_cards[i], i == s_sub_sel, s_ok[d]);
    }
    // 光标跟随滚动:选中项不在可见区时自动滚动
    if (s_sub_cards[s_sub_sel]) {
        lv_obj_scroll_to_view(s_sub_cards[s_sub_sel], LV_ANIM_OFF);
    }
}

static void sub_build(void) {
    if (s_sub_scr) { lv_obj_delete(s_sub_scr); s_sub_scr = NULL; }
    for (int i = 0; i < 8; i++) { s_sub_cards[i] = NULL; s_sub_rows[i] = NULL; }

    const char *title = "Games";
    switch (s_sub_kind) {
        case SUB_SETTINGS: title = "Settings"; break;
        case SUB_PROGRAMS: title = "Programs"; break;
        case SUB_WIFI:     title = "WiFi";     break;
        default:           title = "Games";    break;
    }
    s_sub_scr = lv_obj_create(NULL);
    lv_obj_set_size(s_sub_scr, 240, 320);
    lv_obj_set_style_bg_color(s_sub_scr, lv_color_hex(0x0D1B2A), 0);
    lv_obj_set_style_bg_opa(s_sub_scr, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(s_sub_scr, 0, 0);
    lv_obj_set_style_border_width(s_sub_scr, 0, 0);
    // 允许纵向滚动(设置项超过屏幕高度时),隐藏滚动条
    lv_obj_set_scrollbar_mode(s_sub_scr, LV_SCROLLBAR_MODE_OFF);

    // 标题
    lv_obj_t *title_lbl = lv_label_create(s_sub_scr);
    lv_obj_set_style_text_font(title_lbl, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(title_lbl, lv_color_hex(0xFFFFFF), 0);
    lv_label_set_text(title_lbl, title);
    lv_obj_align(title_lbl, LV_ALIGN_TOP_MID, 0, 10);

    int count;
    sub_list(&count);
    for (int i = 0; i < count; i++) {
        int x = 12;
        int y = 50 + i * 60;
        s_sub_cards[i] = ui_pixel_panel_create(s_sub_scr, x, y, 216, 50, 0x1A3A5C);
        s_sub_rows[i] = lv_label_create(s_sub_cards[i]);
        lv_obj_set_style_text_font(s_sub_rows[i], &lv_font_montserrat_20, 0);
        lv_obj_set_style_text_color(s_sub_rows[i], lv_color_hex(0xFFFFFF), 0);
        lv_obj_center(s_sub_rows[i]);
    }

    sub_refresh();
    lv_screen_load(s_sub_scr);
}

// ── 定时更新(时间/电量) ───────────────────────────────────────────
static esp_timer_handle_t s_update_timer;

static void update_timer_cb(void *arg) {
    (void)arg;
    if (!bsp_lvgl_lock(100)) return;
    /* 仅在首页时刷新时间与电量(演示页内由各自逻辑处理) */
    if (s_level == LVL_HOME && s_active < 0) {
        update_time();
        update_battery();
    }
    bsp_lvgl_unlock();
}

// ── 按键回调 ──────────────────────────────────────────────────────
static void on_key(bsp_btn_t btn, bsp_btn_ev_t ev, void *user) {
    (void)user;
    ESP_LOGI(TAG, "on_key btn=%d ev=%d active=%d lvl=%d", (int)btn, (int)ev, s_active, (int)s_level);
    if (!bsp_lvgl_lock(500)) {
        ESP_LOGW(TAG, "on_key bsp_lvgl_lock 超时,按键被丢弃 btn=%d ev=%d", (int)btn, (int)ev);
        return;
    }

    if (s_active >= 0) {
        // 演示页:长按 OK 返回首页
        if (btn == BSP_BTN_OK && ev == BSP_BTN_LONG) {
            DEMOS[s_active].exit();
            s_active = -1;
            s_level = LVL_HOME;
            home_build();
            force_whole_redraw();
        } else {
            DEMOS[s_active].key(btn, ev);
        }
    } else if (s_level == LVL_SUB && btn == BSP_BTN_OK && ev == BSP_BTN_LONG) {
        // 二级菜单:长按 OK 返回首页
        s_level = LVL_HOME;
        home_build();
        force_whole_redraw();
    } else if (ev == BSP_BTN_CLICK) {
        if (s_level == LVL_HOME) {
            // 首页导航:四卡片
            if (btn == BSP_BTN_UP) {
                home_move(-1);
            } else if (btn == BSP_BTN_DOWN) {
                home_move(1);
            } else if (btn == BSP_BTN_OK) {
                if (s_home_sel == HOME_ALBUMS) {
                    // 相册:直接进入相册演示页(独立任务,SoftAP 后台 192.168.4.1)
                    s_active = ALBUMS_DEMO_IDX;
                    if (s_ok[s_active]) DEMOS[s_active].enter();
                } else {
                    sub_menu_t kind;
                    switch (s_home_sel) {
                        case HOME_SETTINGS: kind = SUB_SETTINGS; break;
                        case HOME_PROGRAMS: kind = SUB_PROGRAMS; break;
                        default:            kind = SUB_GAMES;    break;
                    }
                    s_sub_kind = kind;
                    s_sub_sel  = 0;
                    s_level    = LVL_SUB;
                    sub_build();
                    force_whole_redraw();
                }
            }
        } else {
            // 二级菜单
            int count;
            const int *idx = sub_list(&count);
            if (btn == BSP_BTN_UP) {
                s_sub_sel = (s_sub_sel + count - 1) % count;
                sub_refresh();
            } else if (btn == BSP_BTN_DOWN) {
                s_sub_sel = (s_sub_sel + 1) % count;
                sub_refresh();
            } else if (btn == BSP_BTN_OK) {
                int d = idx[s_sub_sel];
                if (s_ok[d]) {
                    s_active = d;
                    lv_obj_delete(s_sub_scr);
                    s_sub_scr = NULL;
                    DEMOS[s_active].enter();
                }
            }
        }
    }
    bsp_lvgl_unlock();
}

void app_main(void) {
    ESP_LOGI(TAG, "Wolf.Shi 启动");

    bsp_i2c_init();
    bsp_i2c_scan();

    if (bsp_display_init() != ESP_OK || !bsp_lvgl_init()) {
        ESP_LOGE(TAG, "显示/LVGL 初始化失败");
        return;
    }
    bsp_display_backlight(100);

    s_ok[0] = true;
    s_ok[1] = (bsp_button_init(on_key, NULL) == ESP_OK);
    s_ok[2] = (bsp_audio_init() == ESP_OK);
    s_ok[3] = (bsp_battery_init() == ESP_OK);
    s_ok[4] = true;   // Shooter
    s_ok[5] = true;   // Set Time
    s_ok[6] = true;   // RetireCalc
    s_ok[7] = true;   // Breakout
    s_ok[8] = true;   // TicTacToe
    s_ok[9] = true;   // Gomoku
    s_ok[10] = true;  // Reversi
    s_ok[11] = true;  // SoundMeter
    s_ok[12] = true;  // PPT Remote
    s_ok[13] = true;  // Badge
    s_ok[14] = true;  // Albums

    // 开机早期恢复时区与上次同步时间:软重启(esp_restart)后 localtime 不再差 8 小时
    wifi_http_restore_tz();
    wifi_http_restore_time();

    // 设默认时间(如无 RTC)
    {
        time_t t = time(NULL);
        if (t < 1700000000) {
            struct tm tm = {0};
            tm.tm_year = 124;  // 2024
            tm.tm_mon = 7;
            tm.tm_mday = 15;
            tm.tm_hour = 14;
            tm.tm_min = 0;
            time_t new_t = mktime(&tm);
            struct timeval tv = { new_t, 0 };
            settimeofday(&tv, NULL);
        }
    }

    if (bsp_lvgl_lock(1000)) { home_build(); bsp_lvgl_unlock(); }

    // 定时更新时间/电量(每 2 秒)
    const esp_timer_create_args_t timer_args = {
        .callback = update_timer_cb,
        .name = "home_update",
    };
    esp_timer_create(&timer_args, &s_update_timer);
    esp_timer_start_periodic(s_update_timer, 2000000);  // 2s

    ESP_LOGI(TAG, "就绪:Display=%d Button=%d Audio=%d Battery=%d Shooter=%d SetTime=%d RetireCalc=%d Breakout=%d TicTacToe=%d Gomoku=%d Reversi=%d WiFi=%d SoundMeter=%d PPTRemote=%d",
             s_ok[0], s_ok[1], s_ok[2], s_ok[3], s_ok[4], s_ok[5], s_ok[6], s_ok[7], s_ok[8], s_ok[9], s_ok[10], s_ok[11], s_ok[12], s_ok[13]);
}
