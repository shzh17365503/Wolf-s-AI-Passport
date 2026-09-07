// main/demo_retire_calc.c —— 退休计算器(服务城市:上海)。
//
// 功能:
//   1. 输入生日 + 性别,按国家「渐进式延迟退休」政策(2025-01-01 起实行)
//      计算法定退休日期与退休年龄,并给出「离退休」X 天倒计时。
//      * 男职工:原 60 岁,每 4 个月延迟 1 个月,封顶 63 岁
//      * 女职工(原 50 岁):每 2 个月延迟 1 个月,封顶 55 岁
//      * 女职工(原 55 岁):每 4 个月延迟 1 个月,封顶 58 岁
//   2. 输入已缴养老金月份数、个人账户余额、当前税前月薪、年工资增长率、
//      计划继续工作年数(0 = 直至正常退休)。
//      按上海职工基本养老金公式推算退休后每月养老金:
//       月养老金 = 基础养老金 + 个人账户养老金
//       基础养老金   = 计发基数×(1+本人平均缴费指数)÷2×缴费年限×1%
//       个人账户养老金= 个人账户储存额 ÷ 计发月数
//   3. 同一结果页显示:还需工作天数,以及未来工资总额(税后净得,
//      已扣个人五险一金 17.5% 与个人所得税)。
//
// 按键语义:
//   UP/DOWN 短按   列表式:移动选中行;编辑态:调整当前字段值
//   OK 短按  列表式:进入字段编辑或触发计算;编辑态:确认并退出编辑
//   长按 OK  返回首页(由 main.c 全局拦截,本页不处理)
//
// 说明:页面全部用 ASCII 显示(montserrat 字体),货币前缀 "Y" 表示元。
#include "demo.h"
#include "ui_pixel.h"
#include "bsp_display.h"
#include "bsp_button.h"
#include "lvgl.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define SCREEN_W 240
#define SCREEN_H 320

// 中文字体(取自 retire_font_14.c / retire_font_20.c)
extern const lv_font_t retire_font_14;
extern const lv_font_t retire_font_20;

// ---- 上海 2026 年测算口径(估算,退休时以社保中心核定为准)----
#define SH_BASE     12434.0   // 2026 上海养老金计发基数(上年度社平) 元/月
#define SS_RATE     0.175     // 五险一金个人合计比例(养8+医2+失0.5+公7)
#define SS_CAP      37731.0   // 上海 2026 社保缴费基数上限 元/月
#define PC_RATE     0.08      // 养老个人账户缴费比例(全部计入个人账户)
#define TAX_FLOOR   5000.0    // 个税免征额 元/月
#define MIN_YEARS   15        // 领取养老金最低缴费年限(2030 起逐年+0.5 至 20 年)

static const char *TAG = "retire";

// ---- 字段定义 ------------------------------------------------------
typedef enum {
    F_BYEAR, F_BMON, F_BDAY, F_GENDER, F_PMONTHS,
    F_ACCOUNT, F_SALARY, F_GROW, F_YRS,
    F_COUNT                 // 9 个输入字段;CALC 为第 10 行(动作行)
} field_id_t;

typedef struct {
    const char *name;
    int min, max, step;
} field_def_t;

static const field_def_t FIELDS[F_COUNT] = {
    { "出生年", 1955, 2012, 1    },
    { "月",   1,    12,   1    },
    { "日",   1,    31,   1    },
    { "性别", 0,    2,    1    }, // 0=男 1=女(原50) 2=女(原55)
    { "已缴月数", 0,    600,  1    },
    { "账户余额", 0,    3000, 1    }, // 单位:千元(123千元=123,000元)
    { "税前月薪", 0,    200000, 500 },
    { "年增长%", 0,    30,   1    },
    { "工作年数", 0,    40,   1    }, // 0=至正常退休
};

#define ROW_CALC  F_COUNT        // 第 10 行: 计算动作
#define ROW_TOTAL (F_COUNT + 1)  // 总行数

static int s_vals[F_COUNT];
static int s_editing = 0;
static int s_sel = 0;            // 当前选中行 0..ROW_CALC
static int s_view = 0;           // 0=输入页 1=结果页

static lv_obj_t *s_scr;
static lv_obj_t *s_list;                 // 行列表的滚动容器(仅它滚动,底部说明固定)
static lv_obj_t *s_result_list;          // 结果页的滚动容器
static lv_obj_t *s_mode_lbl;
static lv_obj_t *s_row_cards[ROW_TOTAL];
static lv_obj_t *s_row_name[ROW_TOTAL];
static lv_obj_t *s_row_val[ROW_TOTAL];

