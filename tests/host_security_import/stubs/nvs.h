#pragma once
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#define ESP_ERR_NVS_NOT_FOUND 0x1102
#define NVS_READONLY 0
#define NVS_READWRITE 1
#define NVS_TYPE_ANY 0xff
typedef int nvs_handle_t;
typedef int nvs_type_t;
typedef void *nvs_iterator_t;
typedef struct {
    size_t used_entries;
    size_t free_entries;
    size_t available_entries;
    size_t total_entries;
} nvs_stats_t;
esp_err_t nvs_open(const char *, int, nvs_handle_t *);
esp_err_t nvs_find_key(nvs_handle_t, const char *, nvs_type_t *);
esp_err_t nvs_get_blob(nvs_handle_t, const char *, void *, size_t *);
esp_err_t nvs_get_u8(nvs_handle_t, const char *, uint8_t *);
esp_err_t nvs_set_blob(nvs_handle_t, const char *, const void *, size_t);
esp_err_t nvs_set_u8(nvs_handle_t, const char *, uint8_t);
esp_err_t nvs_erase_key(nvs_handle_t, const char *);
esp_err_t nvs_commit(nvs_handle_t);
void nvs_close(nvs_handle_t);
esp_err_t nvs_entry_find(const char *, const char *, int, nvs_iterator_t *);
void nvs_release_iterator(nvs_iterator_t);
