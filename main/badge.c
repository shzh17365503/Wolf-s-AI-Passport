// main/badge.c —— 电子工牌数据模型实现
//
// 文本配置(3 张工牌)存 NVS;照片存 FAT(photos 分区) /fs/badgeN.img。
// FAT 挂载与相册共用 "/fs",幂等挂载:若相册已挂载本分区,此处不再重复挂载。
#include <stdio.h>
#include <string.h>
#include "badge.h"
#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "esp_vfs_fat.h"
#include "wear_levelling.h"

static const char *TAG = "badge";

#define BADGE_NVS_NS    "badge"
#define BADGE_NVS_KEY   "cfg"
#define PHOTO_PATH_FMT  "/fs/badge%u.img"
#define PHOTO_TMP_FMT   "/fs/badge%u.tmp"    /* 先写临时文件,成功后才改名,避免上传中断破坏旧照片 */

static bool s_fs_mounted = false;
static bool s_fs_avail   = false;   /* /fs 可写(相册已挂载时也置 true) */
static volatile uint32_t s_generation = 1;  /* 配置/照片变更代次 */

uint32_t badge_generation(void) { return s_generation; }

static const char *STATUS_NAMES[BADGE_STATUS_COUNT] = {
    "在岗", "会议中", "忙碌", "外出", "休假"
};

const char *badge_status_name(int32_t status)
{
    if (status < 0 || status >= BADGE_STATUS_COUNT) return "不显示";
    return STATUS_NAMES[status];
}

bool badge_status_valid(int32_t status)
{
    return status >= 0 && status < BADGE_STATUS_COUNT;
}

static void badge_info_default(badge_info_t *b)
{
    memset(b, 0, sizeof(*b));
    b->status = BADGE_STATUS_HIDDEN;
    /* 出厂无默认工牌信息:姓名/公司/职务留空,由手机后台填写 */
}

static esp_err_t fs_ensure(void)
{
    if (s_fs_avail) return ESP_OK;
    if (!s_fs_mounted) {
        /* 探测 "/fs" 是否已由相册挂载:能写测试文件即认为可用,无需重复挂载 */
        FILE *probe = fopen("/fs/.badge_probe", "wb");
        if (probe) {
            fclose(probe);
            remove("/fs/.badge_probe");
            s_fs_avail = true;
            return ESP_OK;
        }

        const esp_vfs_fat_mount_config_t mount_cfg = {
            .format_if_mount_failed = true,
            .max_files = 8,
            .allocation_unit_size = CONFIG_WL_SECTOR_SIZE,
        };
        static wl_handle_t s_wl = WL_INVALID_HANDLE;
        esp_err_t err = esp_vfs_fat_spiflash_mount_rw_wl("/fs", "photos", &mount_cfg, &s_wl);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "FAT 挂载失败: %s", esp_err_to_name(err));
            return err;
        }
        s_fs_mounted = true;
        s_fs_avail = true;
    }
    return ESP_OK;
}

esp_err_t badge_fs_mount(void)
{
    return fs_ensure();
}