// ---- 工具 ----------------------------------------------------------
static int max_days(int y, int m)
{
    static const char md[] = {31,28,31,30,31,30,31,31,30,31,30,31};
    if (m != 2) return md[m - 1];
    bool leap = (y % 4 == 0 && y % 100 != 0) || (y % 400 == 0);
    return leap ? 29 : 28;
}

static void clamp_all(void)
{
    for (int i = 0; i < F_COUNT; i++) {
        if (s_vals[i] < FIELDS[i].min) s_vals[i] = FIELDS[i].min;
        if (s_vals[i] > FIELDS[i].max) s_vals[i] = FIELDS[i].max;
    }
    int dmax = max_days(s_vals[F_BYEAR], s_vals[F_BMON]);
    if (s_vals[F_BDAY] > dmax) s_vals[F_BDAY] = dmax;
}

// 字段值展示字符串
static void format_val(int i, char *buf, size_t n)
{
    if (i < 0 || i >= F_COUNT) { buf[0] = 0; return; }
    switch (i) {
    case F_BYEAR:  snprintf(buf, n, "%04d", s_vals[i]); break;
    case F_BMON:
    case F_BDAY:   snprintf(buf, n, "%02d", s_vals[i]); break;
    case F_GENDER: {
        static const char *g[3] = {"男", "女50", "女55"};
        snprintf(buf, n, "%s", g[s_vals[i]]);
        break;
    }
    case F_PMONTHS: snprintf(buf, n, "%d月", s_vals[i]); break;
    case F_ACCOUNT: snprintf(buf, n, "%d千元", s_vals[i]); break;
    case F_SALARY:  snprintf(buf, n, "%d元", s_vals[i]); break;
    case F_GROW:    snprintf(buf, n, "%d%%", s_vals[i]); break;
    case F_YRS:     if (s_vals[i] == 0)
                        snprintf(buf, n, "至退休");
                    else
                        snprintf(buf, n, "%d年", s_vals[i]);
                    break;
    default: break;
    }
}

// 金额加千分位(不含货币符号)
static void fmt_money(double v, char *buf)
{
    long long x = (long long)llround(v);
    char s[32];
    snprintf(s, sizeof(s), "%lld", x);
    int l = (int)strlen(s);
    char *o = buf;
    for (int i = 0; i < l; i++) {
        *o++ = s[i];
        if ((l - 1 - i) % 3 == 0 && i != l - 1) *o++ = ',';
    }
    *o = 0;
}

// ---- 延迟退休政策:计算法定退休(yyyy,mm,dd)与退休年龄(y,m) ----
static void calc_retire_date(int *rty, int *rtm, int *rtd, int *agey, int *agem)
{
    int normal, per;           // 原退休月数(月), 每 N 个月延迟 1 月
    if (s_vals[F_GENDER] == 0) { normal = 60*12; per = 4; }
    else if (s_vals[F_GENDER] == 1) { normal = 50*12; per = 2; }
    else { normal = 55*12; per = 4; }

    int bm = s_vals[F_BYEAR]*12 + (s_vals[F_BMON] - 1); // 出生月(0 基)
    int orig = bm + normal;                              // 原退休月(0 基)
    int start = 2025*12;                                 // 2025-01(0 基)

    int delay = 0;
    if (orig >= start) {
        int el = orig - start;
        int maxd = (s_vals[F_GENDER] == 1) ? 60 : 36;
        delay = 1 + el / per;
        if (delay > maxd) delay = maxd;
    }

    int ret = orig + delay;
    *rty = ret / 12;
    *rtm = (ret % 12) + 1;
    int dmax = max_days(*rty, *rtm);
    *rtd = (s_vals[F_BDAY] < dmax) ? s_vals[F_BDAY] : dmax;

    int totalm = ret - bm;
    *agey = totalm / 12;
    *agem = totalm % 12;
}

// 日期转 epoch 天数
static long epoch_days(int y, int m, int d)
{
    struct tm t = {0};
    t.tm_year = y - 1900; t.tm_mon = m - 1; t.tm_mday = d;
    t.tm_hour = 0; t.tm_min = 0; t.tm_sec = 0; t.tm_isdst = -1;
    return (long)(mktime(&t) / 86400);
}

