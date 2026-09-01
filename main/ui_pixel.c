#include "ui_pixel.h"

static void start_blink(lv_obj_t *eye);
static void jump_y(void *obj, int32_t value);
static void set_opa(void *obj, int32_t value);
static void set_height_cb(void *obj, int32_t value);

static lv_obj_t *block(lv_obj_t *parent, int x, int y, int w, int h, uint32_t color)
{
    lv_obj_t *obj = lv_obj_create(parent);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(obj, x, y);
    lv_obj_set_size(obj, w, h);
    lv_obj_set_style_radius(obj, 0, 0);
    lv_obj_set_style_border_width(obj, 0, 0);
    lv_obj_set_style_pad_all(obj, 0, 0);
    lv_obj_set_style_bg_color(obj, lv_color_hex(color), 0);
    return obj;
}

lv_obj_t *ui_pixel_label(lv_obj_t *parent, const char *text,
                         const lv_font_t *font, uint32_t color)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_label_set_text(label, text);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
    return label;
}

static void add_cloud(lv_obj_t *parent, int x, int y)
{
    block(parent, x + 1, y + 7, 43, 10, UI_INK);
    block(parent, x + 5, y + 4, 35, 10, 0xFFFFFF);
    block(parent, x + 12, y, 10, 9, 0xFFFFFF);
    block(parent, x + 27, y + 1, 9, 8, 0xFFFFFF);
}

lv_obj_t *ui_pixel_screen_create(const char *title)
{
    lv_obj_t *scr = lv_obj_create(NULL);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(scr, lv_color_hex(UI_SKY), 0);
    lv_obj_set_style_border_width(scr, 0, 0);
    lv_obj_set_style_pad_all(scr, 0, 0);

    add_cloud(scr, 188, 8);
    block(scr, 0, 286, 240, 34, UI_GRASS);
    block(scr, 0, 286, 240, 4, 0xA7D93E);
    for (int x = 0; x < 240; x += 30) {
        block(scr, x, 312, 18, 8, UI_GRASS_DARK);
        block(scr, x + 18, 316, 12, 4, 0x75452E);
    }

    block(scr, 9, 12, 151, 33, UI_INK);
    lv_obj_t *plate = block(scr, 5, 8, 151, 33, UI_PAPER);
    lv_obj_set_style_border_color(plate, lv_color_hex(UI_INK), 0);
    lv_obj_set_style_border_width(plate, 3, 0);
    lv_obj_t *heading = ui_pixel_label(plate, title, &lv_font_montserrat_20, UI_INK);
    lv_obj_center(heading);
    return scr;
}

lv_obj_t *ui_pixel_panel_create(lv_obj_t *parent, int x, int y, int w, int h,
                                uint32_t color)
{
    block(parent, x + 5, y + 6, w, h, UI_INK);
    lv_obj_t *panel = block(parent, x, y, w, h, color);
    lv_obj_set_style_border_color(panel, lv_color_hex(UI_INK), 0);
    lv_obj_set_style_border_width(panel, 4, 0);
    lv_obj_set_style_pad_all(panel, 7, 0);
    return panel;
}

