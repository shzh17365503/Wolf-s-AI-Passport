// main/photo_store.c
#include <string.h>
#include <stdio.h>
#include <stdbool.h>
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "wear_levelling.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "photo_store.h"

static const char *TAG = "photostore";
static afc_config_t s_cfg;
static bool s_mounted = false;
static wl_handle_t s_wl_handle = WL_INVALID_HANDLE;
static SemaphoreHandle_t s_mutex = NULL;
static media_catalog_t s_catalog;
static bool s_upload_active = false;
static media_type_t s_upload_type = MEDIA_PHOTO;
static uint32_t s_upload_expected_size = 0;

static void lock(void)   { if (s_mutex) xSemaphoreTakeRecursive(s_mutex, portMAX_DELAY); }
static void unlock(void) { if (s_mutex) xSemaphoreGiveRecursive(s_mutex); }

static const char *catalog_error_name(media_catalog_error_t error)
{
    switch (error) {
    case MEDIA_CATALOG_PATH: return "path";
    case MEDIA_CATALOG_MIGRATION: return "migration";
    case MEDIA_CATALOG_DUPLICATE: return "duplicate";
    case MEDIA_CATALOG_GAP: return "gap";
    case MEDIA_CATALOG_INVALID_FILE: return "invalid-file";
    case MEDIA_CATALOG_IO: return "io";
    default: return "none";
    }
}

static void clamp_current_locked(void)
{
    if (s_cfg.count == 0) s_cfg.cur_index = -1;
    else if (s_cfg.cur_index < 0) s_cfg.cur_index = 0;
    else if (s_cfg.cur_index >= (int32_t)s_cfg.count) s_cfg.cur_index = (int32_t)s_cfg.count - 1;
}

static esp_err_t save_config_locked(void)
{
    FILE *f = fopen("/fs/config.bin", "wb");
    if (!f) return ESP_FAIL;
    size_t n = fwrite(&s_cfg, 1, sizeof(s_cfg), f);
    int close_ret = fclose(f);
    return (n == sizeof(s_cfg) && close_ret == 0) ? ESP_OK : ESP_FAIL;
}

/* 供 HTTP 缩略图读取等需要在锁内直接读文件时使用 */
void photo_store_lock(void)   { lock(); }
void photo_store_unlock(void) { unlock(); }

esp_err_t photo_store_init(void)
{
    afc_config_defaults(&s_cfg);
    s_mutex = xSemaphoreCreateRecursiveMutex();
    if (!s_mutex) return ESP_ERR_NO_MEM;

    const esp_vfs_fat_mount_config_t mount_cfg = {
        .format_if_mount_failed = true,
        .max_files = 8,
        .allocation_unit_size = CONFIG_WL_SECTOR_SIZE,
    };
    esp_err_t err = esp_vfs_fat_spiflash_mount_rw_wl("/fs", "photos", &mount_cfg, &s_wl_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "FAT 挂载失败: %s", esp_err_to_name(err));
        return err;
    }
    s_mounted = true;

    FILE *config = fopen("/fs/config.bin", "rb");
    if (config) {
        size_t n = fread(&s_cfg, 1, sizeof(s_cfg), config);
        if (fclose(config) != 0 || n != sizeof(s_cfg)) afc_config_defaults(&s_cfg);
    }

    lock();
    bool healthy = media_catalog_scan(&s_catalog, "/fs");
    if (!healthy) {
        ESP_LOGE(TAG, "媒体目录异常: type=%s index=%lu，已禁止修改",
                 catalog_error_name(s_catalog.error),
                 (unsigned long)s_catalog.error_index);
    }
    if (s_cfg.count != s_catalog.count) {
        ESP_LOGW(TAG, "同步媒体数量: config=%lu disk=%lu",
                 (unsigned long)s_cfg.count, (unsigned long)s_catalog.count);
        s_cfg.count = s_catalog.count;
        clamp_current_locked();
        save_config_locked();
    }
    unlock();
    return ESP_OK;
}

void photo_store_name(char *buf, size_t n, uint32_t idx)
{
    lock();
    media_type_t type = MEDIA_PHOTO;
    if (idx < s_catalog.count) type = s_catalog.items[idx].type;
    if (!media_catalog_name(&s_catalog, idx, type, buf, n) && n > 0) buf[0] = '\0';
    unlock();
}

uint32_t photo_store_count(void)
{
    lock();
    uint32_t c = s_catalog.count;
    unlock();
    return c;
}

bool photo_store_healthy(void)
{
    lock();
    bool healthy = s_catalog.healthy;
    unlock();
    return healthy;
}

bool photo_store_get_info(uint32_t idx, media_info_t *info)
{
    lock();
    bool ok = media_catalog_get(&s_catalog, idx, info);
    unlock();
    return ok;
}

bool photo_store_item_snapshot(uint32_t idx, media_info_t *info, uint32_t *generation)
{
    lock();
    bool ok = media_catalog_get(&s_catalog, idx, info);
    if (ok && generation) *generation = s_catalog.layout_generation;
    unlock();
    return ok;
}