// 距某日期还有多少天(>0 未来,<0 已过)
static long days_until(int y, int m, int d)
{
    time_t now = time(NULL);
    long today = (long)(now / 86400);
    return epoch_days(y, m, d) - today;
}

// 月 0 基 -> 距出生经过的总月数
static int months_elapsed_from_birth(void)
{
    time_t now = time(NULL);
    struct tm t;
    localtime_r(&now, &t);
    int nowy = t.tm_year + 1900, nowm = t.tm_mon + 1;
    int bm = s_vals[F_BYEAR]*12 + (s_vals[F_BMON] - 1);
    int cm = nowy*12 + (nowm - 1);
    return cm - bm;
}

// ---- 计发月数(退休年龄 40~70,线性插值;含官方附件表)----
static double month_divisor(double age_years)
{
    static const double tbl[] = {
        233,230,226,223,220,216,212,208,204,199,   // 40-49
        195,190,185,180,175,170,164,158,152,145,   // 50-59
        139,132,125,117,109,101,93,84,75,65,56     // 60-70
    };
    if (age_years <= 40) return tbl[0];
    if (age_years >= 70) return tbl[30];
    int lo = (int)age_years - 40;                  // 40 基
    double f = age_years - (int)age_years;
    return tbl[lo] + (tbl[lo+1] - tbl[lo]) * f;
}

// 个人所得税(月度预扣),输入为已扣五险一金后的应纳税月薪
static double income_tax(double x)
{
    double t = x - TAX_FLOOR;
    if (t <= 0) return 0;
    double r, sub;
    if (t <= 3000)        { r = 0.03; sub = 0; }
    else if (t <= 12000)  { r = 0.10; sub = 210; }
    else if (t <= 25000)  { r = 0.20; sub = 1410; }
    else if (t <= 35000)  { r = 0.25; sub = 2660; }
    else if (t <= 55000)  { r = 0.30; sub = 4410; }
    else if (t <= 80000)  { r = 0.35; sub = 7160; }
    else                  { r = 0.45; sub = 15160; }
    double tax = t * r - sub;
    return tax > 0 ? tax : 0;
}

// 某工作月(下标 k)的税前月薪:工资按年增长率逐年上调
static double gross_at(int k, double salary, double g)
{
    int yr = k / 12;
    return salary * pow(1.0 + g, yr);
}

// 单月净得(扣五险一金 + 个税)
static double net_of(double gross)
{
    double fb = gross < SS_CAP ? gross : SS_CAP;
    double social = fb * SS_RATE;
    double base = gross - social;
    return base - income_tax(base);
}

