// main/badge.h —— 电子工牌数据模型
//
// 支持 3 张工牌，每张含 姓名/公司/职务/即时状态/二维码内容。文本配置存 NVS；
// 照片以原始 RGB565 图片存 FAT(photos 分区) 的 /fs/badgeN.img。
// 与相册(photo_store)共用 "/fs" FAT 挂载点，但文件彼此独立，互不干扰。
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include "esp_err.h"

#define BADGE_COUNT       3

/* 后台输入限制与相册设定一致:姓名48字节/公司96字节/职务64字节,
 * 这里留出 UTF-8 中文字节余量,字段按字节上限截断保存。 */
#define BADGE_NAME_MAX     24
#define BADGE_COMPANY_MAX  24
#define BADGE_TITLE_MAX    24
#define BADGE_STATUS_MAX   16
#define BADGE_QR_MAX       96        /* 二维码内容上限(字节) */

#define BADGE_PHOTO_W      120       /* 工牌照片宽(像素) */
#define BADGE_PHOTO_H      120       /* 工牌照片高(像素) */
#define BADGE_PHOTO_SIZE   (BADGE_PHOTO_W * BADGE_PHOTO_H * 2)  /* RGB565 原始字节 */

/* 即时状态枚举值,与后台下拉一致; -1 表示"不显示" */
enum {
    BADGE_STATUS_ON_DUTY = 0,  /* 在岗 */
    BADGE_STATUS_MEETING,      /* 会议中 */
    BADGE_STATUS_BUSY,         /* 忙碌 */
    BADGE_STATUS_OUT,          /* 外出 */
    BADGE_STATUS_LEAVE,        /* 休假 */
    BADGE_STATUS_COUNT,
    BADGE_STATUS_HIDDEN = -1   /* 不显示 */
};

typedef struct {
    char    name[BADGE_NAME_MAX];     /* 姓名(UTF-8) */
    char    company[BADGE_COMPANY_MAX]; /* 公司名称 */
    char    title[BADGE_TITLE_MAX];   /* 职务 */
    int32_t status;                   /* 即时状态, BADGE_STATUS_* 或 HIDDEN */
    char    qr[BADGE_QR_MAX];         /* 二维码内容;空串则默认编码名片文本 */
} badge_info_t;

/* 挂载 FAT(photos)。应在启动 WiFi 之前调用,避免 WiFi 占用堆后挂载失败。幂等。 */
esp_err_t badge_fs_mount(void);

/* 挂载 FAT(photos) 并(首次)从 NVS 装载配置。重复调用幂等。 */
esp_err_t badge_init(void);

/* 装载全部工牌到 out[](边界自动截断到 BADGE_COUNT),未配置时填默认值 */
esp_err_t badge_load_all(badge_info_t out[BADGE_COUNT]);
esp_err_t badge_save_all(const badge_info_t in[BADGE_COUNT]);

/* 保存/读取某工牌照片(原始 RGB565, BADGE_PHOTO_W x BADGE_PHOTO_H) */
esp_err_t badge_photo_save(int idx, const uint8_t *rgb565, size_t bytes);
esp_err_t badge_photo_load(int idx, uint16_t *fb, int w, int h);
bool      badge_photo_exists(int idx);
bool      badge_photo_row(int idx, int row, uint16_t *dst);

/* 照片流式写入(避开一次性 28KB 堆分配):打开临时文件→分块 fwrite→提交/中止 */
FILE     *badge_photo_open_write(int idx);
esp_err_t badge_photo_finish_write(int idx, FILE *f);
void      badge_photo_abort_write(int idx, FILE *f);

/* 即时状态中文名;非法值回退"不显示" */
const char *badge_status_name(int32_t status);
bool        badge_status_valid(int32_t status);

/* 配置/照片变更代次:后台保存(文本或照片)会递增;设备端据此感知外部修改并重载 */
uint32_t    badge_generation(void);