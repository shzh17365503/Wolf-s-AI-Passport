#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "fga_format.h"

/* 内部目录扫描保护上限；用户可用容量由 FAT 剩余空间决定。 */
#define MEDIA_MAX_ITEMS 64u
#define MEDIA_PHOTO_BYTES FGA_FRAME_BYTES
#define MEDIA_PATH_MAX 192u

typedef enum {
    MEDIA_PHOTO = 0,
    MEDIA_ANIMATION = 1,
} media_type_t;

typedef struct {
    media_type_t type;
    uint32_t size;
    uint16_t frame_count;
    uint32_t duration_ms;
} media_info_t;

typedef enum {
    MEDIA_CATALOG_OK = 0,
    MEDIA_CATALOG_PATH,
    MEDIA_CATALOG_MIGRATION,
    MEDIA_CATALOG_DUPLICATE,
    MEDIA_CATALOG_GAP,
    MEDIA_CATALOG_INVALID_FILE,
    MEDIA_CATALOG_IO,
} media_catalog_error_t;

typedef struct {
    char root[MEDIA_PATH_MAX];
    media_info_t items[MEDIA_MAX_ITEMS];
    uint32_t count;
    uint32_t layout_generation;
    media_catalog_error_t error;
    uint32_t error_index;
    bool healthy;
} media_catalog_t;

bool media_catalog_scan(media_catalog_t *catalog, const char *root);
bool media_catalog_get(const media_catalog_t *catalog, uint32_t index, media_info_t *info);
bool media_catalog_name(const media_catalog_t *catalog, uint32_t index, media_type_t type,
                        char *out, size_t out_size);
bool media_catalog_temp_name(const media_catalog_t *catalog, char *out, size_t out_size);
bool media_catalog_commit_temp(media_catalog_t *catalog, media_type_t type,
                               uint32_t expected_size, media_info_t *committed_info);
bool media_catalog_abort_temp(media_catalog_t *catalog);
bool media_catalog_delete(media_catalog_t *catalog, uint32_t index);
bool media_catalog_read_at(const media_catalog_t *catalog, uint32_t index,
                           uint32_t expected_generation, uint32_t offset,
                           void *out, size_t len);
