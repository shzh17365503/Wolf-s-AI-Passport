#include "media_catalog.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

typedef struct {
    FILE *file;
    uint32_t size;
} file_reader_t;

static bool catalog_fail(media_catalog_t *catalog, media_catalog_error_t error,
                         uint32_t index)
{
    catalog->healthy = false;
    catalog->error = error;
    catalog->error_index = index;
    return false;
}

static bool make_path(char *out, size_t out_size, const char *root,
                      const char *prefix, uint32_t index, const char *extension)
{
    int written = snprintf(out, out_size, "%s/%s%03lu.%s", root, prefix,
                           (unsigned long)index, extension);
    return written > 0 && (size_t)written < out_size;
}

static bool get_file_size(const char *path, uint32_t *size)
{
    struct stat st;
    if (stat(path, &st) != 0 || st.st_size < 0 || (uint64_t)st.st_size > UINT32_MAX)
        return false;
    if (size) *size = (uint32_t)st.st_size;
    return true;
}

static bool file_reader_read(void *ctx, uint32_t offset, void *out, size_t len)
{
    file_reader_t *reader = ctx;
    if ((uint64_t)offset + len > reader->size || fseek(reader->file, (long)offset, SEEK_SET) != 0)
        return false;
    return fread(out, 1, len, reader->file) == len;
}

static bool inspect_animation(const char *path, uint32_t size, media_info_t *info)
{
    FILE *file = fopen(path, "rb");
    if (!file) return false;
    file_reader_t file_reader = { .file = file, .size = size };
    fga_reader_t reader = { .read = file_reader_read, .ctx = &file_reader };
    fga_header_t header;
    bool ok = fga_validate(&reader, size, &header);
    if (fclose(file) != 0) ok = false;
    if (!ok) return false;
    info->type = MEDIA_ANIMATION;
    info->size = size;
    info->frame_count = header.frame_count;
    info->duration_ms = header.duration_ms;
    return true;
}

static bool inspect_item(const char *path, media_type_t type, media_info_t *info)
{
    uint32_t size;
    if (!get_file_size(path, &size)) return false;
    if (type == MEDIA_PHOTO) {
        if (size != MEDIA_PHOTO_BYTES) return false;
        *info = (media_info_t) {
            .type = MEDIA_PHOTO,
            .size = size,
            .frame_count = 1,
            .duration_ms = 0,
        };
        return true;
    }
    return inspect_animation(path, size, info);
}

bool media_catalog_name(const media_catalog_t *catalog, uint32_t index, media_type_t type,
                        char *out, size_t out_size)
{
    if (!catalog || !out || index >= MEDIA_MAX_ITEMS) return false;
    return make_path(out, out_size, catalog->root, "m", index,
                     type == MEDIA_ANIMATION ? "fga" : "rgb");
}

bool media_catalog_temp_name(const media_catalog_t *catalog, char *out, size_t out_size)
{
    if (!catalog || !out) return false;
    int written = snprintf(out, out_size, "%s/upload.tmp", catalog->root);
    return written > 0 && (size_t)written < out_size;
}

static bool any_index_file(const media_catalog_t *catalog, uint32_t index)
{
    char path[MEDIA_PATH_MAX];
    uint32_t ignored;
    if (media_catalog_name(catalog, index, MEDIA_PHOTO, path, sizeof(path)) &&
        get_file_size(path, &ignored)) return true;
    if (media_catalog_name(catalog, index, MEDIA_ANIMATION, path, sizeof(path)) &&
        get_file_size(path, &ignored)) return true;
    if (make_path(path, sizeof(path), catalog->root, "p", index, "rgb") &&
        get_file_size(path, &ignored)) return true;
    return false;
}