lv_obj_t *ui_pixel_mascot_create(lv_obj_t *parent, int x, int y)
{
    lv_obj_t *m = lv_obj_create(parent);
    lv_obj_remove_flag(m, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(m, x, y);
    lv_obj_set_size(m, 38, 48);
    lv_obj_set_style_bg_opa(m, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(m, 0, 0);
    lv_obj_set_style_pad_all(m, 0, 0);

    /* 原创"小电视机器人":天线、发光屏幕脸、橙色围巾与履带脚。 */
    block(m, 18, 0, 3, 6, UI_INK);
    block(m, 16, 0, 7, 3, UI_ORANGE);
    block(m, 3, 6, 32, 24, UI_INK);
    block(m, 0, 12, 5, 10, 0x7557D9);
    block(m, 33, 12, 5, 10, 0x7557D9);
    block(m, 7, 10, 24, 16, 0xB9F3FF);
    lv_obj_t *left_eye = block(m, 11, 14, 4, 6, 0x294B7A);
    lv_obj_t *right_eye = block(m, 23, 14, 4, 6, 0x294B7A);
    block(m, 16, 22, 7, 2, 0x7557D9);
    block(m, 10, 29, 18, 4, UI_ORANGE);
    block(m, 8, 33, 22, 11, 0x7557D9);
    block(m, 3, 35, 5, 7, 0xB9F3FF);
    block(m, 30, 35, 5, 7, 0xB9F3FF);
    block(m, 8, 44, 9, 4, UI_INK);
    block(m, 21, 44, 9, 4, UI_INK);
    start_blink(left_eye);
    start_blink(right_eye);
    return m;
}

// 首页头像:AI 卡通机器人(46x52)。薄荷紫天线、浅紫机身、深蓝发光屏幕脸、
// 青色闪亮眼睛(带眨眼)、樱粉脸颊、电路火花点缀 —— 可爱又带科技感。
lv_obj_t *ui_pixel_avatar_create(lv_obj_t *parent, int x, int y)
{
    lv_obj_t *a = lv_obj_create(parent);
    lv_obj_remove_flag(a, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(a, x, y);
    lv_obj_set_size(a, 46, 52);
    lv_obj_set_style_bg_opa(a, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(a, 0, 0);
    lv_obj_set_style_pad_all(a, 0, 0);

    /* 天线(薄荷紫杆 + 薄荷绿发光头) */
    block(a, 21, 0, 3, 6, 0x9F7BE1);
    lv_obj_t *ant_tip = block(a, 19, 0, 7, 4, 0x8FE8C8);
    /* 左右耳麦 */
    block(a, 0, 12, 6, 10, 0x8FE8C8);
    block(a, 40, 12, 6, 10, 0x8FE8C8);
    block(a, 1, 15, 3, 3, 0x9F7BE1);
    block(a, 42, 15, 3, 3, 0x9F7BE1);
    /* 头部:淡紫机身 + 浅面板 */
    block(a, 4, 6, 38, 30, 0xB9C6E8);
    block(a, 6, 8, 34, 26, 0xF2F6FF);
    /* 屏幕脸(深蓝,发光) */
    block(a, 10, 12, 26, 18, 0x0A1E3C);
    /* 眉与顶端电路火花 */
    block(a, 14, 13, 7, 2, 0x9F7BE1);
    block(a, 25, 13, 7, 2, 0x9F7BE1);
    block(a, 12, 9, 3, 3, 0xFFE9A8);
    block(a, 18, 9, 2, 2, 0x35F0D6);
    block(a, 31, 9, 3, 3, 0xFFE9A8);
    /* 发光双眼 */
    lv_obj_t *l = block(a, 15, 16, 5, 6, 0x35F0D6);
    lv_obj_t *r = block(a, 26, 16, 5, 6, 0x35F0D6);
    /* 脸颊 */
    lv_obj_t *ch_l = block(a, 12, 24, 3, 3, 0xFFC1CC);
    lv_obj_t *ch_r = block(a, 31, 24, 3, 3, 0xFFC1CC);
    /* 微笑嘴 */
    lv_obj_t *mouth = block(a, 18, 25, 10, 3, 0x35F0D6);
    /* 脖子 */
    block(a, 18, 36, 10, 4, 0x9F7BE1);
    /* 肩/电路板 */
    block(a, 8, 40, 30, 7, 0xB9C6E8);
    block(a, 10, 42, 4, 4, 0xFFC1CC);
    block(a, 18, 43, 2, 2, 0x35F0D6);
    block(a, 24, 43, 2, 2, 0xFFE9A8);
    block(a, 32, 42, 4, 4, 0x8FE8C8);
    /* 脚 */
    block(a, 10, 47, 10, 4, 0x9F7BE1);
    block(a, 26, 47, 10, 4, 0x9F7BE1);

    /* 天线发光呼吸 */
    lv_anim_t ag;
    lv_anim_init(&ag);
    lv_anim_set_var(&ag, ant_tip);
    lv_anim_set_exec_cb(&ag, set_opa);
    lv_anim_set_values(&ag, LV_OPA_COVER, LV_OPA_50);
    lv_anim_set_duration(&ag, 1200);
    lv_anim_set_playback_duration(&ag, 1200);
    lv_anim_set_repeat_delay(&ag, 300);
    lv_anim_set_repeat_count(&ag, LV_ANIM_REPEAT_INFINITE);
    lv_anim_set_path_cb(&ag, lv_anim_path_ease_in_out);
    lv_anim_start(&ag);

    /* 脸颊红晕呼吸 */
    lv_anim_t ac_l;
    lv_anim_init(&ac_l);
    lv_anim_set_var(&ac_l, ch_l);
    lv_anim_set_exec_cb(&ac_l, set_opa);
    lv_anim_set_values(&ac_l, LV_OPA_COVER, LV_OPA_40);
    lv_anim_set_duration(&ac_l, 1800);
    lv_anim_set_playback_duration(&ac_l, 1800);
    lv_anim_set_repeat_delay(&ac_l, 200);
    lv_anim_set_repeat_count(&ac_l, LV_ANIM_REPEAT_INFINITE);
    lv_anim_set_path_cb(&ac_l, lv_anim_path_ease_in_out);
    lv_anim_start(&ac_l);
    lv_anim_t ac_r;
    lv_anim_init(&ac_r);
    lv_anim_set_var(&ac_r, ch_r);
    lv_anim_set_exec_cb(&ac_r, set_opa);
    lv_anim_set_values(&ac_r, LV_OPA_COVER, LV_OPA_40);
    lv_anim_set_duration(&ac_r, 1800);
    lv_anim_set_playback_duration(&ac_r, 1800);
    lv_anim_set_repeat_delay(&ac_r, 200);
    lv_anim_set_repeat_count(&ac_r, LV_ANIM_REPEAT_INFINITE);
    lv_anim_set_path_cb(&ac_r, lv_anim_path_ease_in_out);
    lv_anim_start(&ac_r);

    /* 嘴巴表情:微笑→张嘴→微笑循环 */
    lv_anim_t am;
    lv_anim_init(&am);
    lv_anim_set_var(&am, mouth);
    lv_anim_set_exec_cb(&am, set_height_cb);
    lv_anim_set_values(&am, 2, 5);
    lv_anim_set_duration(&am, 500);
    lv_anim_set_playback_duration(&am, 500);
    lv_anim_set_repeat_delay(&am, 2200);
    lv_anim_set_repeat_count(&am, LV_ANIM_REPEAT_INFINITE);
    lv_anim_set_path_cb(&am, lv_anim_path_ease_in_out);
    lv_anim_start(&am);

    /* 身体轻微浮动(呼吸感) */
    lv_anim_t af;
    lv_anim_init(&af);
    lv_anim_set_var(&af, a);
    lv_anim_set_exec_cb(&af, jump_y);
    lv_anim_set_values(&af, y, y - 2);
    lv_anim_set_duration(&af, 1500);
    lv_anim_set_playback_duration(&af, 1500);
    lv_anim_set_repeat_count(&af, LV_ANIM_REPEAT_INFINITE);
    lv_anim_set_path_cb(&af, lv_anim_path_ease_in_out);
    lv_anim_start(&af);

    start_blink(l);
    start_blink(r);
    return a;
}

static void jump_y(void *obj, int32_t value)
{
    lv_obj_set_y((lv_obj_t *)obj, value);
}

static void blink_eye(void *obj, int32_t value)
{
    lv_obj_set_style_opa((lv_obj_t *)obj, (lv_opa_t)value, 0);
}

static void set_opa(void *obj, int32_t value)
{
    lv_obj_set_style_opa((lv_obj_t *)obj, (lv_opa_t)value, 0);
}

static void set_height_cb(void *obj, int32_t value)
{
    lv_obj_set_height((lv_obj_t *)obj, value);
}

static void start_blink(lv_obj_t *eye)
{
    lv_anim_t anim;
    lv_anim_init(&anim);
    lv_anim_set_var(&anim, eye);
    lv_anim_set_exec_cb(&anim, blink_eye);
    lv_anim_set_values(&anim, LV_OPA_COVER, LV_OPA_20);
    lv_anim_set_duration(&anim, 70);
    lv_anim_set_playback_duration(&anim, 70);
    lv_anim_set_repeat_delay(&anim, 1700);
    lv_anim_set_repeat_count(&anim, LV_ANIM_REPEAT_INFINITE);
    lv_anim_set_path_cb(&anim, lv_anim_path_step);
    lv_anim_start(&anim);
}

void ui_pixel_mascot_jump(lv_obj_t *mascot)
{
    if (!mascot) return;
    int y = lv_obj_get_y(mascot);
    lv_anim_delete(mascot, jump_y);
    lv_anim_t anim;
    lv_anim_init(&anim);
    lv_anim_set_var(&anim, mascot);
    lv_anim_set_exec_cb(&anim, jump_y);
    lv_anim_set_values(&anim, y, y - 5);
    lv_anim_set_duration(&anim, 110);
    lv_anim_set_playback_duration(&anim, 140);
    lv_anim_set_path_cb(&anim, lv_anim_path_step);
    lv_anim_start(&anim);
}

void ui_pixel_set_selected(lv_obj_t *panel, bool selected, bool enabled)
{
    // 深色主题:未选中用深蓝面板色(白字清晰可见),选中用黄色高亮
    uint32_t color = !enabled ? 0x3A4A5A : (selected ? UI_YELLOW : UI_DARK_PANEL);
    lv_obj_set_style_bg_color(panel, lv_color_hex(color), 0);
    lv_obj_set_style_border_color(panel,
        lv_color_hex(selected ? 0xFFFFFF : UI_DARK_BORDER), 0);
}
