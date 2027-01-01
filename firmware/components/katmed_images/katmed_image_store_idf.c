#include "katmed_image_store.h"
#include "katmed_images_internal.h"
#include "katmed_image_store_cleanup.h"
#include "katmed_security_layout.h"
#include "katmed_source_export.h"

#include "esp_err.h"
#include "esp_littlefs.h"
#include "esp_log.h"
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include <dirent.h>
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define STORE_PARTITION KATMED_USER_IMAGE_PARTITION_LABEL
#define STORE_MOUNT_POINT "/katmed"
#define STORE_DIRECTORY STORE_MOUNT_POINT "/user-images"
#define FACTORY_DIRECTORY STORE_MOUNT_POINT "/factory-images"
#define STORE_MAX_UPLOADS 2u
#define STORE_MAX_READERS KATMED_IMAGE_MAX_OPEN_FILES
#define STORE_FREE_RESERVE_BYTES (8u * 1024u)
#define CATALOG_CACHE_ID_FLAG UINT32_C(0x80000000)

typedef struct {
    FILE *stream;
    uint32_t token;
    uint32_t expected_bytes;
    uint32_t written_bytes;
    char temporary_path[56];
} UploadSlot;

typedef struct {
    FILE *stream;
    uint32_t token;
    uint32_t id;
    uint32_t size;
    uint32_t position;
} ReaderSlot;

static const char *tag = "katmed_image_store";
static SemaphoreHandle_t store_lock;
static UploadSlot uploads[STORE_MAX_UPLOADS];
static atomic_uint_least32_t local_generation = 1;
static ReaderSlot readers[STORE_MAX_READERS];
static uint32_t next_token = 1u;
static bool mounted;

static bool enter_store_with_wait(bool wait_for_mutex)
{
    if (!mounted || store_lock == NULL || !katmed_source_writer_enter()) return false;
    katmed_images_render_trace(KATMED_RENDER_INNER_STORE_WAIT,true,0);
    const BaseType_t acquired=xSemaphoreTake(store_lock, wait_for_mutex ? portMAX_DELAY : 0);
    katmed_images_render_trace(KATMED_RENDER_INNER_STORE_WAIT,false,
                               (uint8_t)(acquired==pdTRUE));
    if (acquired == pdTRUE) return true;
    katmed_source_writer_leave();
    return false;
}

static bool enter_store(void)
{
    return enter_store_with_wait(true);
}

static void leave_store(void)
{
    (void)xSemaphoreGive(store_lock);
    katmed_source_writer_leave();
}

bool katmed_image_store_quiescent(void)
{
    if (!mounted || store_lock == NULL || xSemaphoreTake(store_lock, 0) != pdTRUE)
        return false;
    bool idle = true;
    for (size_t i = 0; i < STORE_MAX_UPLOADS; ++i)
        if (uploads[i].stream != NULL) idle = false;
    (void)xSemaphoreGive(store_lock);
    return idle;
}

static bool catalog_image_path(uint32_t index, uint32_t profile,
                               char *path, size_t capacity)
{
    if (katmed_images_variant(index, profile) == NULL) return false;
    int n = snprintf(path, capacity, FACTORY_DIRECTORY "/cat-%02" PRIx32 "-%u.jpg",
                     index, (unsigned)profile);
    return n > 0 && (size_t)n < capacity;
}

static bool image_path(uint32_t id, char *path, size_t capacity)
{
    if (id == 0u) return false;
    if ((id & CATALOG_CACHE_ID_FLAG) != 0u) {
        const uint32_t encoded = id & ~CATALOG_CACHE_ID_FLAG;
        return catalog_image_path(encoded >> 1u, encoded & 1u, path, capacity);
    }
    int n = snprintf(path, capacity, STORE_DIRECTORY "/img-%08" PRIx32 ".jpg", id);
    return n > 0 && (size_t)n < capacity;
}

static bool temporary_path(uint32_t token, char *path, size_t capacity)
{
    int n = snprintf(path, capacity, STORE_DIRECTORY "/.upload-%08" PRIx32 ".tmp", token);
    return n > 0 && (size_t)n < capacity;
}

static bool parse_image_name(const char *name, uint32_t *id)
{
    if (name == NULL || id == NULL) return false;
    if (strlen(name) != 16u || memcmp(name, "img-", 4u) != 0 ||
        memcmp(name + 12u, ".jpg", 4u) != 0) return false;
    uint32_t value = 0;
    for (size_t i = 4u; i < 12u; ++i) {
        unsigned char c = (unsigned char)name[i];
        uint32_t digit;
        if (c >= '0' && c <= '9') digit = (uint32_t)(c - '0');
        else if (c >= 'a' && c <= 'f') digit = (uint32_t)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') digit = (uint32_t)(c - 'A' + 10);
        else return false;
        value = (value << 4u) | digit;
    }
    if (value == 0u || (value & CATALOG_CACHE_ID_FLAG) != 0u) return false;
    *id = value;
    return true;
}

