// main/photo_store.h —— FAT(带磨损均衡) 媒体存储与 config 持久化
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include "esp_err.h"
#include "app_config.h"
#include "media_catalog.h"

#define PHOTO_STORE_FREE_RESERVE (128u * 1024u)

esp_err_t photo_store_init(void);                            /* 挂载 FAT + 读 config */
uint32_t  photo_store_count(void);
bool      photo_store_healthy(void);
bool      photo_store_get_info(uint32_t idx, media_info_t *info);
bool      photo_store_item_snapshot(uint32_t idx, media_info_t *info, uint32_t *generation);
uint32_t  photo_store_snapshot(media_info_t *items, uint32_t capacity,
                               uint32_t *generation, bool *healthy);
uint32_t  photo_store_generation(void);
esp_err_t photo_store_space(uint32_t *total_bytes, uint32_t *free_bytes);
esp_err_t photo_store_start_media_add(media_type_t type, uint32_t expected_size, FILE **f);
esp_err_t photo_store_finish_media_add(void);
esp_err_t photo_store_abort_media_add(FILE *f);
bool      photo_store_read_at(uint32_t idx, uint32_t expected_generation,
                              uint32_t offset, void *out, size_t len);
bool      photo_store_read_fga_frame(uint32_t idx, uint32_t expected_generation,
                                     const fga_header_t *header, uint32_t offset,
                                     uint8_t *framebuffer, fga_frame_t *frame);
esp_err_t photo_store_start_add(FILE **f);                   /* 打开下一张照片供流式写入 */
esp_err_t photo_store_finish_add(void);                      /* 提交：count++ 并保存 config */
esp_err_t photo_store_abort_add(FILE *f);                    /* 失败：关闭并删除未完成文件 */
esp_err_t photo_store_delete(uint32_t idx);                  /* 删除 + 前移重命名 */
esp_err_t photo_store_load(uint32_t idx, uint16_t *fb);      /* 读整帧 153600B */
esp_err_t photo_store_load_band(uint32_t idx, uint16_t *fb, uint16_t band_top); /* 读一条带 */
const afc_config_t *photo_store_config(void);
esp_err_t photo_store_set_config(const afc_config_t *c);
void      photo_store_name(char *buf, size_t n, uint32_t idx);
void      photo_store_lock(void);                             /* 供在锁内直接读文件（如缩略图） */
void      photo_store_unlock(void);
