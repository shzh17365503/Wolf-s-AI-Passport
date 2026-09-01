#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "media_catalog.h"

#define WEB_THUMB_WIDTH 60u
#define WEB_THUMB_HEIGHT 80u
#define WEB_MEDIA_FREE_RESERVE (128u * 1024u)

typedef enum {
    WEB_MEDIA_UPLOAD_OK = 0,
    WEB_MEDIA_UPLOAD_BAD_SIZE,
    WEB_MEDIA_UPLOAD_FULL,
    WEB_MEDIA_UPLOAD_NO_SPACE,
    WEB_MEDIA_UPLOAD_UNHEALTHY,
} web_media_upload_result_t;

typedef bool (*web_media_read_fn)(void *ctx, uint32_t offset, void *out, size_t len);

web_media_upload_result_t web_media_check_upload(media_type_t type, uint32_t content_length,
                                                 uint32_t item_count, bool store_healthy,
                                                 uint32_t free_bytes);
size_t web_media_list_header(char *out, size_t out_size, uint32_t count,
                             uint32_t total_bytes, uint32_t free_bytes);
size_t web_media_list_item(char *out, size_t out_size, uint32_t index,
                           const media_info_t *info);
bool web_media_thumbnail_rows(const media_info_t *info, web_media_read_fn read, void *read_ctx,
                              uint32_t first_output_row, uint32_t output_rows,
                              uint8_t *out, size_t out_size);