static KatmedImageStatus file_info_locked(uint32_t id, KatmedUserImageInfo *out)
{
    char path[56];
    if (!image_path(id, path, sizeof(path))) return KATMED_IMAGE_BAD_ID;
    FILE *stream = fopen(path, "rb");
    if (stream == NULL) return errno == ENOENT ? KATMED_IMAGE_NOT_FOUND : KATMED_IMAGE_IO_ERROR;
    if (fseek(stream, 0, SEEK_END) != 0) {
        fclose(stream);
        return KATMED_IMAGE_IO_ERROR;
    }
    long length = ftell(stream);
    if (length < 0 || fseek(stream, 0, SEEK_SET) != 0) {
        fclose(stream);
        return KATMED_IMAGE_IO_ERROR;
    }
    if (length < 4 || (unsigned long)length > KATMED_IMAGE_UPLOAD_MAX_BYTES) {
        fclose(stream);
        return KATMED_IMAGE_BAD_RANGE;
    }

    uint16_t width = 0, height = 0;
    int first = fgetc(stream), second = fgetc(stream);
    bool found_frame = false;
    while (first == 0xff && second == 0xd8 && !found_frame) {
        int marker_prefix;
        do { marker_prefix = fgetc(stream); } while (marker_prefix == 0xff);
        if (marker_prefix == EOF || marker_prefix == 0x00 || marker_prefix == 0xd8 ||
            marker_prefix == 0xd9 || (marker_prefix >= 0xd0 && marker_prefix <= 0xd7)) break;
        int high = fgetc(stream), low = fgetc(stream);
        if (high == EOF || low == EOF) break;
        uint16_t segment_length = (uint16_t)(((unsigned)high << 8u) | (unsigned)low);
        if (segment_length < 2u) break;
        if (marker_prefix == 0xc0) {
            int precision = fgetc(stream);
            int hh = fgetc(stream), hl = fgetc(stream), wh = fgetc(stream), wl = fgetc(stream);
            int components = fgetc(stream);
            if (precision != 8 || hh == EOF || hl == EOF || wh == EOF || wl == EOF ||
                components == EOF || segment_length < 8u) break;
            height = (uint16_t)(((unsigned)hh << 8u) | (unsigned)hl);
            width = (uint16_t)(((unsigned)wh << 8u) | (unsigned)wl);
            found_frame = (components == 1 || components == 3) && width > 0u && height > 0u &&
                          width <= KATMED_IMAGE_UPLOAD_MAX_WIDTH &&
                          height <= KATMED_IMAGE_UPLOAD_MAX_HEIGHT;
            break;
        }
        if (marker_prefix == 0xc2 || marker_prefix == 0xda) break;
        if (fseek(stream, (long)segment_length - 2L, SEEK_CUR) != 0) {
            fclose(stream);
            return KATMED_IMAGE_IO_ERROR;
        }
    }
    const bool read_failed = ferror(stream) != 0;
    if (fclose(stream) != 0 || read_failed) return KATMED_IMAGE_IO_ERROR;
    if (!found_frame) return KATMED_IMAGE_BAD_CATALOG;
    *out = (KatmedUserImageInfo){.id=id, .bytes=(uint32_t)length,
                                 .width=width, .height=height};
    return KATMED_IMAGE_OK;
}

static UploadSlot *upload_slot_locked(KatmedImageUpload upload)
{
    for (size_t i = 0; i < STORE_MAX_UPLOADS; ++i)
        if (uploads[i].stream != NULL && uploads[i].token == upload.token) return &uploads[i];
    return NULL;
}

static ReaderSlot *reader_slot_locked(KatmedImageReader reader)
{
    for (size_t i = 0; i < STORE_MAX_READERS; ++i)
        if (readers[i].stream != NULL && readers[i].token == reader.token) return &readers[i];
    return NULL;
}

static uint32_t new_token_locked(void)
{
    if (++next_token == 0u) ++next_token;
    return next_token;
}

static uint32_t new_image_id_locked(void)
{
    for (unsigned attempt = 0; attempt < 32u; ++attempt) {
        uint32_t id = esp_random();
        char path[56];
        struct stat info;
        if (id != 0u && (id & CATALOG_CACHE_ID_FLAG) == 0u &&
            image_path(id, path, sizeof(path)) && stat(path, &info) != 0 && errno == ENOENT)
            return id;
    }
    return 0u;
}