esp_err_t badge_init(void)
{
    /* NVS 基础设施(幂等) */
    esp_err_t e = nvs_flash_init();
    if (e == ESP_ERR_NVS_NO_FREE_PAGES || e == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        e = nvs_flash_init();
    }
    if (e != ESP_OK) return e;

    /* 首次启动写入默认配置,保证无 NVS 记录时也能列出 3 张空工牌 */
    nvs_handle_t h;
    if (nvs_open(BADGE_NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        if (nvs_get_blob(h, BADGE_NVS_KEY, NULL, &(size_t){0}) == ESP_ERR_NVS_NOT_FOUND) {
            badge_info_t def[BADGE_COUNT];
            for (int i = 0; i < BADGE_COUNT; i++) badge_info_default(&def[i]);
            nvs_set_blob(h, BADGE_NVS_KEY, def, sizeof(def));
            nvs_commit(h);
        }
        nvs_close(h);
    }
    /* 注意:不在入口阶段提前挂载 /fs,以免在 esp_wifi_init(badge_web_start)之前
     * 消耗堆内存导致 WiFi 初始化失败整机重启。/fs 仍由首次照片读写时懒挂载。 */
    return ESP_OK;
}

esp_err_t badge_load_all(badge_info_t out[BADGE_COUNT])
{
    if (!out) return ESP_ERR_INVALID_ARG;
    for (int i = 0; i < BADGE_COUNT; i++) badge_info_default(&out[i]);

    badge_init();
    nvs_handle_t h;
    if (nvs_open(BADGE_NVS_NS, NVS_READONLY, &h) != ESP_OK) return ESP_FAIL;
    size_t len = sizeof(badge_info_t) * BADGE_COUNT;
    esp_err_t e = nvs_get_blob(h, BADGE_NVS_KEY, out, &len);
    nvs_close(h);
    if (e == ESP_OK && len == sizeof(badge_info_t) * BADGE_COUNT) {
        /* 保证字符串边界安全 */
        for (int i = 0; i < BADGE_COUNT; i++) {
            out[i].name[BADGE_NAME_MAX - 1] = '\0';
            out[i].company[BADGE_COMPANY_MAX - 1] = '\0';
            out[i].title[BADGE_TITLE_MAX - 1] = '\0';
            out[i].qr[BADGE_QR_MAX - 1] = '\0';
            if (!badge_status_valid(out[i].status)) out[i].status = BADGE_STATUS_HIDDEN;
        }
        return ESP_OK;
    }
    return ESP_OK;   /* 无记录时返回默认空工牌 */
}

esp_err_t badge_save_all(const badge_info_t in[BADGE_COUNT])
{
    if (!in) return ESP_ERR_INVALID_ARG;
    badge_init();
    nvs_handle_t h;
    if (nvs_open(BADGE_NVS_NS, NVS_READWRITE, &h) != ESP_OK) return ESP_FAIL;
    esp_err_t e = nvs_set_blob(h, BADGE_NVS_KEY, in, sizeof(badge_info_t) * BADGE_COUNT);
    if (e == ESP_OK) e = nvs_commit(h);
    nvs_close(h);
    if (e == ESP_OK) s_generation++;
    return e;
}

esp_err_t badge_photo_save(int idx, const uint8_t *rgb565, size_t bytes)
{
    if (idx < 0 || idx >= BADGE_COUNT || !rgb565 || bytes != BADGE_PHOTO_SIZE)
        return ESP_ERR_INVALID_ARG;
    if (fs_ensure() != ESP_OK) return ESP_ERR_NO_MEM;

    char path[32];
    snprintf(path, sizeof(path), PHOTO_PATH_FMT, (unsigned)idx);
    FILE *f = fopen(path, "wb");
    if (!f) { ESP_LOGE(TAG, "photo save %s: fopen 失败", path); return ESP_FAIL; }
    size_t n = fwrite(rgb565, 1, bytes, f);
    int c = fclose(f);
    if (n == bytes && c == 0) { s_generation++; return ESP_OK; }
    ESP_LOGE(TAG, "photo save %s: 写入不完整(n=%u/%u)", path, (unsigned)n, (unsigned)bytes);
    return ESP_FAIL;
}

esp_err_t badge_photo_load(int idx, uint16_t *fb, int w, int h)
{
    if (idx < 0 || idx >= BADGE_COUNT || !fb || w != BADGE_PHOTO_W || h != BADGE_PHOTO_H)
        return ESP_ERR_INVALID_ARG;
    if (fs_ensure() != ESP_OK) return ESP_ERR_NO_MEM;

    char path[32];
    snprintf(path, sizeof(path), PHOTO_PATH_FMT, (unsigned)idx);
    FILE *f = fopen(path, "rb");
    if (!f) return ESP_FAIL;
    size_t n = fread(fb, 2, BADGE_PHOTO_SIZE / 2, f);
    int c = fclose(f);
    return (n == BADGE_PHOTO_SIZE / 2 && c == 0) ? ESP_OK : ESP_FAIL;
}

bool badge_photo_exists(int idx)
{
    if (idx < 0 || idx >= BADGE_COUNT || fs_ensure() != ESP_OK) return false;
    char path[32];
    snprintf(path, sizeof(path), PHOTO_PATH_FMT, (unsigned)idx);
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    fclose(f);
    return true;
}

/* 按行读取某工牌照片的第 row 行(BADGE_PHOTO_W 个像素)到 dst;
 * 供渲染时按当前条带逐行流式读取,避免常驻 28KB 整张缓冲挤占 WiFi/FAT 初始化堆。
 *
 * Web 上传存的是标准 RGB565 小端序(低字节在前)。而画面经
 * esp_lcd_panel_draw_bitmap 直接裸送 ST7789 时,要求每个像素【高字节在前】,
 * 否则整张照片 R/B 错乱、看起来花/乱。故读出后逐像素字节交换再交渲染。 */
bool badge_photo_row(int idx, int row, uint16_t *dst)
{
    if (idx < 0 || idx >= BADGE_COUNT || row < 0 || row >= BADGE_PHOTO_H || !dst)
        return false;
    if (fs_ensure() != ESP_OK) return false;
    char path[32];
    snprintf(path, sizeof(path), PHOTO_PATH_FMT, (unsigned)idx);
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    long off = (long)row * BADGE_PHOTO_W * 2;
    bool ok = (fseek(f, off, SEEK_SET) == 0 &&
               fread(dst, 2, BADGE_PHOTO_W, f) == BADGE_PHOTO_W);
    fclose(f);
    if (ok)
        for (int i = 0; i < BADGE_PHOTO_W; i++)
            dst[i] = (uint16_t)((dst[i] << 8) | (dst[i] >> 8));
    return ok;
}

/* ── 照片流式写入 ──────────────────────────────────────────────────
 * 上传 28KB 照片时不在栈上/堆上一次性分配整张缓冲(SoftAP+httpd 活跃下
 * 28KB 常驻分配易失败),改为开临时文件、分块写入,成功后才改名提交。 */

FILE *badge_photo_open_write(int idx)
{
    if (idx < 0 || idx >= BADGE_COUNT) return NULL;
    if (fs_ensure() != ESP_OK) return NULL;
    char path[32];
    snprintf(path, sizeof(path), PHOTO_TMP_FMT, (unsigned)idx);
    return fopen(path, "wb");
}

/* 数据写满后提交:校验大小,临时文件改名为实际 .img 并递增代次(触发设备重载)。 */
esp_err_t badge_photo_finish_write(int idx, FILE *f)
{
    if (!f) return ESP_ERR_INVALID_ARG;
    long sz = -1;
    if (fseek(f, 0, SEEK_END) != 0 || (sz = ftell(f)) < 0) {
        fclose(f);
        return ESP_ERR_INVALID_SIZE;
    }
    if (fclose(f) != 0) return ESP_FAIL;
    if (sz != (long)BADGE_PHOTO_SIZE) {
        char path[32];
        snprintf(path, sizeof(path), PHOTO_TMP_FMT, (unsigned)idx);
        remove(path);
        return ESP_ERR_INVALID_SIZE;
    }
    char tmp[32], dst[32];
    snprintf(tmp, sizeof(tmp), PHOTO_TMP_FMT, (unsigned)idx);
    snprintf(dst, sizeof(dst), PHOTO_PATH_FMT, (unsigned)idx);
    /* FATFS 的 rename() 不会覆盖已存在文件:必须先删旧 .img 再改名。
     * 若期间 rename 仍失败,保留旧照片(删掉残缺 tmp),避免照片丢失。 */
    remove(dst);
    if (rename(tmp, dst) != 0) {
        remove(tmp);
        ESP_LOGE(TAG, "photo commit %s: rename 失败", dst);
        return ESP_FAIL;
    }
    s_generation++;
    return ESP_OK;
}

/* 上传中断/失败时放弃:关闭并删除临时文件,保留原 .img 照片。 */
void badge_photo_abort_write(int idx, FILE *f)
{
    if (f) fclose(f);
    if (idx < 0 || idx >= BADGE_COUNT) return;
    char path[32];
    snprintf(path, sizeof(path), PHOTO_TMP_FMT, (unsigned)idx);
    remove(path);
}