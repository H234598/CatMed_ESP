#pragma once
#include "mesh_sdk_stubs.h"
typedef enum { WIFI_SECOND_CHAN_NONE=0 } wifi_second_chan_t;
enum { WIFI_REASON_ASSOC_LEAVE=8, WIFI_REASON_NO_AP_FOUND=201, WIFI_REASON_AUTH_FAIL=202 };
inline esp_err_t esp_wifi_get_channel(uint8_t *primary,wifi_second_chan_t *secondary){
    *primary=6;*secondary=WIFI_SECOND_CHAN_NONE;return ESP_OK;
}