KatmedImageStatus katmed_image_store_mount(void)
{
    if (mounted) return KATMED_IMAGE_OK;
    if (!katmed_source_writer_enter()) return KATMED_IMAGE_BUSY;
    if (store_lock == NULL) store_lock = xSemaphoreCreateMutex();
    if (store_lock == NULL) { katmed_source_writer_leave(); return KATMED_IMAGE_UNAVAILABLE; }

    esp_vfs_littlefs_conf_t config = {
        .base_path = STORE_MOUNT_POINT,
        .partition_label = STORE_PARTITION,
        .format_if_mount_failed = false,
        .read_only = false,
        .dont_mount = false,
        .grow_on_mount = false,
    };
    esp_err_t error = esp_vfs_littlefs_register(&config);
    if (error != ESP_OK) {
        ESP_LOGW(tag, "user image filesystem unavailable (%s); partition left unchanged",
                 esp_err_to_name(error));
        katmed_source_writer_leave();
        return KATMED_IMAGE_UNAVAILABLE;
    }

    struct stat info;
    if (stat(STORE_DIRECTORY, &info) != 0) {
        if (errno != ENOENT || mkdir(STORE_DIRECTORY, 0700) != 0) {
            (void)esp_vfs_littlefs_unregister(STORE_PARTITION);
            katmed_source_writer_leave();
            return KATMED_IMAGE_IO_ERROR;
        }
    } else if (!S_ISDIR(info.st_mode)) {
        (void)esp_vfs_littlefs_unregister(STORE_PARTITION);
        katmed_source_writer_leave();
        return KATMED_IMAGE_BAD_CATALOG;
    }
    if (!katmed_image_store_cleanup_orphan_uploads(STORE_DIRECTORY)) {
        (void)esp_vfs_littlefs_unregister(STORE_PARTITION);
        katmed_source_writer_leave();
        return KATMED_IMAGE_IO_ERROR;
    }
    /* Never trust a derived cache left by a power loss or previous boot. */
    (void)unlink(STORE_MOUNT_POINT "/.render-cache.bin");
    mounted = true;
    katmed_source_writer_leave();
    return KATMED_IMAGE_OK;
}

void katmed_image_store_unmount(void)
{
    if (!mounted || !enter_store()) return;
    for (size_t i = 0; i < STORE_MAX_UPLOADS; ++i) {
        if (uploads[i].stream != NULL) {
            fclose(uploads[i].stream);
            (void)unlink(uploads[i].temporary_path);
            memset(&uploads[i], 0, sizeof(uploads[i]));
        }
    }
    for (size_t i = 0; i < STORE_MAX_READERS; ++i) {
        if (readers[i].stream != NULL) fclose(readers[i].stream);
        memset(&readers[i], 0, sizeof(readers[i]));
    }
    mounted = false;
    leave_store();
    (void)esp_vfs_littlefs_unregister(STORE_PARTITION);
}

KatmedImageStatus katmed_image_store_upload_begin(uint32_t expected_bytes,
                                                   KatmedImageUpload *out)
{
    if (out == NULL || expected_bytes < 16u || expected_bytes > KATMED_IMAGE_UPLOAD_MAX_BYTES)
        return KATMED_IMAGE_BAD_RANGE;
    if (!enter_store()) return KATMED_IMAGE_UNAVAILABLE;
    UploadSlot *slot = NULL;
    for (size_t i = 0; i < STORE_MAX_UPLOADS; ++i)
        if (uploads[i].stream == NULL) { slot = &uploads[i]; break; }
    if (slot == NULL) { leave_store(); return KATMED_IMAGE_BUSY; }

    size_t total = 0, used = 0;
    if (esp_littlefs_info(STORE_PARTITION, &total, &used) != ESP_OK || used > total ||
        total - used < (size_t)expected_bytes + STORE_FREE_RESERVE_BYTES) {
        leave_store();
        return KATMED_IMAGE_NO_SPACE;
    }
    uint32_t token = new_token_locked();
    char path[sizeof(slot->temporary_path)];
    if (!temporary_path(token, path, sizeof(path))) {
        leave_store();
        return KATMED_IMAGE_BAD_ID;
    }
    FILE *stream = fopen(path, "wb");
    if (stream == NULL) {
        KatmedImageStatus result = errno == ENOSPC ? KATMED_IMAGE_NO_SPACE : KATMED_IMAGE_IO_ERROR;
        leave_store();
        return result;
    }
    *slot = (UploadSlot){.stream=stream, .token=token, .expected_bytes=expected_bytes};
    memcpy(slot->temporary_path, path, strlen(path) + 1u);
    *out = (KatmedImageUpload){.token=token};
    leave_store();
    return KATMED_IMAGE_OK;
}