uint32_t photo_store_snapshot(media_info_t *items, uint32_t capacity,
                              uint32_t *generation, bool *healthy)
{
    lock();
    uint32_t count = s_catalog.count;
    uint32_t copied = count < capacity ? count : capacity;
    if (items && copied > 0)
        memcpy(items, s_catalog.items, (size_t)copied * sizeof(items[0]));
    if (generation) *generation = s_catalog.layout_generation;
    if (healthy) *healthy = s_catalog.healthy;
    unlock();
    return count;
}

uint32_t photo_store_generation(void)
{
    lock();
    uint32_t generation = s_catalog.layout_generation;
    unlock();
    return generation;
}

esp_err_t photo_store_space(uint32_t *total_bytes, uint32_t *free_bytes)
{
    uint64_t total = 0;
    uint64_t free = 0;
    esp_err_t err = esp_vfs_fat_info("/fs", &total, &free);
    if (err != ESP_OK) return err;
    if (total > UINT32_MAX || free > UINT32_MAX) return ESP_ERR_INVALID_SIZE;
    if (total_bytes) *total_bytes = (uint32_t)total;
    if (free_bytes) *free_bytes = (uint32_t)free;
    return ESP_OK;
}

esp_err_t photo_store_start_media_add(media_type_t type, uint32_t expected_size, FILE **f)
{
    if (!f) return ESP_ERR_INVALID_ARG;
    *f = NULL;
    if ((type == MEDIA_PHOTO && expected_size != MEDIA_PHOTO_BYTES) ||
        (type == MEDIA_ANIMATION &&
         (expected_size < FGA_HEADER_SIZE + 8u + FGA_FRAME_BYTES ||
          expected_size > FGA_MAX_FILE_SIZE))) return ESP_ERR_INVALID_SIZE;

    lock();
    if (!s_mounted || !s_catalog.healthy || s_upload_active) {
        unlock();
        return ESP_ERR_INVALID_STATE;
    }
    if (s_catalog.count >= MEDIA_MAX_ITEMS) {
        unlock();
        return ESP_ERR_NO_MEM;
    }
    uint32_t free_bytes = 0;
    esp_err_t space_err = photo_store_space(NULL, &free_bytes);
    if (space_err != ESP_OK || free_bytes < expected_size ||
        free_bytes - expected_size < PHOTO_STORE_FREE_RESERVE) {
        unlock();
        return space_err == ESP_OK ? ESP_ERR_NO_MEM : space_err;
    }

    media_catalog_abort_temp(&s_catalog);
    char temp[MEDIA_PATH_MAX];
    if (!media_catalog_temp_name(&s_catalog, temp, sizeof(temp))) {
        unlock();
        return ESP_FAIL;
    }
    FILE *opened = fopen(temp, "wb");
    if (!opened) {
        unlock();
        return ESP_FAIL;
    }
    s_upload_active = true;
    s_upload_type = type;
    s_upload_expected_size = expected_size;
    *f = opened;
    unlock();
    return ESP_OK;
}

esp_err_t photo_store_finish_media_add(void)
{
    lock();
    if (!s_upload_active) {
        unlock();
        return ESP_ERR_INVALID_STATE;
    }
    media_info_t committed;
    if (!media_catalog_commit_temp(&s_catalog, s_upload_type,
                                   s_upload_expected_size, &committed)) {
        media_catalog_abort_temp(&s_catalog);
        s_upload_active = false;
        s_upload_expected_size = 0;
        unlock();
        return ESP_ERR_INVALID_SIZE;
    }

    s_upload_active = false;
    s_upload_expected_size = 0;
    s_cfg.count = s_catalog.count;
    if (s_cfg.cur_index < 0) s_cfg.cur_index = 0;
    esp_err_t err = save_config_locked();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "保存配置失败，回滚新媒体");
        if (!media_catalog_delete(&s_catalog, s_catalog.count - 1))
            ESP_LOGE(TAG, "回滚新媒体失败，目录已禁止修改");
        s_cfg.count = s_catalog.count;
        clamp_current_locked();
    }
    unlock();
    return err;
}

esp_err_t photo_store_abort_media_add(FILE *f)
{
    lock();
    bool ok = true;
    if (f && fclose(f) != 0) ok = false;
    if (!media_catalog_abort_temp(&s_catalog)) ok = false;
    s_upload_active = false;
    s_upload_expected_size = 0;
    unlock();
    return ok ? ESP_OK : ESP_FAIL;
}

bool photo_store_read_at(uint32_t idx, uint32_t expected_generation,
                         uint32_t offset, void *out, size_t len)
{
    lock();
    bool ok = media_catalog_read_at(&s_catalog, idx, expected_generation,
                                    offset, out, len);
    unlock();
    return ok;
}

typedef struct {
    FILE *file;
    uint32_t size;
    uint32_t position;
} frame_file_reader_t;