static void run_calc(void)
{
    // 工作月数
    long countdown;
    double work_days, work_months;
    int rty, rtm, rtd, agey, agem;
    calc_retire_date(&rty, &rtm, &rtd, &agey, &agem);
    countdown = days_until(rty, rtm, rtd);
    if (countdown < 0) countdown = 0;

    if (s_vals[F_YRS] == 0) {
        work_days = (double)countdown;
    } else {
        work_days = (double)s_vals[F_YRS] * 365.0;
    }
    work_months = work_days / 30.0;

    double salary = (double)s_vals[F_SALARY];
    double g = (double)s_vals[F_GROW] / 100.0;

    // 未来工资:税后净得、个人账户新增缴存
    double netSum = 0, persSum = 0;
    int full = (int)work_months;
    double frac = work_months - full;
    for (int k = 0; k < full; k++) {
        double gr = gross_at(k, salary, g);
        netSum  += net_of(gr);
        double fb = gr < SS_CAP ? gr : SS_CAP;
        persSum += fb * PC_RATE;
    }
    if (frac > 0) {
        double gr = gross_at(full, salary, g);
        netSum  += net_of(gr) * frac;
        double fb = gr < SS_CAP ? gr : SS_CAP;
        persSum += fb * PC_RATE * frac;
    }

    // 养老金测算
    // 政策口径(沪人社规〔2021〕32号):
    //   基础养老金=(退休时上年度社平 + 本人指数化月平均缴费工资)÷2×缴费年限×1%
    //   本人指数化月平均缴费工资=退休时上年度社平 × 本人月平均缴费工资指数
    //   本人月平均缴费工资指数=各月 "本人缴费基数÷对应月社平" 的月均值
    // 在"工资与社平同步增长"的假设下,该指数约等于缴费档次(本人工资÷社平),
    // 故用当前工资/当前社平近似 —— 避免用未来复利增长的工资除以当前社平,
    // 那样会让指数虚高并冲高,造成基础养老金明显偏高。
    double payment_years = ((double)s_vals[F_PMONTHS] + work_months) / 12.0;
    double avg_index = salary / SH_BASE;          // 缴费档次 0.6~3
    if (avg_index < 0.6) avg_index = 0.6;
    if (avg_index > 3.0) avg_index = 3.0;

    // 计发基数 = 办理申领基本养老金手续时上年度全市城镇单位就业人员月平均工资。
    // 官方口径(沪人社规〔2021〕32号)的计发基数即"当前上年社平"。
    // 这里采用现值口径,直接用当前计发基数 SH_BASE,不再按 BASE_GROW 复利放大到
    // 退休时点——否则基数被放大数倍会造成基础养老金明显虚高。
    // 现值口径可与官方整年案例互相验证,例如:指数0.6754、缴费15年7个月,
    // 计发基数12434 → 基础养老金≈1623元,与官方发布结果一致。
    double base_ret = SH_BASE;
    double basic = base_ret * (1.0 + avg_index) / 2.0 * payment_years * 0.01;

    double total_account = (double)s_vals[F_ACCOUNT] * 1000.0 + persSum;
    double retire_age = (months_elapsed_from_birth() + work_months) / 12.0;
    if (retire_age < 40) retire_age = 40;
    double divisor = month_divisor(retire_age);
    double personal = total_account / divisor;

    double monthly = basic + personal;

    // 领取养老金时间 = 法定退休日(由延迟退休政策算出)
    // 实际退休时间:工作至退休→同法定退休日;再工作 N 年→今天 + N 年
    int act_y = rty, act_m = rtm;
    if (s_vals[F_YRS] > 0) {
        time_t nowt = time(NULL);
        struct tm at;
        localtime_r(&nowt, &at);
        at.tm_year += s_vals[F_YRS];
        mktime(&at);
        act_y = at.tm_year + 1900;
        act_m = at.tm_mon + 1;
    }

    // ---- 构建结果屏 ----
    if (s_scr) { lv_obj_delete(s_scr); s_scr = NULL; }
    s_scr = lv_obj_create(NULL);
    lv_obj_set_size(s_scr, SCREEN_W, SCREEN_H);
    lv_obj_set_style_bg_color(s_scr, lv_color_hex(0x0D1B2A), 0);
    lv_obj_set_style_bg_opa(s_scr, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(s_scr, 0, 0);
    lv_obj_set_style_border_width(s_scr, 0, 0);
    lv_obj_set_scrollbar_mode(s_scr, LV_SCROLLBAR_MODE_OFF);

    lv_obj_t *t = lv_label_create(s_scr);
    lv_obj_set_style_text_font(t, &retire_font_20, 0);
    lv_obj_set_style_text_color(t, lv_color_hex(0xFFFFFF), 0);
    lv_label_set_text(t, "退休计算器(上海)");
    lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 10);

    char lines[16][64];
    int nl = 0;
    char money[32];

    // 缴费/回本对比(估算口径,结果页注明):
    //   养老个人缴费 8% + 单位统筹 16% → 总保费 ≈ 个人账户储存额 × 3
    //   年金 = 月养老金×12;回本年龄 = 退休年龄 + 总保费/年金
    //   预期寿命取上海平均:男 79 岁 / 女 85 岁
    double contrib_total = total_account * 3.0;
    double annual_pen = monthly * 12.0;
    double breakeven_age = (annual_pen > 0)
        ? (retire_age + contrib_total / annual_pen) : retire_age;
    double life_years = (s_vals[F_GENDER] == 0) ? 79 : 85;
    double collected_total = (life_years > retire_age)
        ? annual_pen * (life_years - retire_age) : 0.0;

    // 时间是否已同步(SNTP/BLE/手动设置):年<2025 视为未同步,给出提示以免结果失真
    bool time_ok = true;
    {
        time_t nowt = time(NULL);
        struct tm tn; localtime_r(&nowt, &tn);
        if (tn.tm_year + 1900 < 2025) time_ok = false;
    }

    snprintf(lines[nl++], 64, "领取养老金:%04d年%02d月", rty, rtm);
    snprintf(lines[nl++], 64, "退休时间:%04d年%02d月", act_y, act_m);
    snprintf(lines[nl++], 64, "离退休:%ld天", countdown);
    snprintf(lines[nl++], 64, "还需工作:%d天", (int)llround(work_days));
    fmt_money(netSum, money);
    snprintf(lines[nl++], 64, "未来净收入:%s元", money);
    fmt_money(monthly, money);
    snprintf(lines[nl++], 64, "养老金:%s元/月", money);
    snprintf(lines[nl++], 64, "基础基数:%s元", money);
    fmt_money(personal, money);
    snprintf(lines[nl++], 64, "账户:%s元/%d月", money, (int)llround(divisor));
    snprintf(lines[nl++], 64, "已缴年限:%.1f年(最低%d年)", payment_years, MIN_YEARS);
    if (payment_years < MIN_YEARS) {
        snprintf(lines[nl++], 64, "提示:未满%d年!", MIN_YEARS);
    }
    char total[32];
    fmt_money(total_account, total);
    snprintf(lines[nl++], 64, "账户合计:%s元", total);
    fmt_money(contrib_total, money);
    snprintf(lines[nl++], 64, "缴费总额:%s元", money);
    snprintf(lines[nl++], 64, "活到%d岁回本", (int)llround(breakeven_age));
    fmt_money(collected_total, money);
    snprintf(lines[nl++], 64, "领到%d岁总额:%s元", (int)life_years, money);
    if (!time_ok) snprintf(lines[nl++], 64, "提示:请先同步时间!");

    char body[512] = "";
    for (int i = 0; i < nl; i++) {
        if (i) strncat(body, "\n", sizeof(body) - strlen(body) - 1);
        strncat(body, lines[i], sizeof(body) - strlen(body) - 1);
    }

    // 可滚动结果容器(标题与底部说明之间固定区域),行多时可上下滚动不遮挡
    s_result_list = lv_obj_create(s_scr);
    lv_obj_set_size(s_result_list, 240, 248);
    lv_obj_set_pos(s_result_list, 0, 40);
    lv_obj_set_scroll_dir(s_result_list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(s_result_list, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_style_bg_opa(s_result_list, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_result_list, 0, 0);
    lv_obj_set_style_pad_all(s_result_list, 0, 0);
    lv_obj_scroll_to_y(s_result_list, 0, LV_ANIM_OFF);

    lv_obj_t *b = lv_label_create(s_result_list);
    lv_obj_set_style_text_font(b, &retire_font_14, 0);
    lv_obj_set_style_text_color(b, lv_color_hex(0xEAF2FF), 0);
    lv_obj_set_style_text_line_space(b, 6, 0);
    lv_label_set_text(b, body);
    lv_obj_set_pos(b, 10, 0);
    lv_obj_set_width(b, 220);
    lv_label_set_long_mode(b, LV_LABEL_LONG_WRAP);

    lv_obj_t *h = lv_label_create(s_scr);
    lv_obj_set_style_text_font(h, &retire_font_14, 0);
    lv_obj_set_style_text_color(h, lv_color_hex(0x88CCFF), 0);
    lv_label_set_text(h, "上/下:滚动  OK:返回  长按OK:首页");
    lv_obj_align(h, LV_ALIGN_BOTTOM_MID, 0, -6);

    s_view = 1;
    lv_screen_load(s_scr);
    ESP_LOGI(TAG, "calc done: ret %04d-%02d-%02d work=%dd pen=%.0f",
             rty, rtm, rtd, (int)llround(work_days), monthly);
}

// ---- 输入页 UI ------------------------------------------------------
static void refresh_row(int i)
{
    char buf[32];
    if (s_row_val[i]) {
        if (i == ROW_CALC) {
            lv_label_set_text(s_row_val[i], "OK键");
        } else {
            format_val(i, buf, sizeof(buf));
            lv_label_set_text(s_row_val[i], buf);
        }
    }
    if (s_row_cards[i]) {
        bool selected = (i == s_sel);
        ui_pixel_set_selected(s_row_cards[i], selected, true);
        if (selected) {
            // 选中态:换成高对比蓝色底,避免黄色底与白字/黄字难辨
            lv_obj_set_style_bg_color(s_row_cards[i], lv_color_hex(UI_SKY), 0);
            lv_obj_set_style_border_color(s_row_cards[i], lv_color_hex(0xFFFFFF), 0);
        }
        // 选中态文字一律白色,保证在蓝色底上清晰;未选中保留原配色
        uint32_t name_col = (selected) ? 0xFFFFFF : 0x88CCFF;
        uint32_t val_col  = 0xFFFFFF;
        if (!selected && i == ROW_CALC) name_col = 0xFFD928;
        if (s_row_name[i])
            lv_obj_set_style_text_color(s_row_name[i], lv_color_hex(name_col), 0);
        if (s_row_val[i])
            lv_obj_set_style_text_color(s_row_val[i], lv_color_hex(val_col), 0);
    }
}

static void refresh_mode(void)
{
    if (s_mode_lbl) {
        if (s_editing)
            lv_label_set_text(s_mode_lbl, "<编辑> 上下键:调值  OK键:确认");
        else if (s_sel == ROW_CALC)
            lv_label_set_text(s_mode_lbl, "OK键:计算  长按OK:首页");
        else
            lv_label_set_text(s_mode_lbl, "上下键:选择  OK键:编辑  长按OK:首页");
    }
}

static void refresh_all(void)
{
    for (int i = 0; i < ROW_TOTAL; i++) refresh_row(i);
    refresh_mode();
}

static void build_input(void)
{
    if (s_scr) { lv_obj_delete(s_scr); s_scr = NULL; }
    s_scr = lv_obj_create(NULL);
    lv_obj_set_size(s_scr, SCREEN_W, SCREEN_H);
    lv_obj_set_style_bg_color(s_scr, lv_color_hex(0x0D1B2A), 0);
    lv_obj_set_style_bg_opa(s_scr, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(s_scr, 0, 0);
    lv_obj_set_style_border_width(s_scr, 0, 0);
    lv_obj_set_scrollbar_mode(s_scr, LV_SCROLLBAR_MODE_OFF);
    // 屏本身不滚动:只让中间的 s_list 滚动,底部说明行固定不动
    lv_obj_remove_flag(s_scr, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *t = lv_label_create(s_scr);
    lv_obj_set_style_text_font(t, &retire_font_20, 0);
    lv_obj_set_style_text_color(t, lv_color_hex(0xFFFFFF), 0);
    lv_label_set_text(t, "退休计算器(上海)");
    lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 10);

    // 中间的滚动列表容器:标题(约到 y=40)与底部说明行之间,高度 250
    s_list = lv_obj_create(s_scr);
    lv_obj_set_size(s_list, 240, 250);
    lv_obj_set_pos(s_list, 0, 42);
    lv_obj_set_scroll_dir(s_list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(s_list, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_style_bg_opa(s_list, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_list, 0, 0);
    lv_obj_set_style_pad_all(s_list, 0, 0);
    lv_obj_set_style_pad_row(s_list, 0, 0);

    // 行高 40 + 间隙 4
    for (int i = 0; i < ROW_TOTAL; i++) {
        int y = i * 44;
        int is_calc = (i == ROW_CALC);
        uint32_t col = is_calc ? 0x2A6090 : UI_DARK_PANEL;
        s_row_cards[i] = ui_pixel_panel_create(s_list, 12, y, 216, 40, col);
        s_row_name[i] = lv_label_create(s_row_cards[i]);
        lv_obj_set_style_text_font(s_row_name[i], &retire_font_14, 0);
        lv_obj_set_style_text_color(s_row_name[i], lv_color_hex(0x88CCFF), 0);
        lv_obj_align(s_row_name[i], LV_ALIGN_LEFT_MID, 10, 0);
        if (is_calc) {
            lv_label_set_text(s_row_name[i], "开始计算");
            lv_obj_set_style_text_color(s_row_name[i], lv_color_hex(0xFFD928), 0);
        } else {
            lv_label_set_text(s_row_name[i], FIELDS[i].name);
        }
        s_row_val[i] = lv_label_create(s_row_cards[i]);
        lv_obj_set_style_text_font(s_row_val[i], &retire_font_14, 0);
        lv_obj_set_style_text_color(s_row_val[i], lv_color_hex(0xFFFFFF), 0);
        lv_obj_align(s_row_val[i], LV_ALIGN_RIGHT_MID, -10, 0);
        refresh_row(i);
    }

    // 底部说明行直接挂在屏上,不随列表滚动
    s_mode_lbl = lv_label_create(s_scr);
    lv_obj_set_style_text_font(s_mode_lbl, &retire_font_14, 0);
    lv_obj_set_style_text_color(s_mode_lbl, lv_color_hex(0x88CCFF), 0);
    lv_obj_align(s_mode_lbl, LV_ALIGN_BOTTOM_MID, 0, -6);
    refresh_mode();

    // 光标跟随滚动(滚动的是 s_list)
    if (s_row_cards[s_sel]) lv_obj_scroll_to_view(s_row_cards[s_sel], LV_ANIM_OFF);

    s_view = 0;
    lv_screen_load(s_scr);
}

// ---- 编辑态长按连加 -------------------------------------------------
// 三个按键没有"松开/重复"事件,只上报 PRESS / CLICK / LONG(见 bsp_button.c)。
// 这里用 esp_timer 轮询 ADC(bsp_button_read_mv):按下 UP/DOWN 时先 +1,
// 接着周期性快速增加,松开(ADC 回高 >HAVE)或切出编辑即停止。
#define REPEAT_PERIOD_US  40000            // 连加节拍:40ms
#define REPEAT_DEADZONE   6                // 前 6 拍(约 240ms)不连加,区分单击/长按
#define RELEASE_MV        2000             // >2000mV 视为已松开(松开态约 3300mV)

static esp_timer_handle_t s_repeat_timer = NULL;
static int s_repeat_dir = 0;               // +1 / -1
static int s_repeat_ticks = 0;             // 已连加的拍数(用于加速)

// 不同字段长按连加的步长上限,避免一下冲到顶
static int fast_cap_for(int idx)
{
    switch (idx) {
    case F_ACCOUNT:  return 20;     // 千元/步
    case F_PMONTHS:  return 20;     // 月/步
    case F_SALARY:   return 5000;   // 元/步
    case F_BYEAR:    return 5;
    case F_GROW:
    case F_YRS:      return 5;
    default:         return 1;
    }
}

// 对当前选中字段累加一步并刷新
static void apply_step(int dir, int step)
{
    int i = s_sel;
    s_vals[i] += dir * step;
    if (s_vals[i] < FIELDS[i].min) s_vals[i] = FIELDS[i].min;
    if (s_vals[i] > FIELDS[i].max) s_vals[i] = FIELDS[i].max;
    clamp_all();
    refresh_row(i);
}

static void stop_repeat(void)
{
    s_repeat_dir = 0;
    if (s_repeat_timer) esp_timer_stop(s_repeat_timer);
}

static void repeat_cb(void *arg)
{
    (void)arg;
    // 松开检测:ADC 回高(-1 表示读失败,也停止)
    int mv = bsp_button_read_mv();
    if (mv < 0 || mv > RELEASE_MV || !s_editing) { stop_repeat(); return; }

    s_repeat_ticks++;
    if (s_repeat_ticks < REPEAT_DEADZONE) return;

    // 加速:连按越久步长越大
    const field_def_t *f = &FIELDS[s_sel];
    int step = f->step;
    if (s_repeat_ticks >= 30) step = f->step * 100;
    else if (s_repeat_ticks >= 18) step = f->step * 20;
    else if (s_repeat_ticks >= 10) step = f->step * 5;
    if (step > fast_cap_for(s_sel)) step = fast_cap_for(s_sel);

    if (!bsp_lvgl_lock(50)) return;
    apply_step(s_repeat_dir, step);
    bsp_lvgl_unlock();
}

static void start_repeat(bsp_btn_t btn)
{
    stop_repeat();
    s_repeat_dir = (btn == BSP_BTN_UP) ? -1 : +1;
    s_repeat_ticks = 0;
    if (!s_repeat_timer) {
        esp_timer_create_args_t a = {
            .callback = repeat_cb,
            .name = "retire_rep",
        };
        esp_timer_create(&a, &s_repeat_timer);
    }
    esp_timer_start_periodic(s_repeat_timer, REPEAT_PERIOD_US);
}

// ---- 演示页接口 ----------------------------------------------------
void demo_retire_calc_enter(void)
{
    s_sel = 0;
    s_editing = 0;
    // 默认值:填一个合理基准,便于快速体验/修改
    time_t now = time(NULL);
    struct tm t;
    localtime_r(&now, &t);
    int age = 30;
    s_vals[F_BYEAR] = t.tm_year + 1900 - age;
    s_vals[F_BMON]  = t.tm_mon + 1;
    s_vals[F_BDAY]  = t.tm_mday;
    s_vals[F_GENDER] = 0;
    s_vals[F_PMONTHS] = 84;
    s_vals[F_ACCOUNT] = 60;      // 60千元 = 60,000元
    s_vals[F_SALARY] = 10000;
    s_vals[F_GROW]  = 3;
    s_vals[F_YRS]   = 0;
    clamp_all();
    build_input();
    ESP_LOGI(TAG, "entered");
}

void demo_retire_calc_exit(void)
{
    stop_repeat();
    if (s_repeat_timer) {
        esp_timer_delete(s_repeat_timer);
        s_repeat_timer = NULL;
    }
    if (s_scr) { lv_obj_delete(s_scr); s_scr = NULL; }
    s_list = NULL;
    s_result_list = NULL;
    for (int i = 0; i < ROW_TOTAL; i++) {
        s_row_cards[i] = NULL;
        s_row_name[i] = NULL;
        s_row_val[i] = NULL;
    }
    s_mode_lbl = NULL;
    ESP_LOGI(TAG, "exited");
}

// ---- 结果计算(独立任务,避免在按键 esp_timer 的小栈上下文中栈溢出)----
// 按键回调运行在 iot_button 的 esp_timer 任务里(默认栈约 3.5KB)。
// run_calc 里 pow()/mktime() 等 libm 调用 + 大体积局部数组会把栈打爆,
// 造成栈溢出 panic → 白屏重启。故放在一个专用大栈任务里执行。
static TaskHandle_t s_calc_task = NULL;

static void calc_task(void *arg)
{
    (void)arg;
    if (bsp_lvgl_lock(1000)) {
        run_calc();
        bsp_lvgl_unlock();
    }
    s_calc_task = NULL;
    vTaskDelete(NULL);
}

static void start_calc_task(void)
{
    if (s_calc_task) return;                 // 上一轮计算还没结束
    TaskHandle_t h;
    if (xTaskCreate(calc_task, "retire_calc", 8192, NULL, 3, &h) == pdPASS) {
        s_calc_task = h;
    } else {
        // 创建失败(极少):仍直接计算,尽力给出结果
        ESP_LOGE(TAG, "calc task 创建失败,退化为同步计算");
        if (bsp_lvgl_lock(1000)) { run_calc(); bsp_lvgl_unlock(); }
    }
}

void demo_retire_calc_key(bsp_btn_t btn, bsp_btn_ev_t ev)
{
    if (s_view == 1) {
        // 结果页:UP/DOWN 上下滚动,OK 返回输入页
        if ((btn == BSP_BTN_UP || btn == BSP_BTN_DOWN) && s_result_list) {
            if (ev == BSP_BTN_CLICK || ev == BSP_BTN_PRESS) {
                int dir = (btn == BSP_BTN_UP) ? -28 : 28;
                lv_obj_scroll_by_bounded(s_result_list, 0, dir, LV_ANIM_OFF);
            }
            return;
        }
        if (btn == BSP_BTN_OK && ev == BSP_BTN_CLICK) build_input();
        return;
    }

    if (s_editing) {
        if (btn == BSP_BTN_UP || btn == BSP_BTN_DOWN) {
            if (ev == BSP_BTN_PRESS) {
                // 按下瞬间先 +1,同时开启长按连加
                int dir = (btn == BSP_BTN_UP) ? -1 : +1;
                apply_step(dir, FIELDS[s_sel].step);
                start_repeat(btn);
            } else if (ev == BSP_BTN_CLICK) {
                // 单击已通过 PRESS +1,这里停止连加
                stop_repeat();
            }
            // UP/DOWN 的 LONG 事件由连加定时器处理,这里放行
            return;
        } else if (btn == BSP_BTN_OK) {
            if (ev == BSP_BTN_CLICK) {
                stop_repeat();
                clamp_all();
                s_editing = 0;
            }
            // OK 长按由 main.c 拦截返回首页
            refresh_all();
        }
        return;
    }

    // 列表式(仅响应单击)
    if (ev != BSP_BTN_CLICK) return;
    if (btn == BSP_BTN_UP) {
        s_sel = (s_sel + ROW_TOTAL - 1) % ROW_TOTAL;
    } else if (btn == BSP_BTN_DOWN) {
        s_sel = (s_sel + 1) % ROW_TOTAL;
    } else if (btn == BSP_BTN_OK) {
        if (s_sel == ROW_CALC) {
            clamp_all();
            start_calc_task();
            return;
        } else {
            s_editing = 1;
        }
    }
    if (s_row_cards[s_sel]) lv_obj_scroll_to_view(s_row_cards[s_sel], LV_ANIM_OFF);
    refresh_all();
}