KatmedImageStatus katmed_image_store_upload_write(KatmedImageUpload upload,
                                                    const uint8_t *bytes,
                                                    size_t length)
{
    if (bytes == NULL || length == 0u) return KATMED_IMAGE_BAD_RANGE;
    if (!enter_store()) return KATMED_IMAGE_UNAVAILABLE;
    UploadSlot *slot = upload_slot_locked(upload);
    if (slot == NULL || length > slot->expected_bytes - slot->written_bytes) {
        leave_store();
        return KATMED_IMAGE_BAD_STATE;
    }
    size_t written = fwrite(bytes, 1u, length, slot->stream);
    slot->written_bytes += (uint32_t)written;
    if (written != length) {
        leave_store();
        return errno == ENOSPC ? KATMED_IMAGE_NO_SPACE : KATMED_IMAGE_IO_ERROR;
    }
    leave_store();
    return KATMED_IMAGE_OK;
}

static bool jpeg_has_scan_end(FILE *stream)
{
    uint8_t bytes[256];
    bool marker = false;
    size_t count;
    while ((count = fread(bytes, 1u, sizeof(bytes), stream)) != 0u) {
        for (size_t i = 0u; i < count; ++i) {
            if (marker && bytes[i] == 0xd9u) return true;
            marker = bytes[i] == 0xffu;
        }
    }
    return false;
}

static KatmedImageStatus validate_uploaded_jpeg(FILE *stream, uint32_t expected_bytes,
                                               uint16_t *width, uint16_t *height)
{
    if (fseek(stream, 0, SEEK_END) != 0) return KATMED_IMAGE_IO_ERROR;
    long length = ftell(stream);
    if (length < 0 || fseek(stream, 0, SEEK_SET) != 0) return KATMED_IMAGE_IO_ERROR;
    if (length < 4 || (uint32_t)length != expected_bytes) return KATMED_IMAGE_BAD_RANGE;
    if (fgetc(stream) != 0xff || fgetc(stream) != 0xd8)
        return ferror(stream) ? KATMED_IMAGE_IO_ERROR : KATMED_IMAGE_BAD_CATALOG;

    bool found_frame = false;
    while (fgetc(stream) == 0xff) {
        int marker;
        do { marker = fgetc(stream); } while (marker == 0xff);
        if (marker == EOF || marker == 0x00 || marker == 0xc2 || marker == 0xd8 ||
            marker == 0xd9 || (marker >= 0xd0 && marker <= 0xd7)) break;
        int high = fgetc(stream), low = fgetc(stream);
        if (high == EOF || low == EOF) break;
        unsigned payload = ((unsigned)high << 8u) | (unsigned)low;
        if (payload < 2u) break;
        payload -= 2u;
        if (marker == 0xc0) {
            if (found_frame || payload < 6u || fgetc(stream) != 8) break;
            int hh = fgetc(stream), hl = fgetc(stream);
            int wh = fgetc(stream), wl = fgetc(stream), components = fgetc(stream);
            if (hh == EOF || hl == EOF || wh == EOF || wl == EOF ||
                (components != 1 && components != 3)) break;
            *height = (uint16_t)(((unsigned)hh << 8u) | (unsigned)hl);
            *width = (uint16_t)(((unsigned)wh << 8u) | (unsigned)wl);
            if (*width == 0u || *height == 0u || *width > KATMED_IMAGE_UPLOAD_MAX_WIDTH ||
                *height > KATMED_IMAGE_UPLOAD_MAX_HEIGHT) break;
            found_frame = true;
            payload -= 6u;
        }
        if (fseek(stream, (long)payload, SEEK_CUR) != 0) return KATMED_IMAGE_IO_ERROR;
        if (marker == 0xdau) {
            if (found_frame && payload >= 6u && jpeg_has_scan_end(stream) && !ferror(stream))
                return KATMED_IMAGE_OK;
            break;
        }
    }
    return ferror(stream) ? KATMED_IMAGE_IO_ERROR : KATMED_IMAGE_BAD_CATALOG;
}

