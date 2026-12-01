/* Compile against the pinned real public headers, never fixture declarations. */
#include "lvgl.h"

#define API_TYPE(name, type) _Static_assert(_Generic(&(name), type: 1, default: 0), #name)
API_TYPE(lv_display_add_event_cb, lv_event_dsc_t *(*)(lv_display_t *, lv_event_cb_t, lv_event_code_t, void *));
API_TYPE(lv_display_send_event, lv_result_t (*)(lv_display_t *, lv_event_code_t, void *));
API_TYPE(lv_display_get_screen_active, lv_obj_t *(*)(lv_display_t *));
API_TYPE(lv_obj_invalidate_area, lv_result_t (*)(const lv_obj_t *, const lv_area_t *));
API_TYPE(lv_event_get_code, lv_event_code_t (*)(lv_event_t *));
API_TYPE(lv_event_get_param, void *(*)(lv_event_t *));
API_TYPE(lv_event_get_user_data, void *(*)(lv_event_t *));
_Static_assert(sizeof(((lv_area_t *)0)->x1) == sizeof(int32_t), "area coordinates");
_Static_assert(LV_EVENT_REFR_START != LV_EVENT_REFR_REQUEST, "refresh events differ");

void katmed_spi_retry_public_api(lv_display_t *display, lv_event_t *event,
                                 const lv_area_t *area, lv_event_cb_t callback)
{
    lv_event_dsc_t *registration = lv_display_add_event_cb(display, callback, LV_EVENT_REFR_START, NULL);
    lv_result_t result = lv_obj_invalidate_area(lv_display_get_screen_active(display), area);
    if (registration != NULL && result == LV_RESULT_OK && lv_event_get_code(event) == LV_EVENT_REFR_START)
        (void)lv_display_send_event(display, LV_EVENT_REFR_REQUEST, lv_event_get_param(event));
    (void)lv_event_get_user_data(event);
}