static bool frame_file_read(void *ctx, uint32_t offset, void *out, size_t len)
{
    frame_file_reader_t *reader = ctx;
    if (!reader || !out || (uint64_t)offset + len > reader->size) return false;
    if (offset != reader->position && fseek(reader->file, (long)offset, SEEK_SET) != 0)
        return false;
    if (fread(out, 1, len, reader->file) != len) return false;
    reader->position = offset + (uint32_t)len;
    return true;
}

bool photo_store_read_fga_frame(uint32_t idx, uint32_t expected_generation,
                                const fga_header_t *header, uint32_t offset,
                                uint8_t *framebuffer, fga_frame_t *frame)
{
    if (!header || !framebuffer || !frame) return false;
    lock();
    bool ok = false;
    char path[MEDIA_PATH_MAX];
    if (!s_mounted || !s_catalog.healthy || idx >= s_catalog.count ||
        expected_generation != s_catalog.layout_generation ||
        s_catalog.items[idx].type != MEDIA_ANIMATION ||
        s_catalog.items[idx].size != header->file_size ||
        !media_catalog_name(&s_catalog, idx, MEDIA_ANIMATION, path, sizeof(path))) {
        unlock();
        return false;
    }

    FILE *file = fopen(path, "rb");
    if (file) {
        frame_file_reader_t context = {
            .file = file,
            .size = header->file_size,
            .position = 0,
        };
        fga_reader_t reader = { .read = frame_file_read, .ctx = &context };
        ok = fga_read_frame(&reader, header, offset, framebuffer,
                            FGA_FRAME_BYTES, frame);
        if (fclose(file) != 0) ok = false;
    }
    unlock();
    return ok;
}

esp_err_t photo_store_start_add(FILE **f)
{
    return photo_store_start_media_add(MEDIA_PHOTO, MEDIA_PHOTO_BYTES, f);
}

esp_err_t photo_store_finish_add(void)
{
    return photo_store_finish_media_add();
}

esp_err_t photo_store_abort_add(FILE *f)
{
    return photo_store_abort_media_add(f);
}

esp_err_t photo_store_delete(uint32_t idx)
{
    lock();
    if (!s_mounted || !s_catalog.healthy) { unlock(); return ESP_ERR_INVALID_STATE; }
    if (idx >= s_catalog.count) { unlock(); return ESP_ERR_INVALID_ARG; }
    if (!media_catalog_delete(&s_catalog, idx)) {
        ESP_LOGE(TAG, "删除媒体失败: index=%lu type=%s error_index=%lu",
                 (unsigned long)idx, catalog_error_name(s_catalog.error),
                 (unsigned long)s_catalog.error_index);
        unlock();
        return ESP_FAIL;
    }
    s_cfg.count = s_catalog.count;
    clamp_current_locked();
    esp_err_t save_err = save_config_locked();
    unlock();
    return save_err;
}

esp_err_t photo_store_load(uint32_t idx, uint16_t *fb)
{
    lock();
    media_info_t info;
    if (!s_mounted || !media_catalog_get(&s_catalog, idx, &info)) {
        unlock();
        return ESP_ERR_INVALID_ARG;
    }
    if (info.type != MEDIA_PHOTO) {
        unlock();
        return ESP_ERR_NOT_SUPPORTED;
    }
    bool ok = media_catalog_read_at(&s_catalog, idx, s_catalog.layout_generation,
                                    0, fb, AFC_FRAME_BYTES);
    unlock();
    return ok ? ESP_OK : ESP_FAIL;
}

/* 分带读取:照片按行线性存储,条带 band_top 起始的一整行区段是文件内一段连续字节 */
esp_err_t photo_store_load_band(uint32_t idx, uint16_t *fb, uint16_t band_top)
{
    lock();
    media_info_t info;
    if (!s_mounted || !media_catalog_get(&s_catalog, idx, &info)) {
        unlock();
        return ESP_ERR_INVALID_ARG;
    }
    if (info.type != MEDIA_PHOTO) {
        unlock();
        return ESP_ERR_NOT_SUPPORTED;
    }
    uint32_t offset = (uint32_t)band_top * AFC_LCD_W * 2u;
    uint32_t len = (uint32_t)AFC_BAND_PIXELS * 2u;
    if (offset + len > AFC_FRAME_BYTES) len = AFC_FRAME_BYTES - offset;
    bool ok = media_catalog_read_at(&s_catalog, idx, s_catalog.layout_generation,
                                    offset, fb, len);
    unlock();
    return ok ? ESP_OK : ESP_FAIL;
}

const afc_config_t *photo_store_config(void) { return &s_cfg; }

esp_err_t photo_store_set_config(const afc_config_t *c)
{
    esp_err_t e;
    lock();
    if (!s_mounted) { unlock(); return ESP_FAIL; }
    s_cfg = *c;
    s_cfg.count = s_catalog.count;
    clamp_current_locked();
    e = save_config_locked();
    unlock();
    return e;
}