KatmedImageStatus katmed_image_store_upload_commit(KatmedImageUpload upload,
                                                     KatmedUserImageInfo *out)
{
    if (out == NULL || !enter_store()) return KATMED_IMAGE_UNAVAILABLE;
    UploadSlot *slot = upload_slot_locked(upload);
    if (slot == NULL) { leave_store(); return KATMED_IMAGE_BAD_STATE; }
    if (slot->written_bytes != slot->expected_bytes) {
        leave_store();
        return KATMED_IMAGE_BAD_RANGE;
    }
    if (fflush(slot->stream) != 0 || fsync(fileno(slot->stream)) != 0) {
        leave_store();
        return errno == ENOSPC ? KATMED_IMAGE_NO_SPACE : KATMED_IMAGE_IO_ERROR;
    }
    if (fclose(slot->stream) != 0) {
        slot->stream = NULL;
        (void)unlink(slot->temporary_path);
        memset(slot, 0, sizeof(*slot));
        leave_store();
        return KATMED_IMAGE_IO_ERROR;
    }
    slot->stream = NULL;

    KatmedImageStatus result = KATMED_IMAGE_IO_ERROR;
    uint16_t width = 0, height = 0;
    /* Validate the temporary JPEG before it receives a public image name. */
    FILE *temporary = fopen(slot->temporary_path, "rb");
    if (temporary != NULL) {
        result = validate_uploaded_jpeg(temporary, slot->expected_bytes, &width, &height);
        if (fclose(temporary) != 0 && result == KATMED_IMAGE_OK)
            result = KATMED_IMAGE_IO_ERROR;
    }
    if (result != KATMED_IMAGE_OK) {
        (void)unlink(slot->temporary_path);
        memset(slot, 0, sizeof(*slot));
        leave_store();
        return result;
    }

    uint32_t id = new_image_id_locked();
    char final_path[56];
    if (id == 0u || !image_path(id, final_path, sizeof(final_path))) {
        (void)unlink(slot->temporary_path);
        memset(slot, 0, sizeof(*slot));
        leave_store();
        return KATMED_IMAGE_BUSY;
    }
    if (rename(slot->temporary_path, final_path) != 0) {
        KatmedImageStatus rename_result = errno == ENOSPC ? KATMED_IMAGE_NO_SPACE : KATMED_IMAGE_IO_ERROR;
        (void)unlink(slot->temporary_path);
        memset(slot, 0, sizeof(*slot));
        leave_store();
        return rename_result;
    }
    *out = (KatmedUserImageInfo){.id=id, .bytes=slot->written_bytes,
                                 .width=width, .height=height};
    memset(slot, 0, sizeof(*slot));
    atomic_fetch_add(&local_generation, 1u);
    leave_store();
    return KATMED_IMAGE_OK;
}

KatmedImageStatus katmed_image_store_upload_abort(KatmedImageUpload upload)
{
    if (!enter_store()) return KATMED_IMAGE_UNAVAILABLE;
    UploadSlot *slot = upload_slot_locked(upload);
    if (slot == NULL) { leave_store(); return KATMED_IMAGE_BAD_STATE; }
    bool failed = fclose(slot->stream) != 0;
    if (unlink(slot->temporary_path) != 0 && errno != ENOENT) failed = true;
    memset(slot, 0, sizeof(*slot));
    leave_store();
    return failed ? KATMED_IMAGE_IO_ERROR : KATMED_IMAGE_OK;
}

KatmedImageStatus katmed_image_store_import_catalog(uint32_t index,
                                                      uint32_t profile,
                                                      KatmedUserImageInfo *out)
{
    if (out == NULL || katmed_images_variant(index, profile) == NULL)
        return KATMED_IMAGE_BAD_ID;
    /* Standard files already live in the same filesystem. Import is a stable
     * read-only reference, never a second cache copy or a namespace write. */
    KatmedImageStatus status = katmed_images_validate_variant(index, profile);
    if (status != KATMED_IMAGE_OK) return status;
    return katmed_image_store_get(CATALOG_CACHE_ID_FLAG | (index << 1u) | profile, out);
}

KatmedImageStatus katmed_image_store_get(uint32_t id, KatmedUserImageInfo *out)
{
    if (id == 0u || out == NULL) return KATMED_IMAGE_BAD_ID;
    if (!enter_store()) return KATMED_IMAGE_UNAVAILABLE;
    KatmedImageStatus result = file_info_locked(id, out);
    leave_store();
    return result;
}

KatmedImageStatus katmed_image_store_get_for_display(uint32_t id, KatmedUserImageInfo *out)
{
    return katmed_image_store_get(id, out);
}

