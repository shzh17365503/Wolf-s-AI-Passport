#include "web_media.h"

#include <stdio.h>

#define WEB_THUMB_SOURCE_ROWS_MAX 4u

web_media_upload_result_t web_media_check_upload(media_type_t type, uint32_t content_length,
                                                 uint32_t item_count, bool store_healthy,
                                                 uint32_t free_bytes)
{
    bool size_valid = type == MEDIA_PHOTO
        ? content_length == MEDIA_PHOTO_BYTES
        : type == MEDIA_ANIMATION &&
          content_length >= FGA_HEADER_SIZE + 8u + FGA_FRAME_BYTES &&
          content_length <= FGA_MAX_FILE_SIZE;
    if (!size_valid) return WEB_MEDIA_UPLOAD_BAD_SIZE;
    if (!store_healthy) return WEB_MEDIA_UPLOAD_UNHEALTHY;
    if (item_count >= MEDIA_MAX_ITEMS) return WEB_MEDIA_UPLOAD_FULL;
    if (free_bytes < content_length ||
        free_bytes - content_length < WEB_MEDIA_FREE_RESERVE)
        return WEB_MEDIA_UPLOAD_NO_SPACE;
    return WEB_MEDIA_UPLOAD_OK;
}

size_t web_media_list_header(char *out, size_t out_size, uint32_t count,
                             uint32_t total_bytes, uint32_t free_bytes)
{
    if (!out || out_size == 0) return 0;
    int written = snprintf(out, out_size,
                           "{\"count\":%lu,\"totalBytes\":%lu,"
                           "\"freeBytes\":%lu,\"items\":[",
                           (unsigned long)count, (unsigned long)total_bytes,
                           (unsigned long)free_bytes);
    if (written < 0 || (size_t)written >= out_size) {
        out[0] = '\0';
        return 0;
    }
    return (size_t)written;
}

size_t web_media_list_item(char *out, size_t out_size, uint32_t index,
                           const media_info_t *info)
{
    if (!out || out_size == 0 || !info) return 0;
    int written = snprintf(out, out_size,
                           "%s{\"type\":\"%s\",\"size\":%lu,\"frames\":%lu,"
                           "\"durationMs\":%lu}",
                           index == 0 ? "" : ",",
                           info->type == MEDIA_ANIMATION ? "gif" : "photo",
                           (unsigned long)info->size,
                           (unsigned long)info->frame_count,
                           (unsigned long)info->duration_ms);
    if (written < 0 || (size_t)written >= out_size) {
        out[0] = '\0';
        return 0;
    }
    return (size_t)written;
}

static uint16_t read_pixel(const uint8_t *p, media_type_t type)
{
    if (type == MEDIA_ANIMATION)
        return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

bool web_media_thumbnail_rows(const media_info_t *info, web_media_read_fn read, void *read_ctx,
                              uint32_t first_output_row, uint32_t output_rows,
                              uint8_t *out, size_t out_size)
{
    if (!info || !read || !out || output_rows == 0 ||
        first_output_row >= WEB_THUMB_HEIGHT ||
        output_rows > WEB_THUMB_HEIGHT - first_output_row ||
        out_size < (size_t)output_rows * WEB_THUMB_WIDTH * 2u) return false;
    uint32_t pixel_base = info->type == MEDIA_ANIMATION ? FGA_HEADER_SIZE + 8u : 0u;
    if (info->type != MEDIA_PHOTO && info->type != MEDIA_ANIMATION) return false;
    if ((uint64_t)pixel_base + FGA_FRAME_BYTES > info->size) return false;

    uint8_t source_rows[WEB_THUMB_SOURCE_ROWS_MAX][FGA_WIDTH * 2u];
    for (uint32_t output_y = first_output_row;
         output_y < first_output_row + output_rows; output_y++) {
        uint32_t y0 = (output_y * FGA_HEIGHT) / WEB_THUMB_HEIGHT;
        uint32_t y1 = ((output_y + 1u) * FGA_HEIGHT + WEB_THUMB_HEIGHT - 1u) /
                      WEB_THUMB_HEIGHT;
        if (y1 > FGA_HEIGHT) y1 = FGA_HEIGHT;
        uint32_t row_count = y1 - y0;
        if (row_count == 0 || row_count > WEB_THUMB_SOURCE_ROWS_MAX) return false;
        uint32_t offset = pixel_base + y0 * FGA_WIDTH * 2u;
        if (!read(read_ctx, offset, source_rows, row_count * FGA_WIDTH * 2u)) return false;

        uint8_t *output = out + (size_t)(output_y - first_output_row) * WEB_THUMB_WIDTH * 2u;
        for (uint32_t output_x = 0; output_x < WEB_THUMB_WIDTH; output_x++) {
            uint32_t x0 = (output_x * FGA_WIDTH) / WEB_THUMB_WIDTH;
            uint32_t x1 = ((output_x + 1u) * FGA_WIDTH + WEB_THUMB_WIDTH - 1u) /
                          WEB_THUMB_WIDTH;
            if (x1 > FGA_WIDTH) x1 = FGA_WIDTH;
            uint32_t red = 0, green = 0, blue = 0;
            uint32_t samples = row_count * (x1 - x0);
            for (uint32_t row = 0; row < row_count; row++) {
                for (uint32_t x = x0; x < x1; x++) {
                    uint16_t pixel = read_pixel(&source_rows[row][x * 2u], info->type);
                    red += (pixel >> 11) & 0x1fu;
                    green += (pixel >> 5) & 0x3fu;
                    blue += pixel & 0x1fu;
                }
            }
            uint16_t pixel = (uint16_t)(((red / samples) << 11) |
                                        ((green / samples) << 5) |
                                        (blue / samples));
            output[output_x * 2u] = (uint8_t)pixel;
            output[output_x * 2u + 1u] = (uint8_t)(pixel >> 8);
        }
    }
    return true;
}