bool media_catalog_scan(media_catalog_t *catalog, const char *root)
{
    if (!catalog || !root || !root[0] || strlen(root) >= sizeof(catalog->root)) return false;
    memset(catalog, 0, sizeof(*catalog));
    memcpy(catalog->root, root, strlen(root) + 1);
    catalog->healthy = true;

    for (uint32_t index = 0; index < MEDIA_MAX_ITEMS; index++) {
        char old_path[MEDIA_PATH_MAX], rgb_path[MEDIA_PATH_MAX], fga_path[MEDIA_PATH_MAX];
        uint32_t ignored;
        if (!make_path(old_path, sizeof(old_path), root, "p", index, "rgb") ||
            !media_catalog_name(catalog, index, MEDIA_PHOTO, rgb_path, sizeof(rgb_path)) ||
            !media_catalog_name(catalog, index, MEDIA_ANIMATION, fga_path, sizeof(fga_path))) {
            return catalog_fail(catalog, MEDIA_CATALOG_PATH, index);
        }
        bool old_exists = get_file_size(old_path, &ignored);
        bool rgb_exists = get_file_size(rgb_path, &ignored);
        bool fga_exists = get_file_size(fga_path, &ignored);

        if (old_exists) {
            if (rgb_exists || fga_exists)
                return catalog_fail(catalog, MEDIA_CATALOG_DUPLICATE, index);
            if (!inspect_item(old_path, MEDIA_PHOTO, &catalog->items[index]))
                return catalog_fail(catalog, MEDIA_CATALOG_INVALID_FILE, index);
            if (rename(old_path, rgb_path) != 0)
                return catalog_fail(catalog, MEDIA_CATALOG_MIGRATION, index);
            catalog->layout_generation++;
            rgb_exists = true;
        }
        if (rgb_exists && fga_exists) {
            return catalog_fail(catalog, MEDIA_CATALOG_DUPLICATE, index);
        }
        if (!rgb_exists && !fga_exists) {
            for (uint32_t later = index + 1; later <= MEDIA_MAX_ITEMS; later++) {
                if (any_index_file(catalog, later)) {
                    return catalog_fail(catalog, MEDIA_CATALOG_GAP, later);
                }
            }
            catalog->count = index;
            return true;
        }

        media_type_t type = fga_exists ? MEDIA_ANIMATION : MEDIA_PHOTO;
        const char *path = fga_exists ? fga_path : rgb_path;
        if (!inspect_item(path, type, &catalog->items[index])) {
            return catalog_fail(catalog, MEDIA_CATALOG_INVALID_FILE, index);
        }
        catalog->count = index + 1;
    }

    if (any_index_file(catalog, MEDIA_MAX_ITEMS)) {
        return catalog_fail(catalog, MEDIA_CATALOG_GAP, MEDIA_MAX_ITEMS);
    }
    return true;
}

bool media_catalog_get(const media_catalog_t *catalog, uint32_t index, media_info_t *info)
{
    if (!catalog || !catalog->healthy || !info || index >= catalog->count) return false;
    *info = catalog->items[index];
    return true;
}

bool media_catalog_commit_temp(media_catalog_t *catalog, media_type_t type,
                               uint32_t expected_size, media_info_t *committed_info)
{
    if (!catalog || !catalog->healthy || catalog->count >= MEDIA_MAX_ITEMS ||
        (type != MEDIA_PHOTO && type != MEDIA_ANIMATION))
        return false;

    char temp[MEDIA_PATH_MAX], final[MEDIA_PATH_MAX];
    media_info_t inspected;
    if (!media_catalog_temp_name(catalog, temp, sizeof(temp)) ||
        !media_catalog_name(catalog, catalog->count, type, final, sizeof(final)) ||
        !inspect_item(temp, type, &inspected) ||
        inspected.size != expected_size ||
        get_file_size(final, NULL)) return false;
    if (rename(temp, final) != 0) return false;
    catalog->items[catalog->count++] = inspected;
    if (committed_info) *committed_info = inspected;
    return true;
}

bool media_catalog_abort_temp(media_catalog_t *catalog)
{
    char temp[MEDIA_PATH_MAX];
    if (!media_catalog_temp_name(catalog, temp, sizeof(temp))) return false;
    if (remove(temp) == 0 || errno == ENOENT) return true;
    return false;
}

bool media_catalog_delete(media_catalog_t *catalog, uint32_t index)
{
    if (!catalog || !catalog->healthy || index >= catalog->count) return false;
    char path[MEDIA_PATH_MAX];
    if (!media_catalog_name(catalog, index, catalog->items[index].type, path, sizeof(path)) ||
        remove(path) != 0) return false;

    catalog->layout_generation++;
    for (uint32_t source = index + 1; source < catalog->count; source++) {
        char from[MEDIA_PATH_MAX], to[MEDIA_PATH_MAX];
        media_type_t type = catalog->items[source].type;
        if (!media_catalog_name(catalog, source, type, from, sizeof(from)) ||
            !media_catalog_name(catalog, source - 1, type, to, sizeof(to)) ||
            rename(from, to) != 0) {
            return catalog_fail(catalog, MEDIA_CATALOG_IO, source);
        }
        catalog->items[source - 1] = catalog->items[source];
    }
    catalog->count--;
    memset(&catalog->items[catalog->count], 0, sizeof(catalog->items[0]));
    return true;
}

bool media_catalog_read_at(const media_catalog_t *catalog, uint32_t index,
                           uint32_t expected_generation, uint32_t offset,
                           void *out, size_t len)
{
    if (!catalog || !catalog->healthy || !out || index >= catalog->count ||
        expected_generation != catalog->layout_generation ||
        (uint64_t)offset + len > catalog->items[index].size) return false;
    char path[MEDIA_PATH_MAX];
    if (!media_catalog_name(catalog, index, catalog->items[index].type, path, sizeof(path)))
        return false;
    FILE *file = fopen(path, "rb");
    if (!file) return false;
    bool ok = fseek(file, (long)offset, SEEK_SET) == 0 && fread(out, 1, len, file) == len;
    if (fclose(file) != 0) ok = false;
    return ok;
}