static KatmedImageStatus collect_local_ids_locked(uint32_t after, uint32_t *ids,
                                                   size_t capacity, size_t *found,
                                                   uint32_t *total)
{
    DIR *directory = opendir(STORE_DIRECTORY);
    if (!directory) return KATMED_IMAGE_IO_ERROR;
    size_t count = 0;
    uint32_t image_count = 0;
    struct dirent *entry;
    errno = 0;
    while ((entry = readdir(directory)) != NULL) {
        uint32_t id;
        if (!parse_image_name(entry->d_name, &id)) continue;
        if (total && image_count < UINT32_MAX) ++image_count;
        if (!capacity || id <= after) continue;

        size_t position = 0;
        while (position < count && ids[position] < id) ++position;
        if (position == capacity || (position < count && ids[position] == id))
            continue;
        if (count < capacity) ++count;
        if (position + 1 < count)
            memmove(&ids[position + 1], &ids[position],
                    (count - position - 1) * sizeof(*ids));
        ids[position] = id;
    }
    const bool complete = errno == 0;
    if (closedir(directory) != 0 || !complete) return KATMED_IMAGE_IO_ERROR;
    if (found) *found = count;
    if (total) *total = image_count;
    return KATMED_IMAGE_OK;
}

static KatmedImageStatus local_id_at_locked(uint32_t index, uint32_t *id)
{
    uint32_t ids[KATMED_IMAGE_STORE_PAGE_MAX];
    uint32_t after = 0;
    for (;;) {
        const size_t wanted = index < KATMED_IMAGE_STORE_PAGE_MAX
            ? (size_t)index + 1 : KATMED_IMAGE_STORE_PAGE_MAX;
        size_t found = 0;
        KatmedImageStatus status = collect_local_ids_locked(after, ids, wanted, &found, NULL);
        if (status != KATMED_IMAGE_OK) return status;
        if (found < wanted) return KATMED_IMAGE_NOT_FOUND;
        if (index < found) {
            *id = ids[index];
            return KATMED_IMAGE_OK;
        }
        index -= (uint32_t)found;
        after = ids[found - 1];
    }
}

KatmedImageStatus katmed_image_store_list(uint32_t index, KatmedUserImageInfo *out)
{
    if (!out || !enter_store()) return KATMED_IMAGE_UNAVAILABLE;
    uint32_t id = 0;
    KatmedImageStatus status = local_id_at_locked(index, &id);
    if (status == KATMED_IMAGE_OK) status = file_info_locked(id, out);
    leave_store();
    return status;
}

KatmedImageStatus katmed_image_store_remove(uint32_t id)
{
    if (id == 0u || (id & CATALOG_CACHE_ID_FLAG) != 0u) return KATMED_IMAGE_BAD_ID;
    if (!enter_store()) return KATMED_IMAGE_UNAVAILABLE;
    for (size_t i = 0; i < STORE_MAX_READERS; ++i) {
        if (readers[i].stream != NULL && readers[i].id == id) {
            leave_store();
            return KATMED_IMAGE_BUSY;
        }
    }
    char path[56];
    if (!image_path(id, path, sizeof(path))) { leave_store(); return KATMED_IMAGE_BAD_ID; }
    KatmedImageStatus result = KATMED_IMAGE_OK;
    if (unlink(path) != 0)
        result = errno == ENOENT ? KATMED_IMAGE_NOT_FOUND : KATMED_IMAGE_IO_ERROR;
    else
        atomic_fetch_add(&local_generation, 1u);
    leave_store();
    return result;
}

uint32_t katmed_image_store_local_generation(void)
{
    return atomic_load(&local_generation);
}

KatmedImageStatus katmed_image_store_local_pick(uint32_t current, bool random,
                                                KatmedLocalImageInventory *out)
{
    /* Main already retries this selection without delaying alarm or touch processing. */
    if (!out || !enter_store_with_wait(false)) return KATMED_IMAGE_UNAVAILABLE;
    DIR *directory = opendir(STORE_DIRECTORY);
    if (!directory) {
        leave_store();
        return KATMED_IMAGE_IO_ERROR;
    }
    KatmedLocalImageInventory inventory = {0};
    uint32_t eligible = 0;
    struct dirent *entry;
    errno = 0;
    while ((entry = readdir(directory)) != NULL) {
        uint32_t id;
        if (!parse_image_name(entry->d_name, &id)) continue;
        ++inventory.count;
        if (!inventory.first || id < inventory.first) inventory.first = id;
        if (id == current) {
            inventory.contains_current = true;
        } else if (random) {
            /* Use an independent draw for each step of the one-pass sample. */
            ++eligible;
            const uint32_t reject_below = (0u - eligible) % eligible;
            uint32_t word;
            do {
                word = esp_random();
            } while (word < reject_below);
            if (word % eligible == 0) inventory.selected = id;
        } else if (id > current && (inventory.selected == 0 || id < inventory.selected)) {
            inventory.selected = id;
        }
    }
    const bool complete = errno == 0;
    const bool closed = closedir(directory) == 0;
    leave_store();
    if (!complete || !closed) return KATMED_IMAGE_IO_ERROR;
    *out = inventory;
    return KATMED_IMAGE_OK;
}

static KatmedImageStatus storage_totals_locked(KatmedImageStoreStats *out)
{
    size_t total = 0, used = 0;
    if (esp_littlefs_info(STORE_PARTITION, &total, &used) != ESP_OK || used > total ||
        total > UINT32_MAX || used > UINT32_MAX)
        return KATMED_IMAGE_IO_ERROR;
    *out = (KatmedImageStoreStats){.total_bytes=(uint32_t)total,
                                  .used_bytes=(uint32_t)used,
                                  .free_bytes=(uint32_t)(total-used),
                                  .generation=atomic_load(&local_generation)};
    return KATMED_IMAGE_OK;
}

KatmedImageStatus katmed_image_store_stats(KatmedImageStoreStats *out)
{
    if (!out || !enter_store()) return KATMED_IMAGE_UNAVAILABLE;
    KatmedImageStatus status = storage_totals_locked(out);
    if (status == KATMED_IMAGE_OK)
        status = collect_local_ids_locked(0, NULL, 0, NULL, &out->image_count);
    leave_store();
    return status;
}

uint32_t katmed_image_store_free_bytes(void)
{
    if (!enter_store()) return 0u;
    KatmedImageStoreStats stats;
    KatmedImageStatus status = storage_totals_locked(&stats);
    leave_store();
    return status == KATMED_IMAGE_OK ? stats.free_bytes : 0u;
}

KatmedImageStatus katmed_image_store_page(uint32_t offset, KatmedUserImageInfo *items,
                                         size_t capacity, size_t *count,
                                         KatmedImageStoreStats *stats)
{
    if (!items || !count || !stats || !capacity || capacity > KATMED_IMAGE_STORE_PAGE_MAX)
        return KATMED_IMAGE_BAD_RANGE;
    if (!enter_store()) return KATMED_IMAGE_UNAVAILABLE;

    *count = 0;
    uint32_t after = 0;
    uint32_t ids[KATMED_IMAGE_STORE_PAGE_MAX];
    size_t found = 0;
    KatmedImageStatus status = storage_totals_locked(stats);
    if (status != KATMED_IMAGE_OK) goto done;

    if (offset) {
        /* Clamp end-of-list offsets before walking the prefix. */
        status = collect_local_ids_locked(0, NULL, 0, NULL, &stats->image_count);
        if (status != KATMED_IMAGE_OK || offset >= stats->image_count) goto done;
        status = local_id_at_locked(offset - 1, &after);
        if (status != KATMED_IMAGE_OK) goto done;
    }
    status = collect_local_ids_locked(after, ids, capacity, &found, &stats->image_count);
    if (status != KATMED_IMAGE_OK) goto done;
    for (size_t i = 0; i < found; ++i) {
        status = file_info_locked(ids[i], &items[i]);
        if (status != KATMED_IMAGE_OK) goto done;
    }
    *count = found;
done:
    leave_store();
    return status;
}

KatmedImageStatus katmed_image_store_clear_user_data(void)
{
    if (!enter_store()) return KATMED_IMAGE_UNAVAILABLE;
    katmed_images_assets_changed();
    if (unlink(STORE_MOUNT_POINT "/.render-cache.bin")!=0 && errno!=ENOENT) {
        leave_store();
        return KATMED_IMAGE_IO_ERROR;
    }
    for (size_t i=0;i<STORE_MAX_UPLOADS;++i) {
        if (uploads[i].stream) fclose(uploads[i].stream);
        uploads[i]=(UploadSlot){0};
    }
    for (size_t i=0;i<STORE_MAX_READERS;++i) {
        if (readers[i].stream) fclose(readers[i].stream);
        readers[i]=(ReaderSlot){0};
    }
    DIR *directory=opendir(STORE_DIRECTORY);
    if (!directory) { leave_store(); return KATMED_IMAGE_IO_ERROR; }
    KatmedImageStatus result=KATMED_IMAGE_OK;
    for (;;) {
        errno=0;
        struct dirent *entry=readdir(directory);
        if (!entry) {
            if (errno!=0) result=KATMED_IMAGE_IO_ERROR;
            break;
        }
        if (strcmp(entry->d_name,".")==0 || strcmp(entry->d_name,"..")==0) continue;
        uint32_t id=0;
        if (!parse_image_name(entry->d_name,&id) &&
            !katmed_image_store_temporary_name(entry->d_name)) {
            result=KATMED_IMAGE_IO_ERROR; break;
        }
        char path[56];
        int length=snprintf(path,sizeof(path),STORE_DIRECTORY "/%s",entry->d_name);
        if (length<=0 || (size_t)length>=sizeof(path) || unlink(path)!=0) {
            result=KATMED_IMAGE_IO_ERROR; break;
        }
        if (id) atomic_fetch_add(&local_generation, 1u);
    }
    if (closedir(directory)!=0) result=KATMED_IMAGE_IO_ERROR;
    leave_store();
    return result;
}

KatmedImageStatus katmed_image_store_open_read(uint32_t id,
                                                KatmedImageReader *out,
                                                KatmedUserImageInfo *info)
{
    if (id == 0u || out == NULL || info == NULL) return KATMED_IMAGE_BAD_ID;
    if (!enter_store()) return KATMED_IMAGE_UNAVAILABLE;
    ReaderSlot *slot = NULL;
    for (size_t i = 0; i < STORE_MAX_READERS; ++i)
        if (readers[i].stream == NULL) { slot = &readers[i]; break; }
    if (slot == NULL) { leave_store(); return KATMED_IMAGE_BUSY; }
    KatmedImageStatus result = file_info_locked(id, info);
    char path[56];
    if (result == KATMED_IMAGE_OK && image_path(id, path, sizeof(path))) {
        FILE *stream = fopen(path, "rb");
        if (stream == NULL) result = KATMED_IMAGE_IO_ERROR;
        else {
            *slot = (ReaderSlot){.stream=stream, .token=new_token_locked(), .id=id,
                                 .size=info->bytes};
            *out = (KatmedImageReader){.token=slot->token};
        }
    }
    leave_store();
    return result;
}

KatmedImageStatus katmed_image_store_read(KatmedImageReader reader,
                                          uint8_t *buffer, size_t wanted,
                                          size_t *actual)
{
    if (actual != NULL) *actual = 0u;
    if (actual == NULL || (wanted != 0u && buffer == NULL))
        return KATMED_IMAGE_BAD_RANGE;
    if (!enter_store()) return KATMED_IMAGE_UNAVAILABLE;
    ReaderSlot *slot = reader_slot_locked(reader);
    if (slot == NULL) { leave_store(); return KATMED_IMAGE_BAD_STATE; }
    size_t available = slot->size - slot->position;
    size_t take = wanted < available ? wanted : available;
    size_t read_count = fread(buffer, 1u, take, slot->stream);
    slot->position += (uint32_t)read_count;
    *actual = read_count;
    KatmedImageStatus result = read_count == take ? KATMED_IMAGE_OK : KATMED_IMAGE_IO_ERROR;
    leave_store();
    return result;
}

KatmedImageStatus katmed_image_store_seek(KatmedImageReader reader,
                                          uint32_t offset,
                                          KatmedImageStoreWhence whence)
{
    if (!enter_store()) return KATMED_IMAGE_UNAVAILABLE;
    ReaderSlot *slot = reader_slot_locked(reader);
    if (slot == NULL) { leave_store(); return KATMED_IMAGE_BAD_STATE; }
    uint64_t target = UINT64_MAX;
    if (whence == KATMED_IMAGE_STORE_SEEK_SET) target = offset;
    else if (whence == KATMED_IMAGE_STORE_SEEK_CUR) target = (uint64_t)slot->position + offset;
    else if (whence == KATMED_IMAGE_STORE_SEEK_END) target = (uint64_t)slot->size + offset;
    if (target > slot->size) {
        leave_store();
        return KATMED_IMAGE_BAD_RANGE;
    }
    if (fseek(slot->stream, (long)target, SEEK_SET) != 0) {
        leave_store();
        return KATMED_IMAGE_IO_ERROR;
    }
    slot->position = (uint32_t)target;
    leave_store();
    return KATMED_IMAGE_OK;
}

KatmedImageStatus katmed_image_store_close_read(KatmedImageReader reader)
{
    if (!enter_store()) return KATMED_IMAGE_UNAVAILABLE;
    ReaderSlot *slot = reader_slot_locked(reader);
    if (slot == NULL) { leave_store(); return KATMED_IMAGE_BAD_STATE; }
    bool failed = fclose(slot->stream) != 0;
    memset(slot, 0, sizeof(*slot));
    leave_store();
    return failed ? KATMED_IMAGE_IO_ERROR : KATMED_IMAGE_OK;
}
