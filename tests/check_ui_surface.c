#include "katmed_ui.h"
#include "katmed_i18n.h"
#include "katmed_font.h"
#include "clock_view.h"
#include "katmed_images.h"
#include "katmed_core.h"
#include "katmed_reset_journal.h"
#include "c3_pins.h"
#include "lvgl.h"
#include "src/misc/lv_text_ap.h"
#include "src/misc/lv_text_private.h"
#include "src/widgets/buttonmatrix/lv_buttonmatrix_private.h"

#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

_Static_assert(KATMED_C3_LCD_WIDTH == 240 && KATMED_C3_LCD_HEIGHT == 240,
               "C3 display profile must match the GUITION panel");
_Static_assert(KATMED_C3_LCD_SCK == 6 && KATMED_C3_LCD_MOSI == 7 &&
               KATMED_C3_LCD_DC == 2 && KATMED_C3_LCD_CS == 10 &&
               KATMED_C3_LCD_BACKLIGHT == 3,
               "C3 LCD pins must match the GUITION evidence");
_Static_assert(KATMED_C3_TOUCH_SDA == 4 && KATMED_C3_TOUCH_SCL == 5 &&
               KATMED_C3_TOUCH_RESET == 1 && KATMED_C3_TOUCH_INTERRUPT == 0 &&
               KATMED_C3_TOUCH_I2C_ADDRESS_7BIT == 0x15,
               "C3 touch pins must match the GUITION evidence");

#ifdef KATMED_SURFACE_ALLOC_ACCOUNTING
/* Host-only request accounting. TLSF block capacity can gain alignment slack
 * without retaining another allocation or another requested byte. */
static struct { void *pointer; size_t bytes; } surface_allocations[4096];
static unsigned surface_allocation_failures;
static unsigned surface_malloc_calls;
static bool surface_fail_next_malloc;
void *__real_lv_malloc_core(size_t bytes);
void *__real_lv_realloc_core(void *pointer, size_t bytes);
void __real_lv_free_core(void *pointer);
static void surface_remember(void *pointer, size_t bytes)
{
    if (!pointer) return;
    for (unsigned i = 0; i < 4096; ++i) {
        if (!surface_allocations[i].pointer) {
            surface_allocations[i].pointer = pointer;
            surface_allocations[i].bytes = bytes;
            return;
        }
    }
    abort();
}
static void surface_forget(void *pointer)
{
    if (!pointer) return;
    for (unsigned i = 0; i < 4096; ++i) {
        if (surface_allocations[i].pointer == pointer) {
            surface_allocations[i].pointer = NULL;
            surface_allocations[i].bytes = 0;
            return;
        }
    }
    abort();
}
void *__wrap_lv_malloc_core(size_t bytes)
{
    ++surface_malloc_calls;
    if (surface_fail_next_malloc) {
        surface_fail_next_malloc = false;
        return NULL;
    }
    void *pointer = __real_lv_malloc_core(bytes);
    if (bytes && !pointer) ++surface_allocation_failures;
    surface_remember(pointer, bytes);
    return pointer;
}
void *__wrap_lv_realloc_core(void *pointer, size_t bytes)
{
    void *replacement = __real_lv_realloc_core(pointer, bytes);
    if (bytes && !replacement) ++surface_allocation_failures;
    if (replacement) {
        surface_forget(pointer);
        surface_remember(replacement, bytes);
    }
    return replacement;
}
void __wrap_lv_free_core(void *pointer)
{
    surface_forget(pointer);
    __real_lv_free_core(pointer);
}
static void surface_live_requests(size_t *count, size_t *bytes)
{
    *count = *bytes = 0;
    for (unsigned i = 0; i < 4096; ++i) {
        if (surface_allocations[i].pointer) {
            ++*count;
            *bytes += surface_allocations[i].bytes;
        }
    }
}
#endif

typedef struct {
    int width, height;
    uint16_t *frame;
    int submit_calls, store_calls, network_calls;
    unsigned flush_calls;
    UiSubmitResult result;
    UiRequest last_request;
    uint8_t display_percent, preview_percent;
    unsigned preview_calls;
    KatmedNightCopyStatus night_copy;
    UiNetworkStatus network;
    unsigned network_reads;
    bool manual_clock_required;
    bool reset_prepared, reset_warning;
    bool reset_marker;
    KatmedResetConfirmation reset_confirmation;
    uint64_t reset_now_ms;
    uint8_t reset_random_sequence;
    unsigned reset_arms, reset_cancel_attempts, reset_cancels, reset_confirms;
    bool reset_cancel_blocked, reset_confirm_blocked;
    unsigned reset_confirm_attempts;
} Host;

static bool reset_arm(void *context, bool from_web)
{
    Host *host = context;
    (void)from_web;
    if (host->reset_prepared || host->reset_warning) return false;
    host->reset_prepared = true;
    host->reset_marker = true; /* Durable one-boot marker in this test model. */
    ++host->reset_arms;
    return true;
}

static bool reset_cancel(void *context)
{
    Host *host = context;
    ++host->reset_cancel_attempts;
    if (host->reset_cancel_blocked) return false;
    host->reset_prepared = host->reset_warning = false;
    host->reset_marker = false;
    memset(&host->reset_confirmation, 0, sizeof(host->reset_confirmation));
    ++host->reset_cancels;
    return true;
}

static bool reset_random_bytes(void *context, uint8_t *out, size_t length)
{
    Host *host = context;
    for (size_t i = 0; i < length; ++i) out[i] = ++host->reset_random_sequence;
    return true;
}

static void reset_simulate_hardware_boot(Host *host, bool reset_reason_may_be_physical)
{
    const bool preparation_consumed = host->reset_marker;
    host->reset_marker = false;
    host->reset_prepared = false;
    memset(&host->reset_confirmation, 0, sizeof(host->reset_confirmation));
    host->reset_warning = katmed_reset_warning_after_boot(
        preparation_consumed, reset_reason_may_be_physical);
}

static bool reset_prepare_warning(void *context, char *out, size_t capacity, size_t *length)
{
    Host *host = context;
    return host->reset_warning && katmed_reset_confirmation_prepare(
        &host->reset_confirmation, reset_random_bytes, host, host->reset_now_ms,
        90000u, out, capacity, length);
}

static int reset_confirm(void *context, const char *token, size_t length)
{
    Host *host = context;
    ++host->reset_confirm_attempts;
    if (host->reset_confirm_blocked) return 2;
    if (!host->reset_warning || !katmed_reset_confirmation_consume(
            &host->reset_confirmation, token, length, host->reset_now_ms)) return 1;
    host->reset_warning = false;
    ++host->reset_confirms;
    return 0;
}

static uint16_t test_image[320 * 320];
static lv_image_dsc_t image_dsc;

static unsigned image_orientations_seen;
static unsigned local_image_attempts;
static uint32_t last_presented_image;
static KatmedImageStatus local_image_failure;
static KatmedImageStatus standard_image_failure;
static unsigned standard_image_attempts;
KatmedImageStatus katmed_images_present(lv_obj_t *image, lv_obj_t *fallback,
                                        uint32_t image_id, Orientation orientation)
{
    if (image_id & KATMED_DISPLAY_LOCAL_IMAGE) {
        ++local_image_attempts;
        if (local_image_failure != KATMED_IMAGE_OK) return local_image_failure;
    } else {
        ++standard_image_attempts;
        if (standard_image_failure != KATMED_IMAGE_OK) return standard_image_failure;
    }
    last_presented_image = image_id;
    assert(orientation >= ORIENTATION_0 && orientation <= ORIENTATION_270);
    image_orientations_seen|=1u<<orientation;
    int width = lv_display_get_horizontal_resolution(lv_display_get_default());
    int height = lv_display_get_vertical_resolution(lv_display_get_default());
    int source_width = orientation == ORIENTATION_90 || orientation == ORIENTATION_270 ?
                       height : width;
    int source_height = orientation == ORIENTATION_90 || orientation == ORIENTATION_270 ?
                        width : height;
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            int sx = x, sy = y;
            if (orientation == ORIENTATION_90) {
                sx = y;
                sy = source_height - 1 - x;
            } else if (orientation == ORIENTATION_180) {
                sx = source_width - 1 - x;
                sy = source_height - 1 - y;
            } else if (orientation == ORIENTATION_270) {
                sx = source_width - 1 - y;
                sy = x;
            }
            unsigned r = (unsigned)(sx * 15 / source_width);
            unsigned g = (unsigned)(sy * 45 / source_height) + 12;
            unsigned b = ((sx / 24 + sy / 24) & 1) ? 22 : 14;
            test_image[y * width + x] = (uint16_t)((r << 11) | (g << 5) | b);
        }
    }
    image_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    image_dsc.header.cf = LV_COLOR_FORMAT_RGB565;
    image_dsc.header.w = (uint16_t)width;
    image_dsc.header.h = (uint16_t)height;
    image_dsc.header.stride = (uint16_t)(width * 2);
    image_dsc.data_size = (uint32_t)(width * height * 2);
    image_dsc.data = (const uint8_t *)test_image;
    lv_image_set_src(image, &image_dsc);
    lv_obj_set_hidden(image, false);
    lv_obj_set_hidden(fallback, true);
    return KATMED_IMAGE_OK;
}

static UiSubmitResult submit(void *context, const UiRequest *request)
{
    Host *host = context;
    assert(request);
    host->last_request = *request;
    host->submit_calls++;
    if(request->kind==UI_REQUEST_SET_BRIGHTNESS && host->result==UI_SUBMIT_COMMITTED)
        host->display_percent=(uint8_t)request->value.display_value;
    if (request->kind == UI_REQUEST_CONFIRM) host->store_calls++;
    else host->network_calls++;
    return host->result;
}

static void read_display(void *context,KatmedDisplaySettings *out)
{
    Host *host=context;*out=katmed_display_defaults();
    if(host->display_percent)out->brightness=host->display_percent;
}
static bool preview_brightness(void *context,uint8_t percent)
{
    Host *host=context;assert(percent<=100);host->preview_percent=percent;
    ++host->preview_calls;return true;
}

static void read_night_copy(void *context, KatmedNightCopyStatus *out)
{
    *out = ((Host *)context)->night_copy;
}

static bool connected(void *context)
{
    (void)context;
    return false;
}

static void network_status(void *context, UiNetworkStatus *status)
{
    Host *host=context;
    ++host->network_reads;
    *status = host->network;
}
static bool manual_clock_required(void *context)
{
    return ((Host *)context)->manual_clock_required;
}

static void flush(lv_display_t *display, const lv_area_t *area, uint8_t *pixels)
{
    Host *host = lv_display_get_user_data(display);
    ++host->flush_calls;
    int length = area->x2 - area->x1 + 1;
    for (int y = area->y1; y <= area->y2; ++y) {
        memcpy(host->frame + y * host->width + area->x1,
               pixels + (y - area->y1) * length * 2, (size_t)length * 2);
    }
    lv_display_flush_ready(display);
}

static void count_flush(lv_display_t *display, const lv_area_t *area, uint8_t *pixels)
{
    (void)area;
    (void)pixels;
    Host *host = lv_display_get_user_data(display);
    ++host->flush_calls;
    lv_display_flush_ready(display);
}

static void count_display_event(lv_event_t *event)
{
    unsigned *count = lv_event_get_user_data(event);
    ++*count;
}

static unsigned status_row_creations, status_row_deletions;
static void status_row_event(lv_event_t *event)
{
    if (lv_event_get_code(event) == LV_EVENT_CHILD_CREATED) ++status_row_creations;
    if (lv_event_get_code(event) == LV_EVENT_DELETE) ++status_row_deletions;
}

static void draw(void)
{
    for (int i = 0; i < 8; ++i) {
        lv_tick_inc(40);
        lv_timer_handler();
    }
}

static void snapshot(const Host *host, const char *dir, const char *name)
{
    char path[512];
    snprintf(path, sizeof(path), "%s/%s.ppm", dir, name);
    FILE *file = fopen(path, "wb");
    assert(file);
    fprintf(file, "P6\n%d %d\n255\n", host->width, host->height);
    for (int i = 0; i < host->width * host->height; ++i) {
        uint16_t p = host->frame[i];
        unsigned char rgb[3] = {
            (unsigned char)(((p >> 11) & 31) * 255 / 31),
            (unsigned char)(((p >> 5) & 63) * 255 / 63),
            (unsigned char)((p & 31) * 255 / 31)};
        assert(fwrite(rgb, 1, 3, file) == 3);
    }
    assert(fclose(file) == 0);
}

static void swipe(int x0, int x1, uint64_t t)
{
    ui_touch_sample(false, 0, 0, true, t);
    ui_touch_sample(true, (int16_t)x0, 100, true, t + 10);
    ui_touch_sample(true, (int16_t)x1, 100, true, t + 100);
    ui_touch_sample(false, 0, 0, true, t + 130);
}

static void settings_parent(void)
{
    static uint64_t tick=UINT64_C(40000000);tick+=1000;
    swipe(35,185,tick);
}

static lv_obj_t *find_label(lv_obj_t *node, const char *text)
{
    if (lv_obj_check_type(node, &lv_label_class) &&
        strcmp(lv_label_get_text(node), text) == 0) return node;
    for (uint32_t i = 0; i < lv_obj_get_child_count(node); ++i) {
        lv_obj_t *found = find_label(lv_obj_get_child(node, i), text);
        if (found) return found;
    }
    return NULL;
}

static lv_obj_t *find_label_prefix(lv_obj_t *node, const char *text)
{
    if (lv_obj_check_type(node, &lv_label_class) &&
        strncmp(lv_label_get_text(node), text, strlen(text)) == 0) return node;
    for (uint32_t i = 0; i < lv_obj_get_child_count(node); ++i) {
        lv_obj_t *found = find_label_prefix(lv_obj_get_child(node, i), text);
        if (found) return found;
    }
    return NULL;
}

static lv_obj_t *find_alarm_bar(lv_obj_t *screen)
{
    for (uint32_t i = 0; i < lv_obj_get_child_count(screen); ++i) {
        lv_obj_t *child = lv_obj_get_child(screen, i);
        if (lv_obj_get_style_bg_opa(child, 0) == 217) return child;
    }
    return NULL;
}

static unsigned visible_alarm_strips(lv_obj_t *screen, lv_obj_t *fallback_bar)
{
    unsigned count = 0;
    for (uint32_t i = 0; i < lv_obj_get_child_count(screen); ++i) {
        lv_obj_t *child = lv_obj_get_child(screen, i);
        if (child != fallback_bar && lv_obj_get_style_bg_opa(child, 0) == 217 &&
            !lv_obj_is_hidden(child)) ++count;
    }
    return count;
}

static lv_obj_t *find_clock_view(lv_obj_t *screen)
{
    for (uint32_t i = 0; i < lv_obj_get_child_count(screen); ++i) {
        lv_obj_t *child = lv_obj_get_child(screen, i);
        if (find_label(child, "12:30") || find_label(child, "00:00") ||
            find_label(child, "--:--") || find_label(child,"12:\n30") ||
            find_label(child,"00:\n00") || find_label(child,"--:\n--")) return child;
    }
    return NULL;
}

static bool click_matrix_button(lv_obj_t *node, const char *text)
{
    if (lv_obj_check_type(node, &lv_buttonmatrix_class)) {
        for (uint32_t i = 0; i < 16; ++i) {
            const char *key = lv_buttonmatrix_get_button_text(node, i);
            if (key && strcmp(key, text) == 0) {
                lv_buttonmatrix_set_selected_button(node, i);
                lv_obj_send_event(node, LV_EVENT_VALUE_CHANGED, NULL);
                return true;
            }
        }
    }
    for (uint32_t i = 0; i < lv_obj_get_child_count(node); ++i) {
        if (click_matrix_button(lv_obj_get_child(node, i), text)) return true;
    }
    return false;
}

static lv_obj_t *find_matrix_with_first_button(lv_obj_t *node, const char *text)
{
    if (lv_obj_check_type(node, &lv_buttonmatrix_class)) {
        const char *first = lv_buttonmatrix_get_button_text(node, 0);
        if (first && strcmp(first, text) == 0) return node;
    }
    for (uint32_t i = 0; i < lv_obj_get_child_count(node); ++i) {
        lv_obj_t *found = find_matrix_with_first_button(lv_obj_get_child(node, i), text);
        if (found) return found;
    }
    return NULL;
}

static bool pointer_down;
static lv_point_t pointer_point;

static void pointer_read(lv_indev_t *indev, lv_indev_data_t *data)
{
    (void)indev;
    data->state = pointer_down ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
    data->point = pointer_point;
}

static void rotated_pointer_read(lv_indev_t *pointer, lv_indev_data_t *data)
{
    pointer_read(pointer, data);
    lv_display_t *display = lv_indev_get_display(pointer);
    const int width = lv_display_get_horizontal_resolution(display);
    const int height = lv_display_get_vertical_resolution(display);
    /* The UI gate sees logical points. The LVGL driver sees panel base points,
     * which LVGL converts to the logical orientation during pointer dispatch. */
    switch (lv_display_get_rotation(display)) {
    case LV_DISPLAY_ROTATION_90:
        data->point = (lv_point_t){pointer_point.y, width - 1 - pointer_point.x};
        break;
    case LV_DISPLAY_ROTATION_180:
        data->point = (lv_point_t){width - 1 - pointer_point.x, height - 1 - pointer_point.y};
        break;
    case LV_DISPLAY_ROTATION_270:
        data->point = (lv_point_t){height - 1 - pointer_point.y, pointer_point.x};
        break;
    default:
        break;
    }
}

static void pointer_click(lv_display_t *display, lv_obj_t *target)
{
    lv_obj_update_layout(lv_screen_active());
    lv_area_t area;
    lv_obj_get_coords(target, &area);
    pointer_point.x = (area.x1 + area.x2) / 2;
    pointer_point.y = (area.y1 + area.y2) / 2;
    lv_indev_t *pointer = lv_indev_create();
    assert(pointer);
    lv_indev_set_type(pointer, LV_INDEV_TYPE_POINTER);
    lv_indev_set_display(pointer, display);
    lv_indev_set_read_cb(pointer, pointer_read);
    pointer_down = true;
    lv_indev_read(pointer);
    lv_tick_inc(60);
    pointer_down = false;
    lv_indev_read(pointer);
    lv_indev_reset(pointer, NULL);
    lv_indev_delete(pointer);
}

static bool gated_pointer_sample(lv_indev_t *pointer, bool down, uint64_t tick)
{
    pointer_down = down;
    ui_touch_sample(down, pointer_point.x, pointer_point.y, true, tick);
    const bool allowed = ui_lvgl_touch_allowed(down, pointer_point.x, pointer_point.y,
                                               true, tick);
    if (allowed) lv_indev_read(pointer);
    return allowed;
}

/* The product touch gate runs before LVGL dispatches a real button click. */
static bool gated_pointer_tap_area(lv_display_t *display, lv_indev_t *pointer, lv_area_t area)
{
    static uint64_t tick = 1000000;
    tick += 1000;
    pointer_point = (lv_point_t){(area.x1 + area.x2) / 2, (area.y1 + area.y2) / 2};
    assert(pointer_point.x >= 0 && pointer_point.x < lv_display_get_horizontal_resolution(display));
    assert(pointer_point.y >= 0 && pointer_point.y < lv_display_get_vertical_resolution(display));
    ui_touch_sample(false, 0, 0, true, tick);
    const bool down_allowed = gated_pointer_sample(pointer, true, tick + 30);
    lv_tick_inc(60);
    const bool up_allowed = gated_pointer_sample(pointer, false, tick + 90);
    fprintf(stderr, "gated tap %dx%d at %d,%d down=%u up=%u\n",
            lv_display_get_horizontal_resolution(display),
            lv_display_get_vertical_resolution(display),
            pointer_point.x, pointer_point.y, down_allowed, up_allowed);
    return down_allowed && up_allowed;
}

static bool gated_pointer_tap(lv_display_t *display, lv_indev_t *pointer, lv_obj_t *target)
{
    lv_obj_update_layout(lv_screen_active());
    lv_area_t area;
    lv_obj_get_coords(target, &area);
    return gated_pointer_tap_area(display, pointer, area);
}

static lv_indev_t *event_pointer(lv_display_t *display)
{
    lv_indev_t *pointer = lv_indev_create();
    assert(pointer);
    lv_indev_set_type(pointer, LV_INDEV_TYPE_POINTER);
    lv_indev_set_display(pointer, display);
    lv_indev_set_read_cb(pointer, pointer_read);
    lv_indev_set_mode(pointer, LV_INDEV_MODE_EVENT);
    return pointer;
}

static bool gated_pointer_click(lv_display_t *display, lv_obj_t *target)
{
    lv_indev_t *pointer = event_pointer(display);
    const bool allowed = gated_pointer_tap(display, pointer, target);
    lv_indev_reset(pointer, NULL);
    lv_indev_delete(pointer);
    return allowed;
}

static void assert_control_clears_edge(lv_obj_t *control)
{
    lv_obj_update_layout(lv_screen_active());
    lv_area_t area;
    lv_obj_get_coords(control, &area);
    const int x = (area.x1 + area.x2) / 2;
    for (int y = area.y1 + 2; y <= area.y2 - 2; y += area.y2 - area.y1 - 4) {
        assert(ui_lvgl_touch_allowed(true, x, y, true, 2000000));
        assert(ui_lvgl_touch_allowed(false, x, y, true, 2000001));
    }
}

static void assert_readable_clock_label(lv_obj_t *screen, const char *text)
{
    lv_obj_t *label = find_label(screen, text);
    lv_obj_update_layout(screen);
    assert(label && lv_obj_is_visible(label));
    lv_area_t area, viewport;
    lv_obj_get_coords(label, &area);
    lv_obj_get_coords(lv_obj_get_parent(label), &viewport);
    assert(area.x1 >= viewport.x1 && area.x2 <= viewport.x2);
    assert(area.y1 >= viewport.y1 && area.y2 <= viewport.y2);
    lv_point_t measured;
    lv_text_get_size(&measured, text, lv_obj_get_style_text_font(label, 0),
                     lv_obj_get_style_text_letter_space(label, 0),
                     lv_obj_get_style_text_line_space(label, 0),
                     lv_obj_get_content_width(label), LV_TEXT_FLAG_NONE);
    assert(measured.x <= lv_obj_get_content_width(label));
    assert(measured.y <= lv_obj_get_content_height(label));
}

static void type_clock_digits(lv_display_t *display, lv_indev_t *pointer, const char *digits)
{
    lv_obj_t *screen = lv_screen_active();
    lv_obj_t *matrix = find_matrix_with_first_button(screen, "1");
    assert(matrix);
    lv_obj_update_layout(screen);
    lv_area_t bounds;
    lv_obj_get_coords(matrix, &bounds);
    for (const char *d = digits; *d; ++d) {
        uint32_t i = 0;
        for (; i < 16; ++i) {
            const char *key = lv_buttonmatrix_get_button_text(matrix, i);
            if (key && key[0] == *d && !key[1]) break;
        }
        assert(i < 16);
        lv_area_t area = ((lv_buttonmatrix_t *)matrix)->button_areas[i];
        lv_area_move(&area, bounds.x1, bounds.y1);
        assert(gated_pointer_tap_area(display, pointer, area));
    }
}

static void check_offline_clock(lv_display_t *display, Host *host, const char *action)
{
    static const char invalid[] = "Eingabe ungültig; bitte prüfen";
    AppState state = {.alarm_active = true, .start_reason = START_BOOT};
    LocalSettings local = {.clock_style = DIGITAL_LARGE};
    ClockSample clock = {.monotonic_ms = 1000, .domain = 1};
    host->network = (UiNetworkStatus){.offline_setup_exited = true};
    host->manual_clock_required = true;
    host->result = UI_SUBMIT_DISMISSED;
    ui_render(&state, &local, BACKGROUND, &clock);
    assert(!host->network_reads && "start alarm render must not query network interfaces");
    lv_obj_t *screen = lv_screen_active();
    lv_obj_t *bar = find_alarm_bar(screen);
    assert(ui_current_view() == ALARM && bar && !lv_obj_is_hidden(bar));
    assert(!find_label(screen, "YYYYMMDDHHMM Berlin"));
    lv_indev_t *pointer = event_pointer(display);
    assert(!gated_pointer_tap(display, pointer, screen));
    assert(host->submit_calls == 1 && host->last_request.kind == UI_REQUEST_DISMISS_BOOT);

    state.alarm_active = false; /* Publish the accepted boot dismissal. */
    ui_render(&state, &local, ui_current_view(), &clock);
    ui_render(&state, &local, ui_current_view(), &clock);
    assert(!host->network_reads && "time prompt must not query network interfaces");
    assert_readable_clock_label(screen, "YYYYMMDDHHMM Berlin");
    const bool alarm_interrupts = strcmp(action, "alarm") == 0;
    const bool rotation_interrupts = strcmp(action, "rotate") == 0;
    if (alarm_interrupts) {
        state.start_reason = START_CONFIRMATION;
        state.alarm_active = true;
        clock.monotonic_ms += 1000;
        ui_render(&state, &local, ui_current_view(), &clock);
        assert(ui_current_view() == ALARM);
        assert(!find_label(screen, "YYYYMMDDHHMM Berlin"));
        state.alarm_active = false; /* The alarm was acknowledged on a mesh peer. */
        ui_render(&state, &local, ui_current_view(), &clock);
        assert(ui_current_view() == SETTINGS && "missing automatic clock prompt after alarm");
        assert_readable_clock_label(screen, "YYYYMMDDHHMM Berlin");
        assert(host->submit_calls == 1);
    } else if (rotation_interrupts) {
        lv_display_set_rotation(display, LV_DISPLAY_ROTATION_90);
        lv_indev_set_read_cb(pointer, rotated_pointer_read);
        local.orientation = ORIENTATION_90;
        host->width = lv_display_get_horizontal_resolution(display);
        host->height = lv_display_get_vertical_resolution(display);
        clock.monotonic_ms += 1000;
        ui_render(&state, &local, ui_current_view(), &clock);
        assert(ui_current_view() == SETTINGS && "missing automatic clock prompt after rotation");
        assert_readable_clock_label(screen, "YYYYMMDDHHMM Berlin");
        assert(host->submit_calls == 1);
    }
    assert_readable_clock_label(screen, "Speichern");
    assert_readable_clock_label(screen, "Abbrechen");
    lv_obj_t *save = lv_obj_get_parent(find_label(screen, "Speichern"));
    lv_obj_t *cancel = lv_obj_get_parent(find_label(screen, "Abbrechen"));
    assert_control_clears_edge(save);
    assert_control_clears_edge(cancel);
    const bool saving = strcmp(action, "save") == 0 || alarm_interrupts;
    if (saving) {
        assert(gated_pointer_tap(display, pointer, save));
        assert(host->submit_calls == 1);
        assert_readable_clock_label(screen, invalid);
        type_clock_digits(display, pointer, "1425");
        assert_readable_clock_label(screen, "1425");
        clock.monotonic_ms += 3100;
        ui_render(&state, &local, ui_current_view(), &clock);
        assert(!lv_obj_is_visible(find_label(screen, invalid)));
        assert(gated_pointer_tap(display, pointer, save));
        assert(host->submit_calls == 1);
        assert_readable_clock_label(screen, invalid);
        type_clock_digits(display, pointer, "<<<<202610231425");
        assert_readable_clock_label(screen, "2026-10-23T14:25");
        host->result = UI_SUBMIT_QUEUED;
        assert(gated_pointer_tap(display, pointer, save));
        assert(host->submit_calls == 2 && host->last_request.kind == UI_REQUEST_SET_SYSTEM_TIME);
        assert(strcmp(host->last_request.value.local_datetime, "2026-10-23T14:25") == 0);
        assert_readable_clock_label(screen, "Änderung vorgemerkt");
        /* Queuing is not a successful save. Keep the date editable on failure. */
        assert_readable_clock_label(screen, "YYYYMMDDHHMM Berlin");
        assert(gated_pointer_tap(display, pointer, save));
        type_clock_digits(display, pointer, "<");
        assert(host->submit_calls == 2);
        assert_readable_clock_label(screen, "2026-10-23T14:25");
        ui_deferred_result(&host->last_request, UI_SUBMIT_REJECTED);
        assert_readable_clock_label(screen, "Änderung abgelehnt");
        assert_readable_clock_label(screen, "2026-10-23T14:25");
        type_clock_digits(display, pointer, "<6");
        assert_readable_clock_label(screen, "2026-10-23T14:26");
        assert(gated_pointer_tap(display, pointer, save));
        assert(host->submit_calls == 3 && host->last_request.kind == UI_REQUEST_SET_SYSTEM_TIME);
        assert(strcmp(host->last_request.value.local_datetime, "2026-10-23T14:26") == 0);
        host->manual_clock_required = false;
        ui_deferred_result(&host->last_request, UI_SUBMIT_COMMITTED);
        assert_readable_clock_label(screen, "Gespeichert");
    } else if (strcmp(action, "back") == 0) {
        pointer_point = (lv_point_t){host->width / 5, host->height / 2};
        ui_touch_sample(false, 0, 0, true, 2000000);
        assert(gated_pointer_sample(pointer, true, 2000030));
        pointer_point.x = host->width * 4 / 5;
        assert(!gated_pointer_sample(pointer, true, 2000090));
        assert(!gated_pointer_sample(pointer, false, 2000120));
    } else {
        assert(strcmp(action, "cancel") == 0 || rotation_interrupts);
        assert(gated_pointer_tap(display, pointer, cancel));
    }

    ui_render(&state, &local, ui_current_view(), &clock);
    assert(!find_label(screen, "YYYYMMDDHHMM Berlin"));
    assert(!find_label(screen, "Einstellungen"));
    assert(!find_label(screen, "Datum und Uhrzeit"));
    assert(ui_current_view() == BACKGROUND);
    assert(host->submit_calls == (saving ? 3 : 1));

    /* The same editor opened explicitly must restore its Settings caller. */
    if (strcmp(action, "cancel") == 0) {
        ui_render(&state, &local, SETTINGS, &clock);
        lv_obj_t *date_caption = find_label(screen, "Datum und Uhrzeit");
        assert(date_caption);
        lv_obj_t *date = lv_obj_get_parent(date_caption);
        lv_obj_t *settings = lv_obj_get_parent(date);
        lv_obj_update_layout(screen);
        lv_area_t area;
        lv_obj_get_coords(date, &area);
        lv_obj_scroll_to_y(settings, (area.y1 + area.y2 - host->height) / 2, LV_ANIM_OFF);
        int32_t scroll = lv_obj_get_scroll_y(settings);
        assert(scroll > 0);
        assert(gated_pointer_tap(display, pointer, date));
        cancel = lv_obj_get_parent(find_label(screen, "Abbrechen"));
        assert(gated_pointer_tap(display, pointer, cancel));
        assert(!find_label(screen, "YYYYMMDDHHMM Berlin"));
        assert(ui_current_view() == SETTINGS);
        date_caption = find_label(screen, "Datum und Uhrzeit");
        assert(date_caption);
        assert(lv_obj_get_scroll_y(lv_obj_get_parent(lv_obj_get_parent(date_caption))) == scroll);
        assert(host->submit_calls == 1);
    }
    lv_indev_reset(pointer, NULL);
    lv_indev_delete(pointer);
}

static int check_uat_controls(int width, int height, const char *clock_action)
{
    Host host = {.width = width, .height = height, .result = UI_SUBMIT_COMMITTED,
                 .reset_now_ms = 1000};
    host.frame = calloc((size_t)width * height, 2);
    uint16_t *buffer = malloc((size_t)width * 16 * 2);
    assert(host.frame && buffer);
    lv_init();
    lv_display_t *display = lv_display_create(width, height);
    assert(display);
    lv_display_set_color_format(display, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(display, buffer, NULL, (uint32_t)width * 16 * 2,
                           LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(display, flush);
    lv_display_set_user_data(display, &host);
    katmed_i18n_select(KATMED_LANG_DE);
    UiServices services = {.context = &host, .submit = submit,
        .network_status = network_status, .manual_clock_required = manual_clock_required,
        .reset_arm = reset_arm,
        .reset_cancel = reset_cancel, .reset_prepare = reset_prepare_warning,
        .reset_confirm = reset_confirm};
    ui_set_services(&services);
    AppState state = {0};
    LocalSettings local = {.clock_style = DIGITAL_LARGE};
    ClockSample clock = {.monotonic_ms = 1000, .domain = 1};
    if (clock_action) {
        check_offline_clock(display, &host, clock_action);
    } else {
        ui_render(&state, &local, SETTINGS, &clock);
        lv_obj_t *screen = lv_screen_active();
        lv_obj_t *reset = lv_obj_get_parent(find_label(screen, "Werkseinstellungen zurücksetzen"));
        lv_obj_t *settings = lv_obj_get_parent(reset);
        lv_obj_scroll_to_y(settings, 100000, LV_ANIM_OFF);
        lv_obj_update_layout(screen);
        assert_control_clears_edge(reset);
        assert(gated_pointer_click(display, reset));
        assert(host.reset_arms == 1 && host.reset_confirms == 0 && host.reset_marker);
        lv_obj_t *instruction = find_label_prefix(screen, "Um den Factory Reset durchzuführen");
        assert(instruction && lv_obj_is_scrollable(lv_obj_get_parent(instruction)));
        assert(lv_obj_get_style_text_font(instruction, 0) == &katmed_font_14);
        lv_obj_t *cancel = lv_obj_get_parent(find_label(screen, "Abbrechen"));
        lv_area_t instruction_area, cancel_area;
        lv_obj_update_layout(screen);
        lv_obj_get_coords(lv_obj_get_parent(instruction), &instruction_area);
        lv_obj_get_coords(cancel, &cancel_area);
        assert(instruction_area.y2 < cancel_area.y1);
        reset_simulate_hardware_boot(&host, true);
        ui_reset_close_remote();
        ui_reset_show_warning();
        lv_obj_t *warning = find_label_prefix(screen, "WARNUNG: Löscht");
        assert(warning && lv_obj_is_scrollable(lv_obj_get_parent(warning)));
        assert(lv_obj_get_style_text_font(warning, 0) == &katmed_font_14);
        assert(host.reset_confirms == 0);
        host.reset_confirm_blocked=true;
        lv_obj_t *yes=lv_obj_get_parent(find_label(screen,"Ja, zurücksetzen"));
        assert(gated_pointer_click(display,yes));
        assert(host.reset_confirm_attempts==1 && host.reset_confirms==0);
        assert(find_label_prefix(screen,"WARNUNG: Löscht") &&
               host.reset_warning && host.reset_confirmation.valid);
        host.reset_confirm_blocked=false;
        lv_obj_send_event(yes,LV_EVENT_CLICKED,NULL);
        assert(host.reset_confirm_attempts==1 && host.reset_confirms==0);
        assert(gated_pointer_click(display,yes));
        assert(host.reset_confirm_attempts==2 && host.reset_confirms==1 &&
               !host.reset_warning && !host.reset_confirmation.valid);
        host.reset_marker=true;
        reset_simulate_hardware_boot(&host,true);
        ui_reset_show_warning();
        lv_obj_t *no = lv_obj_get_parent(find_label(screen, "Nein"));
        assert(gated_pointer_click(display, no));
        assert(host.reset_confirms == 1 && !host.reset_warning);
        printf("reset confirmation survives a transient refusal and requires a fresh press: %dx%d\n",
               width,height);
    }
    lv_display_delete(display);
    lv_deinit();
    free(buffer);
    free(host.frame);
    return 0;
}

static lv_obj_t *find_control_caption(lv_obj_t *node, const char *text)
{
    if (lv_obj_check_type(node, &lv_label_class) &&
        lv_obj_check_type(lv_obj_get_parent(node), &lv_button_class) &&
        strcmp(lv_label_get_text(node), text) == 0) return node;
    for (uint32_t i = 0; i < lv_obj_get_child_count(node); ++i) {
        lv_obj_t *found = find_control_caption(lv_obj_get_child(node, i), text);
        if (found) return found;
    }
    return NULL;
}

static lv_obj_t *find_slider(lv_obj_t *node)
{
    if(lv_obj_check_type(node,&lv_slider_class))return node;
    for(uint32_t i=0;i<lv_obj_get_child_count(node);++i){
        lv_obj_t *found=find_slider(lv_obj_get_child(node,i));if(found)return found;
    }
    return NULL;
}

static void click_label(lv_obj_t *screen, const char *text)
{
    if ((strcmp(text, "Status") == 0 && ui_current_view() == SETTINGS && !find_label(screen, text)) ||
        (strcmp(text, "Zurück") == 0 && ui_current_view() == UI_VIEW_STATUS)) {
        /* These navigation buttons were removed: exercise the actual edge swipe. */
        static uint64_t nav_time = UINT64_C(10000000);
        nav_time += 1000;
        int height=lv_display_get_vertical_resolution(lv_display_get_default());
        bool down=ui_current_view()==UI_VIEW_STATUS;
        ui_touch_sample(false,0,0,true,nav_time);
        ui_touch_sample(true,100,down?1:height-2,true,nav_time+30);
        ui_touch_sample(true,100,down?100:height-100,true,nav_time+130);
        ui_touch_sample(false,0,0,true,nav_time+230);
        return;
    }
    if (strlen(text) == 1 && strchr("0123456789.,:<", text[0]) &&
        click_matrix_button(screen, text)) return;
    lv_obj_t *caption = find_control_caption(screen, text);
    if (caption) {
        lv_obj_send_event(lv_obj_get_parent(caption), LV_EVENT_CLICKED, NULL);
        return;
    }
    const bool clicked = click_matrix_button(screen, text);
    if (!clicked)
        fprintf(stderr, "button not found: %s\n", text);
    assert(clicked && "button not found");
}

static unsigned count_objects(lv_obj_t *object)
{
    unsigned count = 1;
    for (uint32_t i = 0; i < lv_obj_get_child_count(object); ++i)
        count += count_objects(lv_obj_get_child(object, i));
    return count;
}

static void report_memory(const char *phase)
{
    if (!getenv("KATMED_UI_MEM")) return;
    lv_mem_monitor_t memory;
    lv_mem_monitor(&memory);
    fprintf(stderr, "memory %s: used=%zu peak=%zu free=%zu largest=%zu objects=%u\n",
            phase, memory.total_size - memory.free_size, memory.max_used,
            memory.free_size, memory.free_biggest_size,
            count_objects(lv_screen_active()));
}

static void cycle_views(lv_obj_t *screen)
{
    click_label(screen, "Uhrdesign");
    click_label(screen, "Abbrechen");
    click_label(screen, "Zeiten");
    click_label(screen, "Medikamente: Stunden");
    click_label(screen, "Abbrechen");
    static uint64_t nav_time = UINT64_C(30000000);
    nav_time += 1000;
    swipe(35, 185, nav_time);
    click_label(screen, "Status");
    click_label(screen, "Zurück");
}

static void enter_keys(lv_obj_t *screen, const char *text)
{
    /* Replace the actual configured value now shown on opening the dialog. */
    for (unsigned i = 0; i < 32; ++i) click_label(screen, "<");
    for (const char *cursor = text; *cursor; ++cursor) {
        char key[] = {*cursor, '\0'};
        click_label(screen, key);
    }
}

/* Accepted-model projection must update an already open submenu without writes. */
static AppState option_model;
static LocalSettings option_local;
static ClockSample option_clock;
static bool option_auto;
static bool read_option_auto(void *context) {(void)context;return option_auto;}
static bool read_option_model(void *context, AppState *state,
                              LocalSettings *local, ClockSample *clock)
{
    (void)context;
    *state = option_model; *local = option_local; *clock = option_clock;
    return true;
}

static void assert_option(lv_obj_t *matrix, unsigned selected, unsigned count)
{
    assert(lv_buttonmatrix_get_selected_button(matrix) == selected);
    for (unsigned i = 0; i < count; ++i)
        assert(lv_buttonmatrix_has_button_ctrl(matrix, i,
                   LV_BUTTONMATRIX_CTRL_CHECKED) == (i == selected));
}

static void check_rotation_pointer(lv_display_t *display, Host *host)
{
    option_local.orientation = ORIENTATION_180;
    option_auto = false;
    host->result = UI_SUBMIT_QUEUED;
    ui_render(&option_model, &option_local, SETTINGS, &option_clock);
    lv_obj_t *caption=find_control_caption(lv_screen_active(),"Rotation"); assert(caption);
    lv_obj_scroll_to_view(lv_obj_get_parent(caption),LV_ANIM_OFF);
    pointer_click(display,lv_obj_get_parent(caption));
    lv_obj_t *matrix = find_matrix_with_first_button(lv_screen_active(), "0°");
    assert(matrix);
    lv_obj_scroll_to_y(lv_obj_get_parent(matrix), 0, LV_ANIM_OFF);
    lv_obj_update_layout(lv_screen_active());
    lv_area_t bounds;
    lv_obj_get_coords(matrix, &bounds);
    /* Read the real widget's layout, not a second implementation of hit testing. */
    const lv_area_t row = ((lv_buttonmatrix_t *)matrix)->button_areas[0];
    const int x0 = bounds.x1 + row.x1 + 2, x1 = bounds.x1 + row.x2 - 2;
    const int y0 = bounds.y1 + row.y1 + 2, y1 = bounds.y1 + row.y2 - 2;
    const lv_point_t points[] = {
        {(x0+x1)/2,(y0+y1)/2}, {x0,(y0+y1)/2}, {x1,(y0+y1)/2},
        {x0,y0}, {x1,y0}, {x0,y1}, {x1,y1}, {(x0+x1)/2,y0}, {(x0+x1)/2,y1},
        {(x0+x1)/2,(y0+y1)/2} /* center held across publication too */
    };
    lv_indev_t *pointer = lv_indev_create(); assert(pointer);
    lv_indev_set_type(pointer, LV_INDEV_TYPE_POINTER);
    lv_indev_set_display(pointer, display);
    lv_indev_set_read_cb(pointer, pointer_read);
    for(unsigned i=0;i<sizeof(points)/sizeof(points[0]);++i) {
        option_local.orientation=ORIENTATION_180;
        ui_render(&option_model,&option_local,SETTINGS,&option_clock);
        matrix=find_matrix_with_first_button(lv_screen_active(),"0°"); assert(matrix);
        const int calls=host->submit_calls;
        pointer_point=points[i]; pointer_down=true;
        lv_indev_read(pointer);
        assert(host->submit_calls==calls);
        /* Real app-loop publication can occur while the finger is held.
         * The immediate center tap is the reference; padding holds span renders. */
        if(i) for(unsigned tick=0;tick<3;++tick) {
            lv_tick_inc(25);
            ui_render(&option_model,&option_local,SETTINGS,&option_clock);
        }
        pointer_down=false; lv_indev_read(pointer);
        assert(host->submit_calls==calls+1);
        assert(host->last_request.kind==UI_REQUEST_SET_ORIENTATION);
        if(host->last_request.value.orientation!=ORIENTATION_0)
            fprintf(stderr,"rotation pointer point %u delivered wrong intent %u\n",i,
                    (unsigned)host->last_request.value.orientation);
        assert(host->last_request.value.orientation==ORIENTATION_0);
        assert(option_local.orientation==ORIENTATION_180); /* queued is not committed */
        const UiRequest queued=host->last_request;
        option_local.orientation=ORIENTATION_0;
        ui_deferred_result(&queued,UI_SUBMIT_COMMITTED);
        ui_render(&option_model,&option_local,SETTINGS,&option_clock);
        matrix=find_matrix_with_first_button(lv_screen_active(),"0°"); assert(matrix);
        assert_option(matrix,ORIENTATION_0,host->width==240 ? 4u : 5u);
    }
    const int before_cancel=host->submit_calls;
    pointer_point=points[0];pointer_down=true;lv_indev_read(pointer);
    pointer_point=(lv_point_t){0,0};lv_indev_read(pointer);
    lv_tick_inc(25);ui_render(&option_model,&option_local,SETTINGS,&option_clock);
    pointer_down=false;lv_indev_read(pointer);
    assert(host->submit_calls==before_cancel); /* leave/drag must not invent a selection */
    lv_indev_reset(pointer,NULL);lv_indev_delete(pointer);
    puts("rotation hitarea: native pointer center/padding/corners, held-render, exact single queued intent PASS");
}

/* Real LVGL pointer events plus the production gesture gates, never callback injection. */
static uint16_t drag_brightness(lv_display_t *display,Host *host,bool right)
{
    lv_obj_t *slider=find_slider(lv_screen_active());assert(slider);
    lv_obj_scroll_to_view(slider,LV_ANIM_OFF);
    lv_obj_update_layout(lv_screen_active());lv_area_t area;lv_obj_get_coords(slider,&area);
    lv_obj_scroll_by(lv_obj_get_parent(slider),0,
        host->height/2-(area.y1+area.y2)/2,LV_ANIM_OFF);
    lv_obj_update_layout(lv_screen_active());lv_obj_get_coords(slider,&area);
    const int calls=host->submit_calls;const unsigned previews=host->preview_calls;
    const uint8_t stored=host->display_percent;
    const int y=(area.y1+area.y2)/2,span=area.x2-area.x1;
    const int from=area.x1+span*(right?1:4)/5,to=area.x1+span*(right?4:1)/5;
    lv_indev_t *pointer=lv_indev_create();assert(pointer);lv_indev_set_type(pointer,LV_INDEV_TYPE_POINTER);
    lv_indev_set_display(pointer,display);lv_indev_set_read_cb(pointer,pointer_read);
    static uint64_t ticks=20000000;ticks+=1000;
    ui_touch_sample(false,from,y,true,ticks);
    pointer_down=true;pointer_point=(lv_point_t){from,y};
    assert(ui_lvgl_touch_allowed(true,from,y,true,ticks+30));
    ui_touch_sample(true,from,y,true,ticks+30);lv_indev_read(pointer);
    for(int step=1;step<=4;++step){
        const int x=from+(to-from)*step/4;pointer_point=(lv_point_t){x,y};
        assert(ui_lvgl_touch_allowed(true,x,y,true,ticks+30+40*step));
        ui_touch_sample(true,x,y,true,ticks+30+40*step);lv_indev_read(pointer);
        const int32_t held=lv_slider_get_value(slider);
        option_clock.monotonic_ms=ticks+30+40*step;
        ui_render(&option_model,&option_local,SETTINGS,&option_clock);lv_tick_inc(25);lv_timer_handler();
        assert(lv_slider_get_value(slider)==held && ui_current_view()==SETTINGS);
        char percentage[12];snprintf(percentage,sizeof(percentage),"%u%%",(unsigned)held);
        assert(find_label(lv_screen_active(),percentage));
        assert(host->submit_calls==calls && host->display_percent==stored);
    }
    const uint16_t wanted=(uint16_t)lv_slider_get_value(slider);
    assert(wanted>=1 && wanted<=100 && wanted!=stored && host->preview_calls>previews);
    assert(host->preview_percent==wanted);
    pointer_down=false;
    assert(ui_lvgl_touch_allowed(false,to,y,true,ticks+250));
    ui_touch_sample(false,to,y,true,ticks+250);lv_indev_read(pointer);lv_indev_read(pointer);
    assert(ui_current_view()==SETTINGS && find_slider(lv_screen_active())==slider);
    assert(host->submit_calls==calls+1 && host->last_request.kind==UI_REQUEST_SET_BRIGHTNESS &&
           host->last_request.value.display_value==wanted && host->preview_percent==0);
    lv_indev_reset(pointer,NULL);lv_indev_delete(pointer);return wanted;
}

static int check_option_sync(int width, int height, bool hitarea_only)
{
    Host host = {.width = width, .height = height, .result = UI_SUBMIT_PENDING_SHARED};
    lv_init();
    assert(lv_display_create(width, height));
    option_clock = (ClockSample){.monotonic_ms=1000, .domain=17,
                                .quality=CLOCK_UNAVAILABLE};
    SharedSettings settings = app_default_settings();
    const uint8_t catalog[KATMED_CATALOG_BYTES] = {1};
    assert(app_init(&option_model, &settings, &option_clock,
                    (EventId){1,17,1}, 1, catalog) == APP_OK);
    option_model.alarm_active = false;
    option_local = (LocalSettings){.clock_style=DIGITAL_LARGE,
                                   .orientation=ORIENTATION_0};
    katmed_i18n_select(KATMED_LANG_EN);
    UiServices services = {.context=&host, .submit=submit, .read_model=read_option_model,
        .display_settings=read_display,.brightness_preview=preview_brightness,
        .night_copy_status=read_night_copy};
    ui_set_services(&services);
    ui_render(&option_model, &option_local, SETTINGS, &option_clock);
    lv_obj_t *screen = lv_screen_active();
    if(hitarea_only) {
        services.orientation_auto_available=width!=240;
        services.orientation_automatic=read_option_auto;
        ui_set_services(&services);
        check_rotation_pointer(lv_display_get_default(),&host);
        return 0;
    }
    click_label(screen, "Slideshow / playback order");
    lv_obj_t *matrix = find_matrix_with_first_button(screen, "Off"); assert(matrix);
    const unsigned before = option_model.settings.rotation;
    const unsigned target = before == ROTATION_RANDOM ? ROTATION_NAME_ORDER : ROTATION_RANDOM;
    click_label(screen, lv_buttonmatrix_get_button_text(matrix, target));
    assert(host.last_request.kind == UI_REQUEST_SET_ROTATION_MODE);
    assert_option(matrix, before, 3); /* Pending does not predict coordinator acceptance. */
    ui_shared_result(false);
    ui_render(&option_model, &option_local, SETTINGS, &option_clock);
    assert_option(matrix, before, 3);
    click_label(screen, lv_buttonmatrix_get_button_text(matrix, target));
    option_model.settings.rotation = (RotationMode)target;
    ui_shared_result(true);
    ui_render(&option_model, &option_local, SETTINGS, &option_clock);
    assert_option(matrix, target, 3); /* Same live matrix, no submenu rebuild. */
    int calls = host.submit_calls;
    option_model.settings.rotation = ROTATION_OFF;
    ui_render(&option_model, &option_local, SETTINGS, &option_clock);
    assert_option(matrix, ROTATION_OFF, 3); /* Externally accepted state. */
    ui_render(&option_model, &option_local, SETTINGS, &option_clock);
    assert_option(matrix, ROTATION_OFF, 3);
    assert(host.submit_calls == calls);
    settings_parent(); click_label(screen, "Rotation");
    matrix = find_matrix_with_first_button(screen, "0°"); assert(matrix);
    assert_option(matrix, ORIENTATION_0, 4);
    host.result = UI_SUBMIT_REJECTED;
    click_label(screen, "90°");
    assert_option(matrix, ORIENTATION_0, 4);
    host.result = UI_SUBMIT_PENDING_SHARED;
    click_label(screen, "180°");
    assert_option(matrix, ORIENTATION_0, 4);
    ui_shared_result(false);
    assert_option(matrix, ORIENTATION_0, 4);
    host.result = UI_SUBMIT_COMMITTED;
    option_local.orientation = ORIENTATION_90;
    click_label(screen, "90°");
    assert_option(matrix, ORIENTATION_90, 4);
    ui_render(&option_model, &option_local, SETTINGS, &option_clock);
    matrix = find_matrix_with_first_button(screen, "0°"); assert(matrix);
    assert_option(matrix, ORIENTATION_90, 4);
    option_local.orientation = ORIENTATION_270;
    calls = host.submit_calls;
    ui_render(&option_model, &option_local, SETTINGS, &option_clock);
    matrix = find_matrix_with_first_button(screen, "0°"); assert(matrix);
    assert_option(matrix, ORIENTATION_270, 4);
    settings_parent(); click_label(screen, "Slideshow / playback order");
    matrix = find_matrix_with_first_button(screen, "Off"); assert(matrix);
    assert_option(matrix, ROTATION_OFF, 3);
    assert(host.submit_calls == calls && host.store_calls == 0);
    settings_parent();
    services.orientation_auto_available=true;
    services.orientation_automatic=read_option_auto;
    option_auto=true; ui_set_services(&services);
    ui_render(&option_model,&option_local,SETTINGS,&option_clock);
    click_label(screen,"Rotation");
    matrix=find_matrix_with_first_button(screen,"0°"); assert(matrix);
    assert_option(matrix,4,5);
    host.result=UI_SUBMIT_REJECTED;
    click_label(screen,"270°"); // same displayed angle, still a real manual request
    assert(host.last_request.kind==UI_REQUEST_SET_ORIENTATION);
    assert_option(matrix,4,5);
    host.result=UI_SUBMIT_COMMITTED; option_auto=false;
    click_label(screen,"270°"); assert_option(matrix,3,5);
    option_auto=true;
    click_label(screen,"Automatic");
    assert(host.last_request.kind==UI_REQUEST_SET_ORIENTATION_AUTOMATIC);
    assert_option(matrix,4,5);
    calls=host.submit_calls;
    settings_parent(); click_label(screen,"Rotation");
    matrix=find_matrix_with_first_button(screen,"0°"); assert_option(matrix,4,5);
    assert(host.submit_calls==calls);
    for(unsigned angle=0;angle<4;++angle){
        option_local.orientation=(Orientation)angle;
        ui_render(&option_model,&option_local,SETTINGS,&option_clock);
        ui_render(&option_model,&option_local,BACKGROUND,&option_clock);
    }
    assert(image_orientations_seen==15u);
    ui_render(&option_model,&option_local,SETTINGS,&option_clock);
    settings_parent();click_label(screen,"Languages");
    char arabic_name[80];lv_text_ap_proc("العربية",arabic_name);
    assert(find_label(screen,arabic_name)); // native shaping is required even under English UI
    settings_parent();
    calls=host.submit_calls;host.display_percent=37;host.result=UI_SUBMIT_QUEUED;
    ui_render(&option_model,&option_local,SETTINGS,&option_clock);
    assert(!find_label(screen,"Change brightness") && !find_label(screen,"Cancel"));
    assert(find_slider(screen) && host.submit_calls==calls);
    assert(lv_slider_get_min_value(find_slider(screen))==1 && lv_slider_get_max_value(find_slider(screen))==100);
    assert(lv_slider_get_value(find_slider(screen))==37 && find_label(screen,"37%"));
#ifdef KATMED_SURFACE_ALLOC_ACCOUNTING
    lv_obj_t *brightness_text = find_label(screen, "37%");
    surface_fail_next_malloc = true;
    lv_label_set_text(brightness_text, "failed allocation");
    assert(!surface_fail_next_malloc && !lv_label_get_text(brightness_text));
    ui_render(&option_model, &option_local, SETTINGS, &option_clock);
    assert(find_label(screen, "37%") == brightness_text);
    puts("Brightness label recovered after temporary LVGL allocation failure");
#endif
    uint16_t panel_buffer[320 * 16];
    lv_display_t *display = lv_display_get_default();
    lv_display_set_user_data(display, &host);
    lv_display_set_color_format(display, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(display, panel_buffer, NULL, (uint32_t)width * 16 * 2,
                           LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(display, count_flush);
    lv_obj_scroll_to_view(find_label(screen, "37%"), LV_ANIM_OFF);
    draw();
    const unsigned idle_flushes = host.flush_calls;
    for (unsigned i = 0; i < 4; ++i) {
        option_clock.monotonic_ms += 50;
        ui_render(&option_model, &option_local, SETTINGS, &option_clock);
        draw();
    }
    printf("Brightness idle settings refreshes: %u panel transfers\n", host.flush_calls - idle_flushes);
    assert(host.flush_calls == idle_flushes);
    host.display_percent = 38;
    ui_render(&option_model, &option_local, SETTINGS, &option_clock);
    draw();
    assert(host.flush_calls > idle_flushes && find_label(screen, "38%"));
    host.display_percent = 37;
    ui_render(&option_model, &option_local, SETTINGS, &option_clock);
    uint16_t wanted=drag_brightness(lv_display_get_default(),&host,true);
    assert(host.display_percent==37 && find_label(screen,"Change queued"));
    assert(lv_obj_has_state(find_slider(screen),LV_STATE_DISABLED));
    UiRequest queued=host.last_request;
    host.display_percent=(uint8_t)wanted;ui_deferred_result(&queued,UI_SUBMIT_COMMITTED);
    assert(!lv_obj_has_state(find_slider(screen),LV_STATE_DISABLED));
    assert(lv_slider_get_value(find_slider(screen))==wanted && find_label(screen,"Saved"));
    assert(lv_obj_get_parent(find_slider(screen))!=screen);
    assert(lv_slider_get_value(find_slider(screen))==wanted); /* inline accepted value */
    host.result=UI_SUBMIT_UNAVAILABLE;
    (void)drag_brightness(lv_display_get_default(),&host,false);
    assert(lv_slider_get_value(find_slider(screen))==wanted); /* rollback, not saved */
    assert(find_label(screen,"Save currently not available"));
    host.result=UI_SUBMIT_QUEUED;
    (void)drag_brightness(lv_display_get_default(),&host,false);queued=host.last_request;
    ui_deferred_result(&queued,UI_SUBMIT_UNAVAILABLE);
    assert(lv_slider_get_value(find_slider(screen))==wanted &&
           !lv_obj_has_state(find_slider(screen),LV_STATE_DISABLED));
    (void)drag_brightness(lv_display_get_default(),&host,false);queued=host.last_request;
    click_label(screen,"Configure night mode");
    host.result=UI_SUBMIT_COMMITTED;
    calls=host.submit_calls;click_label(screen,"Enable night mode");
    assert(host.submit_calls==calls+1 && host.last_request.kind==UI_REQUEST_SET_NIGHT_ENABLED);
    click_label(screen,"Set night mode globally on all devices in the mesh");
    assert(host.last_request.kind==UI_REQUEST_COPY_NIGHT && find_label(screen,"No global night copy yet"));
    host.night_copy = (KatmedNightCopyStatus){.local_saved=true, .active=true,
        .membership_known=true, .expected=3, .acknowledged=1, .rejected=1};
    ui_render(&option_model,&option_local,SETTINGS,&option_clock);
    assert(find_label(screen,"Mesh: 1/3 acknowledged, 1 rejected, 1 pending"));
    host.night_copy.active = false;
    host.night_copy.finished = true;
    ui_render(&option_model,&option_local,SETTINGS,&option_clock);
    assert(find_label(screen,"Mesh: 1/3 acknowledged, 1 rejected, 1 unconfirmed"));
    host.night_copy = (KatmedNightCopyStatus){.local_saved=true, .finished=true};
    ui_render(&option_model,&option_local,SETTINGS,&option_clock);
    assert(find_label(screen,"Mesh result still unknown"));
#ifdef KATMED_SURFACE_ALLOC_ACCOUNTING
    lv_obj_t *night_text = find_label(screen, "Mesh result still unknown");
    surface_fail_next_malloc = true;
    lv_label_set_text(night_text, "failed allocation");
    assert(!surface_fail_next_malloc && !lv_label_get_text(night_text));
    ui_render(&option_model, &option_local, SETTINGS, &option_clock);
    assert(find_label(screen, "Mesh result still unknown") == night_text);
#endif
    click_label(screen,"Night starts HH:MM");calls=host.submit_calls;
    host.display_percent=(uint8_t)queued.value.display_value;ui_deferred_result(&queued,UI_SUBMIT_COMMITTED);
    assert(find_label(screen,"Night time HH:MM") && host.submit_calls==calls);
    click_label(screen,"Cancel");
    settings_parent();
    services.network_status=network_status;
    services.manual_clock_required=manual_clock_required;
    ui_set_services(&services);
    host.network=(UiNetworkStatus){.configured=true,.setup_open=true};
    strcpy(host.network.setup_ssid,"synthetic-setup");
    strcpy(host.network.setup_password,"synthetic-code");
    ui_render(&option_model,&option_local,CLOCK,&option_clock);
    ui_render(&option_model,&option_local,SETTINGS,&option_clock);
    assert(find_label(screen,"Setup active: mesh paused. Saving or leaving setup restarts normal operation."));
    lv_obj_t *leave_setup = find_label(screen,"Leave setup");
    assert(leave_setup && !find_label(screen,"Open setup"));
    assert(find_label(screen,"Leaving setup and a normal restart do not erase data."));
    assert(!find_label(screen,"https://192.0.2.129/"));
    const unsigned setup_reads = host.network_reads;
    strcpy(host.network.ap_ip,"192.0.2.129");
    ui_render(&option_model,&option_local,SETTINGS,&option_clock);
    assert(host.network_reads==setup_reads);
    option_clock.monotonic_ms+=1000;
    ui_render(&option_model,&option_local,SETTINGS,&option_clock);
    assert(find_label(screen,"https://192.0.2.129/"));
    assert(host.network_reads==setup_reads+1);
    assert(find_label(screen,"Leave setup")==leave_setup);
    host.network.ap_ip[0]=0;
    option_clock.monotonic_ms+=1000;
    ui_render(&option_model,&option_local,SETTINGS,&option_clock);
    assert(!find_label(screen,"https://192.0.2.129/"));
    assert(find_label(screen,"Leave setup")==leave_setup);
    host.result=UI_SUBMIT_COMMITTED;
    click_label(screen,"Leave setup");
    assert(host.last_request.kind==UI_REQUEST_EXIT_SETUP);
    host.network.configured=false;
    strcpy(host.network.ap_ip,"192.0.2.129");
    ui_render(&option_model,&option_local,CLOCK,&option_clock);
    ui_render(&option_model,&option_local,SETTINGS,&option_clock);
    assert(find_label(screen,"Initial setup active: configure a group on the web page or leave setup offline. Mesh stays off without a trusted group."));
    assert(find_label(screen,"https://192.0.2.129/"));
    assert(find_label(screen,"Leave setup"));
    click_label(screen,"Leave setup");
    assert(host.last_request.kind==UI_REQUEST_EXIT_SETUP);
    ui_render(&option_model,&option_local,UI_VIEW_STATUS,&option_clock);
    assert(find_label(screen,"AP-IP: 192.0.2.129"));
    host.network.setup_open=false;host.network.offline_setup_exited=true;
    host.network.ap_ip[0]=0;
    ui_render(&option_model,&option_local,CLOCK,&option_clock);
    ui_render(&option_model,&option_local,SETTINGS,&option_clock);
    assert(find_label(screen,"Setup left offline: setup AP off. Mesh needs a trusted group."));
    assert(find_label(screen,"Open setup") && !find_label(screen,"Leave setup"));
    assert(!find_label(screen,"https://192.0.2.129/"));
    puts("brightness slider: inline scrollable settings, native drag both ways, held render, percent, one release intent, queued/deferred/busy rollback/gesture capture PASS");
    ui_set_display_awake(false);
    assert(!ui_lvgl_touch_allowed(true,50,50,true,1000));
    ui_set_display_awake(true);
    assert(!ui_lvgl_touch_allowed(true,50,50,true,1000));
    assert(!ui_lvgl_touch_allowed(false,50,50,true,1001));
    assert(ui_lvgl_touch_allowed(true,50,50,true,1000));
    (void)ui_lvgl_touch_allowed(false,50,50,true,1001);
    puts("night UI: genuine controls, percent edit, explicit copy and complete wake-contact quarantine PASS");
    puts("option-sync: pending/rejected/accepted/external/orientation/navigation PASS");
    settings_parent();
    services.orientation_auto_available=width!=240;
    services.orientation_automatic=read_option_auto;
    ui_set_services(&services);
    check_rotation_pointer(lv_display_get_default(),&host);
    host.manual_clock_required=false;
    ui_render(&option_model,&option_local,CLOCK,&option_clock);
    assert(!find_label(screen,"YYYYMMDDHHMM Berlin"));
    host.manual_clock_required=true;
    ui_render(&option_model,&option_local,CLOCK,&option_clock);
    assert(ui_current_view()==SETTINGS && find_label(screen,"YYYYMMDDHHMM Berlin"));
    return 0;
}

/* Exercise the real shaping API with insufficient temporary heap. The output
 * buffer is caller-owned and sized for both original and shaped public text. */
static void text_shaping_allocation_failure(void)
{
    /* Legacy shaping lookup truncates supplementary codepoints to16bits.
     * Its nominal byte count can therefore be smaller than the raw UTF-8. */
    const char supplementary[] =
        "\xF0\x90\x98\xA7\xF0\x90\x98\xA7\xF0\x90\x98\xA7\xF0\x90\x98\xA7\xF0\x90\x98\xA7"
        "\xF0\x90\x98\xA7\xF0\x90\x98\xA7\xF0\x90\x98\xA7\xF0\x90\x98\xA7\xF0\x90\x98\xA7"
        "\xF0\x90\x98\xA7\xF0\x90\x98\xA7\xF0\x90\x98\xA7\xF0\x90\x98\xA7\xF0\x90\x98\xA7"
        "\xF0\x90\x98\xA7\xF0\x90\x98\xA7\xF0\x90\x98\xA7\xF0\x90\x98\xA7\xF0\x90\x98\xA7"
        "\xF0\x90\x98\xA7\xF0\x90\x98\xA7\xF0\x90\x98\xA7\xF0\x90\x98\xA7\xF0\x90\x98\xA7"
        "\xF0\x90\x98\xA7\xF0\x90\x98\xA7\xF0\x90\x98\xA7\xF0\x90\x98\xA7\xF0\x90\x98\xA7"
        "\xF0\x90\x98\xA7\xF0\x90\x98\xA7\xF0\x90\x98\xA7\xF0\x90\x98\xA7\xF0\x90\x98\xA7"
        "\xF0\x90\x98\xA7\xF0\x90\x98\xA7\xF0\x90\x98\xA7\xF0\x90\x98\xA7\xF0\x90\x98\xA7";
    const char *samples[] = {
        "A long public warning must remain readable when shaping has no heap.",
        "السلام عليكم السلام عليكم السلام عليكم", supplementary
    };
    for (unsigned i = 0; i < sizeof(samples) / sizeof(samples[0]); ++i) {
        lv_mem_monitor_t before, limited, after;
        lv_mem_monitor(&before);
        void *pressure[2048];
        unsigned allocated = 0;
        while (allocated < sizeof(pressure) / sizeof(pressure[0])) {
            void *block = lv_malloc(32);
            if (!block) break;
            pressure[allocated++] = block;
        }
        assert(allocated && allocated < sizeof(pressure) / sizeof(pressure[0]));
        lv_mem_monitor(&limited);
        assert(limited.free_biggest_size <
               sizeof(uint32_t) * (lv_text_get_encoded_length(samples[i]) + 1));
        char output[256];
        assert(strlen(samples[i]) < sizeof(output));
        assert(lv_text_ap_strlen(samples[i]) + 1 < sizeof(output));
        const size_t capacity = lv_text_ap_strlen(samples[i]) + 1;
        output[capacity] = (char)0x5a;
        lv_text_ap_proc(samples[i], output);
        assert((unsigned char)output[capacity] == 0x5a);
        if (strlen(samples[i]) < capacity) {
            assert(strcmp(output, samples[i]) == 0);
            char inplace[256];
            strcpy(inplace, samples[i]);
            lv_text_ap_proc(inplace, inplace);
            assert(strcmp(inplace, samples[i]) == 0);
        } else {
            assert(output[0] == '\0');
        }
        while (allocated) lv_free(pressure[--allocated]);
        lv_mem_monitor(&after);
        assert(after.used_cnt == before.used_cnt);
        assert(after.free_size + after.free_cnt * sizeof(size_t) ==
               before.free_size + before.free_cnt * sizeof(size_t));
    }
    char shaped[256];
    lv_text_ap_proc(samples[1], shaped);
    assert(strcmp(shaped, samples[1]) != 0 &&
           "ordinary Arabic shaping must resume after temporary pressure");
}

static void certificate_status_fake(void *context, UiCertificateStatus *status)
{
    *status = *(UiCertificateStatus *)context;
}

static void certificate_tap(lv_display_t *display, lv_obj_t *screen)
{
    lv_obj_t *label = find_label(screen, "Zertifikatsfingerabdruck");
    assert(label);
    lv_obj_t *control = lv_obj_get_parent(label);
    assert(lv_obj_check_type(control, &lv_button_class));
    lv_obj_scroll_to_view(control, LV_ANIM_OFF);
    assert(gated_pointer_click(display, control));
    assert(ui_certificate_status_request());
}

static void check_certificate_geometry(lv_obj_t *screen, int width, int height,
                                       const char *fingerprint, const char *dns,
                                       const char *origin)
{
    lv_obj_t *pin = find_label(screen, fingerprint);
    lv_obj_t *name = find_label(screen, dns);
    lv_obj_t *authority = find_label(screen, origin);
    assert(pin && name && authority);
    lv_obj_t *viewport = lv_obj_get_parent(pin);
    lv_obj_update_layout(screen);
    lv_area_t area;
    lv_obj_get_coords(viewport, &area);
    assert(area.x1 >= 0 && area.x2 < width && area.y1 >= 0 && area.y2 < height);
    if (width == 240 && height == 240) {
        const int x = area.x1 < width - 1 - area.x2 ? area.x1 : width - 1 - area.x2;
        const int y = area.y1 < height - 1 - area.y2 ? area.y1 : height - 1 - area.y2;
        assert((120 - x) * (120 - x) + (120 - y) * (120 - y) < 120 * 120);
    }
    assert(lv_obj_get_width(pin) <= lv_obj_get_content_width(viewport));
    assert(lv_obj_get_style_base_dir(pin, 0) == LV_BASE_DIR_LTR);
    assert(lv_obj_get_content_height(pin) >= 8 * lv_font_get_line_height(&katmed_font_12));
    lv_obj_scroll_to_y(viewport, 32000, LV_ANIM_OFF);
    assert(lv_obj_get_scroll_bottom(viewport) <= 0);
    lv_area_t end;
    lv_obj_get_coords(authority, &end);
    assert(end.x1 >= area.x1 && end.x2 <= area.x2 && end.y2 <= area.y2);
    assert(end.y2 >= area.y1);
    draw();
}

static int check_certificate_status(int width, int height)
{
    assert((width == 240 && height == 240) || (width == 172 && height == 320) ||
           (width == 320 && height == 172));
    Host host = {.width = width, .height = height};
    host.frame = calloc((size_t)width * height, 2);
    uint16_t *buffer = malloc((size_t)width * 16 * 2);
    assert(host.frame && buffer);
    lv_init();
    lv_display_t *display = lv_display_create(width, height);
    assert(display);
    lv_display_set_color_format(display, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(display, buffer, NULL, (uint32_t)width * 16 * 2,
                           LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(display, flush);
    lv_display_set_user_data(display, &host);
    katmed_i18n_select(KATMED_LANG_DE);
    UiCertificateStatus sample = {0};
    UiServices services = {.context = &sample, .certificate_status = certificate_status_fake};
    ui_set_services(&services);
    AppState state = {0};
    LocalSettings local = {.clock_style = DIGITAL_LARGE,
                           .orientation = width > height ? ORIENTATION_90 : ORIENTATION_0};
    ClockSample clock = {.monotonic_ms = 1000, .domain = 1};
    ui_render(&state, &local, UI_VIEW_STATUS, &clock);
    lv_obj_t *screen = lv_screen_active();
    assert(!ui_certificate_status_request());
    certificate_tap(display, screen);
    assert(find_label(screen, "nicht verfügbar"));
    sample.request = ui_certificate_status_request() + 1;
    sample.generation = 7;
    sample.origin_revision = 3;
    sample.device = UINT64_C(0x001122AABBCC);
    sample.interface = UI_CERTIFICATE_STA;
    strcpy(sample.ipv4, "192.0.2.254");
    memset(sample.dns_san, 'a', sizeof(sample.dns_san) - 1);
    strcpy(sample.origin, "https://");
    memset(sample.origin + 8, 'b', sizeof(sample.origin) - 9);
    for (unsigned i = 63; i < sizeof(sample.dns_san) - 1; i += 64) {
        sample.dns_san[i] = '.';
        sample.origin[8 + i] = '.';
    }
    for (unsigned i = 0; i < sizeof(sample.sha256); ++i)
        sample.sha256[i] = (uint8_t)i;
    ui_render(&state, &local, UI_VIEW_STATUS, &clock);
    assert(!find_label(screen, "SHA-256"));
    sample.request = ui_certificate_status_request();
    sample.sampled_tick = lv_tick_get();
    ui_render(&state, &local, UI_VIEW_STATUS, &clock);
    const char *pin = "00010203\n04050607\n08090A0B\n0C0D0E0F\n"
                      "10111213\n14151617\n18191A1B\n1C1D1E1F";
    assert(find_label(screen, "001122AABBCC") && find_label(screen, "192.0.2.254"));
    assert(find_label(screen, "IPv4 (WLAN STA)") && find_label(screen, "DNS-SAN") &&
           find_label(screen, "HTTP-Origin"));
    check_certificate_geometry(screen, width, height, pin, sample.dns_san, sample.origin);
    swipe(35, 115, 1100);
    assert(!ui_certificate_status_request() && ui_current_view() == UI_VIEW_STATUS);
    assert(!find_label(screen, pin));

    for (unsigned stage = 0; stage < 8; ++stage) {
        clock.monotonic_ms += 100;
        certificate_tap(display, screen);
        sample.request = ui_certificate_status_request();
        sample.sampled_tick = lv_tick_get();
        sample.generation = 7;
        ui_render(&state, &local, UI_VIEW_STATUS, &clock);
        assert(find_label(screen, pin));
        switch (stage) {
        case 0: ++sample.generation; break;
        case 1: sample.ipv4[8] = '1'; break;
        case 2: sample.origin[8] = 'c'; break;
        case 3: sample.generation = 0; break;
        case 4: clock.monotonic_ms += 90000; break;
        case 5: ui_set_display_awake(false); break;
        case 6: lv_tick_inc(251); lv_timer_handler(); break;
        case 7: sample.origin_revision += 2; break; /* Returned Origin text, newer revision. */
        }
        if (stage == 5) {
            assert(!ui_certificate_status_request() && !find_label(screen, pin));
            ui_set_display_awake(true);
            assert(!ui_lvgl_touch_allowed(false, 0, 0, true, clock.monotonic_ms));
        }
        if (stage == 6)
            assert(!ui_certificate_status_request() && !find_label(screen, pin));
        ui_render(&state, &local, UI_VIEW_STATUS, &clock);
        assert(!ui_certificate_status_request() && !find_label(screen, pin));
    }
    ui_render(&state, &local, UI_VIEW_STATUS, &clock);
    certificate_tap(display, screen);
    sample.request = ui_certificate_status_request();
    sample.sampled_tick = lv_tick_get();
    sample.interface = UI_CERTIFICATE_AP;
    sample.origin[0] = '\0';
    ui_render(&state, &local, UI_VIEW_STATUS, &clock);
    assert(find_label(screen, "IPv4 (WLAN AP)") && find_label(screen, "nicht verfügbar"));
    assert(find_label(screen, pin));
    state.alarm_active = true;
    state.start_reason = START_BOOT;
    ui_render(&state, &local, ALARM, &clock);
    assert(!ui_certificate_status_request() && !find_label(screen, pin));
    assert(ui_current_view() == ALARM);
    printf("certificate status %dx%d: touch, complete binding, scroll, invalidation PASS\n",
           width, height);
    lv_display_delete(display);
    lv_deinit();
    free(buffer);
    free(host.frame);
    return 0;
}

#if defined(KATMED_SURFACE_ALLOC_ACCOUNTING) && LV_MEM_SIZE == (34 * 1024U)
static int32_t viewport_scroll_limit(lv_obj_t *panel)
{
    return LV_MAX(0, lv_obj_get_scroll_y(panel) + lv_obj_get_scroll_bottom(panel));
}

typedef enum {
    SETTINGS_SCROLL_STANDARD,
    SETTINGS_SCROLL_ROUNDTRIP,
    SETTINGS_SCROLL_ROUNDTRIP_DRAG,
} SettingsScrollCase;

static void rotate_c6_display(lv_display_t *display, Host *host, const AppState *state,
                              LocalSettings *local, ClockSample *clock, Orientation angle)
{
    /* Match the C6 live transition from Main through Board to the next render. */
    assert(ui_prepare_display_rebuild());
    lv_display_set_rotation(display, (lv_display_rotation_t)angle);
    local->orientation = angle;
    host->width = lv_display_get_horizontal_resolution(display);
    host->height = lv_display_get_vertical_resolution(display);
    assert(lv_display_get_rotation(display) == (lv_display_rotation_t)angle);
    assert(host->width == (angle == ORIENTATION_0 ? 172 : 320));
    assert(host->height == (angle == ORIENTATION_0 ? 320 : 172));
    clock->monotonic_ms += 1000;
    ui_render(state, local, ui_current_view(), clock);
    lv_refr_now(display);
    assert(surface_allocation_failures == 0);
}

static lv_obj_t *languages_viewport(const Host *host)
{
    lv_obj_t *screen = lv_screen_active();
    lv_obj_t *heading = find_label(screen, "Languages");
    assert(ui_current_view() == SETTINGS && heading && find_control_caption(screen, "English") &&
           !find_label(screen, "Settings"));
    lv_obj_t *panel = lv_obj_get_parent(heading);
    assert(!lv_obj_is_hidden(panel));
    assert(lv_obj_get_width(panel) == host->width && lv_obj_get_height(panel) == host->height);
    return panel;
}

static void drag_scroll_viewport(lv_display_t *display, int from_y, int to_y, uint64_t tick)
{
    lv_indev_t *pointer = lv_indev_create();
    assert(pointer);
    lv_indev_set_type(pointer, LV_INDEV_TYPE_POINTER);
    lv_indev_set_display(pointer, display);
    lv_indev_set_read_cb(pointer, rotated_pointer_read);
    lv_indev_set_mode(pointer, LV_INDEV_MODE_EVENT);
    ui_touch_sample(false, 0, 0, true, tick);
    const int x = lv_display_get_horizontal_resolution(display) / 2 - 2;
    for (int step = 0; step <= 5; ++step) {
        pointer_point = (lv_point_t){x, from_y + (to_y - from_y) * step / 5};
        assert(gated_pointer_sample(pointer, true, tick + 30 + (uint64_t)step * 25));
        lv_tick_inc(25);
    }
    assert(gated_pointer_sample(pointer, false, tick + 180));
    lv_tick_inc(25);
    lv_anim_refr_now();
    lv_indev_reset(pointer, NULL);
    lv_indev_delete(pointer);
}

static lv_display_t *init_scroll_display(Host *host)
{
    static uint16_t frame[240 * 240];
    static uint16_t draw_buffer[2][320 * 16];
    host->frame = frame;
    lv_init();
    lv_display_t *display = lv_display_create(host->width, host->height);
    assert(display && lv_display_get_rotation(display) == LV_DISPLAY_ROTATION_0);
    lv_display_set_color_format(display, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(display, draw_buffer[0], draw_buffer[1], sizeof(draw_buffer[0]),
                           LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(display, flush);
    lv_display_set_user_data(display, host);
    return display;
}

static int check_settings_rotation_scroll(SettingsScrollCase scenario)
{
    Host host = {.width = 172, .height = 320};
    lv_display_t *display = init_scroll_display(&host);
    katmed_i18n_select(KATMED_LANG_EN);
    UiServices services = {.context = &host, .submit = submit};
    ui_set_services(&services);
    AppState state = {0};
    LocalSettings local = {.clock_style = DIGITAL_LARGE, .orientation = ORIENTATION_0};
    ClockSample clock = {.monotonic_ms = 1000, .domain = 1};
    ui_render(&state, &local, SETTINGS, &clock);
    lv_obj_t *screen = lv_screen_active();
    lv_obj_t *entry = find_control_caption(screen, "Languages");
    assert(entry && find_label(screen, "Settings"));
    lv_obj_t *button = lv_obj_get_parent(entry);
    lv_obj_t *root = lv_obj_get_parent(button);
    lv_obj_update_layout(root);
    assert(lv_obj_get_width(root) == 172 && lv_obj_get_height(root) == 320);
    const int32_t root_before = 47;
    const int32_t root_portrait_limit = viewport_scroll_limit(root);
    lv_obj_scroll_to_y(root, root_before, LV_ANIM_OFF);
    assert(lv_obj_get_scroll_y(root) == root_before);
    assert(gated_pointer_click(display, button));

    lv_obj_update_layout(screen);
    lv_obj_t *languages = languages_viewport(&host);
    const int32_t languages_before = 121;
    const int32_t languages_portrait_limit = viewport_scroll_limit(languages);
    lv_obj_scroll_to_y(languages, languages_before, LV_ANIM_OFF);
    lv_refr_now(display);
    assert(lv_obj_get_scroll_y(languages) == languages_before);
    fprintf(stderr, "portrait 172x320: Settings=%d/%d Languages=%d/%d\n",
            (int)root_before, (int)root_portrait_limit,
            (int)languages_before, (int)languages_portrait_limit);

    rotate_c6_display(display, &host, &state, &local, &clock, ORIENTATION_90);
    languages = languages_viewport(&host);
    const int32_t languages_limit = viewport_scroll_limit(languages);
    const int32_t languages_expected = LV_MIN(languages_before, languages_limit);
    const int32_t languages_actual = lv_obj_get_scroll_y(languages);
    fprintf(stderr, "landscape 320x172: Languages offset=%d expected=%d limit=%d\n",
            (int)languages_actual, (int)languages_expected, (int)languages_limit);

    if (scenario != SETTINGS_SCROLL_STANDARD) {
        assert(languages_actual == languages_expected);
        const int32_t landscape_offset =
            languages_portrait_limit + (languages_limit - languages_portrait_limit) / 2;
        assert(languages_portrait_limit < landscape_offset && landscape_offset < languages_limit);
        lv_obj_scroll_to_y(languages, landscape_offset, LV_ANIM_OFF);
        assert(lv_obj_get_scroll_y(languages) == landscape_offset);
        fprintf(stderr, "roundtrip start 320x172: Languages offset=%d limit=%d\n",
                (int)landscape_offset, (int)languages_limit);

        rotate_c6_display(display, &host, &state, &local, &clock, ORIENTATION_0);
        languages = languages_viewport(&host);
        const int32_t clamp = viewport_scroll_limit(languages);
        const int32_t portrait_offset = lv_obj_get_scroll_y(languages);
        fprintf(stderr, "roundtrip portrait 172x320: Languages offset=%d limit=%d\n",
                (int)portrait_offset, (int)clamp);
        assert(clamp == languages_portrait_limit && portrait_offset == clamp);

        if (scenario == SETTINGS_SCROLL_ROUNDTRIP_DRAG) {
            drag_scroll_viewport(display, 100, 180, UINT64_C(2000000));
            const int32_t dragged = lv_obj_get_scroll_y(languages);
            assert(dragged > 0 && dragged < clamp);
            drag_scroll_viewport(display, 180, 100, UINT64_C(2001000));
            fprintf(stderr, "portrait pointer drags: offset=%d -> %d -> %d\n",
                    (int)clamp, (int)dragged, (int)lv_obj_get_scroll_y(languages));
            assert(lv_obj_get_scroll_y(languages) == clamp);
        }

        const int32_t expected = scenario == SETTINGS_SCROLL_ROUNDTRIP_DRAG
            ? clamp : landscape_offset;
        rotate_c6_display(display, &host, &state, &local, &clock, ORIENTATION_90);
        languages = languages_viewport(&host);
        fprintf(stderr, "roundtrip return 320x172: Languages offset=%d expected=%d limit=%d\n",
                (int)lv_obj_get_scroll_y(languages), (int)expected,
                (int)viewport_scroll_limit(languages));
        assert(viewport_scroll_limit(languages) == languages_limit);
        assert(lv_obj_get_scroll_y(languages) == expected && "landscape scroll after roundtrip");

        if (scenario == SETTINGS_SCROLL_ROUNDTRIP) {
            rotate_c6_display(display, &host, &state, &local, &clock, ORIENTATION_0);
            assert(lv_obj_get_scroll_y(languages_viewport(&host)) == clamp);
            settings_parent();
            lv_obj_t *root_heading = find_label(screen, "Settings");
            assert(root_heading && lv_obj_get_scroll_y(lv_obj_get_parent(root_heading)) == root_before);
            entry = find_control_caption(screen, "Languages");
            assert(entry && gated_pointer_click(display, lv_obj_get_parent(entry)));
            lv_refr_now(display);
            assert(lv_obj_get_scroll_y(languages_viewport(&host)) == clamp);
            rotate_c6_display(display, &host, &state, &local, &clock, ORIENTATION_90);
            const int32_t reopened = lv_obj_get_scroll_y(languages_viewport(&host));
            fprintf(stderr, "roundtrip after normal portrait back and reopen: offset=%d expected=%d\n",
                    (int)reopened, (int)clamp);
            assert(reopened == clamp);
        }
    }

    settings_parent();
    lv_refr_now(display);
    assert(surface_allocation_failures == 0);
    lv_obj_t *heading = find_label(screen, "Settings");
    assert(ui_current_view() == SETTINGS && heading && !find_control_caption(screen, "English"));
    root = lv_obj_get_parent(heading);
    assert(!lv_obj_is_hidden(root));
    assert(lv_obj_get_width(root) == 320 && lv_obj_get_height(root) == 172);
    const int32_t root_limit = viewport_scroll_limit(root);
    const int32_t root_expected = LV_MIN(root_before, root_limit);
    const int32_t root_actual = lv_obj_get_scroll_y(root);
    fprintf(stderr, "after back swipe: Settings offset=%d expected=%d limit=%d\n",
            (int)root_actual, (int)root_expected, (int)root_limit);

    /* A reset to zero or a shared scroll slot must remain observable after clamping. */
    assert(languages_expected > 0 && root_expected > 0 && languages_expected != root_expected);
    assert(LV_MIN(root_before, languages_limit) != languages_expected);
    assert(LV_MIN(languages_before, root_limit) != root_expected);
    assert(languages_actual == languages_expected && root_actual == root_expected);
    assert(host.submit_calls == 0);
    return 0;
}

static void no_certificate_status(void *context, UiCertificateStatus *status)
{
    (void)context;
    *status = (UiCertificateStatus){0};
}

static lv_obj_t *status_viewport(const Host *host)
{
    lv_obj_t *screen = lv_screen_active();
    lv_obj_update_layout(screen);
    lv_obj_t *title = find_label(screen, "Status");
    assert(ui_current_view() == UI_VIEW_STATUS && title && !ui_certificate_status_request());
    lv_obj_t *panel = lv_obj_get_parent(title);
    assert(find_control_caption(panel, "Zertifikatsfingerabdruck"));
    assert(lv_obj_is_scrollable(panel) && !lv_obj_is_hidden(panel));
    assert(lv_obj_get_width(panel) == host->width && lv_obj_get_height(panel) == host->height);
    return panel;
}

static int32_t measure_status_scroll(const Host *host)
{
    lv_obj_t *panel = status_viewport(host);
    const int32_t limit = viewport_scroll_limit(panel);
    fprintf(stderr, "normal status %dx%d: rows=%u offset=%d limit=%d\n",
            host->width, host->height, (unsigned)lv_obj_get_child_count(panel),
            (int)lv_obj_get_scroll_y(panel), (int)limit);
    return limit;
}

static int check_status_scroll(bool square, bool user_scroll)
{
    Host host = {.width = square ? 240 : 172, .height = square ? 240 : 320};
    lv_display_t *display = init_scroll_display(&host);
    katmed_i18n_select(KATMED_LANG_DE);
    UiServices services = {.context = &host, .network_status = network_status,
                           .certificate_status = no_certificate_status};
    ui_set_services(&services);
    AppState state = {0};
    LocalSettings local = {.clock_style = DIGITAL_LARGE, .orientation = ORIENTATION_0};
    ClockSample clock = {.monotonic_ms = 1000, .domain = 1};
    ui_render(&state, &local, BACKGROUND, &clock);
    swipe(120, 40, 2000);
    assert(ui_current_view() == SETTINGS);
    lv_obj_t *screen = lv_screen_active();
    click_label(screen, "Status");
    lv_refr_now(display);
    const int32_t tall_limit = measure_status_scroll(&host);
    int32_t short_limit = tall_limit;
    if (!square) {
        rotate_c6_display(display, &host, &state, &local, &clock, ORIENTATION_90);
        short_limit = measure_status_scroll(&host);
        assert(short_limit > 0 && short_limit + 1 < tall_limit);
        rotate_c6_display(display, &host, &state, &local, &clock, ORIENTATION_0);
        assert(viewport_scroll_limit(status_viewport(&host)) == tall_limit);
    }

    const int32_t right_saved = short_limit + (tall_limit - short_limit) / 2;
    const int32_t left_saved = short_limit / 3;
    assert(left_saved > 0 && left_saved < right_saved);
    lv_obj_t *panel = status_viewport(&host);
    lv_obj_scroll_to_y(panel, right_saved, LV_ANIM_OFF);
    assert(lv_obj_get_scroll_y(panel) == right_saved);
    swipe(120, 40, 200000);
    panel = status_viewport(&host);
    assert(lv_obj_get_scroll_y(panel) == 0);
    lv_obj_scroll_to_y(panel, left_saved, LV_ANIM_OFF);
    assert(lv_obj_get_scroll_y(panel) == left_saved);
    swipe(40, 120, 201000);
    assert(lv_obj_get_scroll_y(status_viewport(&host)) == right_saved);

    const int32_t expected = user_scroll ? short_limit : right_saved;
    if (!square) {
        fprintf(stderr, "status roundtrip start: offset=%d limit=%d\n",
                (int)right_saved, (int)tall_limit);
        rotate_c6_display(display, &host, &state, &local, &clock, ORIENTATION_90);
        panel = status_viewport(&host);
        assert(viewport_scroll_limit(panel) == short_limit);
        const int32_t clamped = lv_obj_get_scroll_y(panel);
        fprintf(stderr, "status roundtrip landscape: offset=%d limit=%d\n",
                (int)clamped, (int)short_limit);
        assert(clamped == short_limit);
        if (user_scroll) {
            drag_scroll_viewport(display, 54, 104, 2000000);
            const int32_t dragged = lv_obj_get_scroll_y(panel);
            assert(dragged > 0 && dragged < clamped);
            drag_scroll_viewport(display, 104, 54, 2001000);
            fprintf(stderr, "landscape status pointer drags: offset=%d -> %d -> %d\n",
                    (int)clamped, (int)dragged, (int)lv_obj_get_scroll_y(panel));
            assert(lv_obj_get_scroll_y(panel) == clamped);
        }
        rotate_c6_display(display, &host, &state, &local, &clock, ORIENTATION_0);
        panel = status_viewport(&host);
        const int32_t actual = lv_obj_get_scroll_y(panel);
        fprintf(stderr, "status roundtrip return: offset=%d expected=%d limit=%d\n",
                (int)actual, (int)expected, (int)viewport_scroll_limit(panel));
        assert(viewport_scroll_limit(panel) == tall_limit);
        assert(actual == expected && "portrait status scroll after roundtrip");
    }

    click_label(screen, "Zurück");
    assert(ui_current_view() == SETTINGS && find_label(screen, "Einstellungen"));
    click_label(screen, "Status");
    assert(lv_obj_get_scroll_y(status_viewport(&host)) == expected);
    swipe(120, 40, 3000000);
    assert(lv_obj_get_scroll_y(status_viewport(&host)) == left_saved);
    swipe(40, 120, 3001000);
    assert(lv_obj_get_scroll_y(status_viewport(&host)) == expected);
    fprintf(stderr, "status after back and column swipes: right=%d left=%d\n",
            (int)expected, (int)left_saved);

    if (!square && !user_scroll) {
        lv_obj_scroll_to_y(status_viewport(&host), 0, LV_ANIM_OFF);
        certificate_tap(display, screen);
        rotate_c6_display(display, &host, &state, &local, &clock, ORIENTATION_90);
        assert(lv_obj_get_scroll_y(status_viewport(&host)) == 0);
        fprintf(stderr, "rotation closed certificate detail and returned to normal status\n");
    }
    assert(surface_allocation_failures == 0);
    return 0;
}

static lv_obj_t *reset_localized_label(lv_obj_t *screen, const char *key)
{
    const char *text = katmed_i18n_text(key);
    char shaped[lv_text_ap_strlen(text) + 1];
    lv_text_ap_proc(text, shaped);
    return find_label(screen, shaped);
}

static void reset_pool_frame(lv_display_t *display, const char *phase)
{
    lv_refr_now(display);
    assert(lv_mem_test() == LV_RESULT_OK);
    lv_mem_monitor_t heap;
    lv_mem_monitor(&heap);
    printf("reset pool %s: free=%zu largest=%zu peak=%zu objects=%u failed=%u\n",
           phase, heap.free_size, heap.free_biggest_size, heap.max_used,
           count_objects(lv_screen_active()), surface_allocation_failures);
    assert(surface_allocation_failures == 0);
}

static void reset_scroll_text(lv_indev_t *pointer, lv_obj_t *text, lv_obj_t *action)
{
    assert(text && action);
    lv_obj_t *viewport = lv_obj_get_parent(text);
    assert(lv_obj_is_scrollable(viewport) && lv_obj_get_scroll_dir(viewport) == LV_DIR_VER);
    lv_area_t window, label, button;
    lv_obj_get_content_coords(viewport, &window);
    lv_obj_get_coords(text, &label);
    lv_obj_get_coords(action, &button);
    assert(label.x1 >= window.x1 && label.x2 <= window.x2 && label.y1 >= window.y1);
    assert(window.y2 < button.y1);
    assert(lv_area_get_height(&window) >=
           lv_font_get_line_height(lv_obj_get_style_text_font(text, LV_PART_MAIN)));
    const int limit = LV_MAX(0, lv_obj_get_scroll_bottom(viewport));
    for (unsigned swipe = 0; lv_obj_get_scroll_bottom(viewport) > 0; ++swipe) {
        assert(swipe < 20);
        const int before = lv_obj_get_scroll_y(viewport);
        const uint64_t tick = UINT64_C(2000000) + (uint64_t)swipe * 1000;
        pointer_point.x = (window.x1 + window.x2) / 2;
        for (int step = 0; step <= 4; ++step) {
            pointer_point.y = window.y2 - 2 - (window.y2 - window.y1 - 4) * step / 4;
            assert(gated_pointer_sample(pointer, true, tick + (uint64_t)step * 25));
            lv_tick_inc(25);
        }
        assert(gated_pointer_sample(pointer, false, tick + 125));
        /* Keep the actual input device alive until LVGL's throw has settled. */
        for (unsigned wait = 0; wait < 50; ++wait) {
            lv_tick_inc(20);
            lv_anim_refr_now();
        }
        assert(lv_obj_get_scroll_y(viewport) > before);
    }
    lv_obj_get_coords(text, &label);
    assert(lv_obj_get_scroll_y(viewport) == limit && label.y2 <= window.y2);
    lv_area_t after;
    lv_obj_get_coords(action, &after);
    assert(after.x1 == button.x1 && after.y1 == button.y1 &&
           after.x2 == button.x2 && after.y2 == button.y2);
    printf("reset scroll: viewport=%dx%d label=%dx%d bottom=%d\n",
           (int)lv_area_get_width(&window), (int)lv_area_get_height(&window),
           (int)lv_area_get_width(&label), (int)lv_area_get_height(&label), limit);
}

static void check_reset_rotation(lv_display_t *display, lv_indev_t *pointer, Host *host,
                                 const AppState *state, LocalSettings *local,
                                 const ClockSample *clock, bool warning, Orientation next)
{
    lv_obj_t *screen = lv_screen_active();
    const char *entry_key = "Werkseinstellungen zurücksetzen";
    const char *modal_control = warning ? "Nein" : "Abbrechen";
    const UiView view = warning ? BACKGROUND : SETTINGS;
    if (warning) {
        host->reset_marker = true;
        reset_simulate_hardware_boot(host, true);
        ui_reset_show_warning();
        assert(host->reset_warning && host->reset_confirmation.valid);
    } else {
        ui_render(state, local, view, clock);
        lv_obj_t *entry = reset_localized_label(screen, entry_key);
        assert(entry);
        lv_obj_t *button = lv_obj_get_parent(entry);
        lv_obj_scroll_to_view(button, LV_ANIM_OFF);
        assert(gated_pointer_tap(display, pointer, button));
        assert(host->reset_prepared && host->reset_marker);
    }
    reset_pool_frame(display, "before-rotation");
    lv_obj_t *control = reset_localized_label(screen, modal_control);
    assert(control);
    assert(host->reset_cancels == 0 && host->reset_confirms == 0);

    const Orientation previous = local->orientation;
    host->reset_cancel_blocked = true;
    if (next == previous) {
        /* A language rebuild uses the render path without a Board preflight. */
        katmed_i18n_select(KATMED_LANG_DE);
        ui_render(state, local, view, clock);
        reset_pool_frame(display, "language-rebuild-veto");
        assert(host->reset_cancel_attempts == 1 && host->reset_cancels == 0);
        assert(host->reset_warning && host->reset_confirmation.valid && lv_obj_is_valid(control));
        host->reset_cancel_blocked = false;
        ui_render(state, local, view, clock);
        reset_pool_frame(display, "language-rebuild-after-cancel");
        assert(host->reset_cancel_attempts == 2 && host->reset_cancels == 1);
        assert(!host->reset_warning && !host->reset_confirmation.valid && host->reset_confirms == 0);
        assert(ui_current_view() == BACKGROUND && find_label(screen, "Bild nicht verfügbar"));
        return;
    }
    assert(!ui_prepare_display_rebuild());
    assert(host->reset_cancel_attempts == 1);
    assert(lv_display_get_rotation(display) == (lv_display_rotation_t)previous);
    assert(lv_display_get_horizontal_resolution(display) == host->width);
    assert(lv_display_get_vertical_resolution(display) == host->height);
    reset_pool_frame(display, "rotation-veto");
    assert(reset_localized_label(screen, modal_control) == control);
    assert(gated_pointer_tap(display, pointer, lv_obj_get_parent(control)));
    assert(host->reset_cancel_attempts == 2 && host->reset_cancels == 0);
    assert(host->reset_prepared == !warning && host->reset_marker == !warning);
    assert(host->reset_warning == warning && host->reset_confirmation.valid == warning);
    assert(host->reset_confirms == 0);

    /* The finger is still down as the next orientation sample is applied. */
    lv_obj_t *pressed = reset_localized_label(screen, warning ? "Ja, zurücksetzen" : modal_control);
    assert(pressed);
    lv_obj_t *held_button = lv_obj_get_parent(pressed);
    lv_area_t area;
    lv_obj_get_coords(held_button, &area);
    pointer_point = (lv_point_t){(area.x1 + area.x2) / 2, (area.y1 + area.y2) / 2};
    assert(gated_pointer_sample(pointer, true, UINT64_C(3000000)));
    assert(lv_obj_has_state(held_button, LV_STATE_PRESSED));
    size_t active_requests, active_bytes, after_requests, after_bytes;
    surface_live_requests(&active_requests, &active_bytes);
    host->reset_cancel_blocked = false;
    /* Match Main: abandon, apply LVGL rotation, then render with the new angle. */
    assert(ui_prepare_display_rebuild());
    surface_live_requests(&after_requests, &after_bytes);
    assert(after_requests < active_requests && after_bytes < active_bytes);
    printf("reset rotation release: requests=%zu->%zu bytes=%zu->%zu\n",
           active_requests, after_requests, active_bytes, after_bytes);
    lv_display_set_rotation(display, (lv_display_rotation_t)next);
    local->orientation = next;
    host->width = lv_display_get_horizontal_resolution(display);
    host->height = lv_display_get_vertical_resolution(display);
    ui_render(state, local, view, clock);
    reset_pool_frame(display, "after-rotation");
    assert(!gated_pointer_sample(pointer, false, UINT64_C(3000060)));
    const bool modal_visible = reset_localized_label(screen, modal_control) != NULL;
    printf("reset rotation: %u->%u %dx%d modal=%u cancels=%u prepared=%u marker=%u warning=%u token=%u confirms=%u\n",
           (unsigned)previous * 90, (unsigned)next * 90, host->width, host->height,
           modal_visible, host->reset_cancels,
           host->reset_prepared, host->reset_marker, host->reset_warning,
           host->reset_confirmation.valid, host->reset_confirms);
    assert(!modal_visible && host->reset_cancel_attempts == 3 &&
           host->reset_cancels == 1 && host->reset_confirms == 0 && host->submit_calls == 0);
    assert(!host->reset_prepared && !host->reset_marker &&
           !host->reset_warning && !host->reset_confirmation.valid);
    assert(ui_current_view() == view);
    if (!warning) assert(reset_localized_label(screen, entry_key));
}

static KatmedInteractionStatus reset_mesh_status;

static void reset_mesh_read(void *context, KatmedInteractionStatus *out, uint64_t now)
{
    (void)context;
    (void)now;
    *out = reset_mesh_status;
}

static void check_reset_mesh_overlap(lv_display_t *display, const Host *host,
                                     const AppState *state, const LocalSettings *local,
                                     UiView view, const ClockSample *clock)
{
    const uint16_t before = host->frame[0];
    assert(before != UINT16_MAX);
    reset_mesh_status = (KatmedInteractionStatus){
        .connected = true, .receive_white = true,
        .receive_until_ms = clock->monotonic_ms + 1000
    };
    ui_render(state, local, view, clock);
    lv_refr_now(display);
    const bool pulse_paints_over_reset = host->frame[0] != before;

    reset_mesh_status.greeting_visible = true;
    reset_mesh_status.greeting_id = 7;
    reset_mesh_status.greeting_until_ms = clock->monotonic_ms + 1800000;
    ui_render(state, local, view, clock);
    lv_refr_now(display);
    const bool greeting_paints_over_reset =
        reset_localized_label(lv_screen_active(), "Neues Gerät im Mesh") != NULL;
    fprintf(stderr, "reset overlap: received Morse=%d mesh welcome=%d\n",
            pulse_paints_over_reset, greeting_paints_over_reset);
    assert(!pulse_paints_over_reset && !greeting_paints_over_reset);
}

static int check_reset_small_pool(int width, int height, bool warning, int from, int to)
{
    assert((width == 172 && height == 320) || (width == 320 && height == 172));
    printf("reset profile: pool=%u pointer_bits=%zu geometry=%dx%d locale=ar\n",
           (unsigned)LV_MEM_SIZE, sizeof(void *) * 8, width, height);
    static uint16_t frame[172 * 320];
    static uint16_t draw_buffer[2][320 * 16];
    Host host = {.width = width, .height = height, .frame = frame, .reset_now_ms = 1000};
    lv_init();
    lv_display_t *display = lv_display_create(from >= 0 ? 172 : width, from >= 0 ? 320 : height);
    assert(display);
    if (from >= 0) lv_display_set_rotation(display, (lv_display_rotation_t)from);
    lv_display_set_color_format(display, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(display, draw_buffer[0], draw_buffer[1], sizeof(draw_buffer[0]),
                           LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(display, flush);
    lv_display_set_user_data(display, &host);
    lv_indev_t *pointer = lv_indev_create();
    assert(pointer);
    lv_indev_set_type(pointer, LV_INDEV_TYPE_POINTER);
    lv_indev_set_display(pointer, display);
    lv_indev_set_read_cb(pointer, from >= 0 ? rotated_pointer_read : pointer_read);
    lv_indev_set_mode(pointer, LV_INDEV_MODE_EVENT);
    katmed_i18n_select(KATMED_LANG_AR);
    UiServices services = {.context = &host, .submit = submit, .network_status = network_status,
        .reset_arm = reset_arm, .reset_cancel = reset_cancel, .reset_prepare = reset_prepare_warning,
        .reset_confirm = reset_confirm, .interaction_status = reset_mesh_read};
    ui_set_services(&services);
    AppState state = {0};
    LocalSettings local = {.clock_style = DIGITAL_LARGE,
        .orientation = from >= 0 ? (Orientation)from : width > height ? ORIENTATION_90 : ORIENTATION_0};
    ClockSample clock = {.monotonic_ms = 1000, .domain = 1};
    ui_render(&state, &local, BACKGROUND, &clock);
    lv_obj_t *screen = lv_screen_active();
    reset_pool_frame(display, "startup");
    if (from >= 0) {
        check_reset_rotation(display, pointer, &host, &state, &local, &clock, warning, (Orientation)to);
    } else if (warning) {
        host.reset_marker = true;
        reset_simulate_hardware_boot(&host, false);
        assert(!host.reset_warning && !host.reset_marker);
        host.reset_marker = true;
        reset_simulate_hardware_boot(&host, true);
        assert(host.reset_warning && !host.reset_marker && host.reset_confirms == 0);
        ui_reset_show_warning();
        reset_pool_frame(display, "warning");
        check_reset_mesh_overlap(display, &host, &state, &local, BACKGROUND, &clock);
        lv_obj_t *text = reset_localized_label(screen,
            "WARNUNG: Löscht WLAN, Laufzeittexte, Mesh, Alarm/Verlauf, Webzugang, Zertifikate/ACME, Uploads und Cache. Firmware und Standardbilder bleiben. In einem privaten Build bleiben einkompilierte private Vorgaben erhalten.");
        lv_obj_t *yes_text = reset_localized_label(screen, "Ja, zurücksetzen");
        lv_obj_t *no_text = reset_localized_label(screen, "Nein");
        assert(yes_text && no_text);
        lv_obj_t *yes = lv_obj_get_parent(yes_text);
        lv_obj_t *no = lv_obj_get_parent(no_text);
        assert(lv_obj_get_width(yes) * 10 == lv_obj_get_width(no) * 7);
        assert(lv_obj_get_height(yes) * 10 == lv_obj_get_height(no) * 7);
        reset_scroll_text(pointer, text, yes);
        reset_pool_frame(display, "warning-scrolled");
        assert(gated_pointer_tap(display, pointer, no));
        assert(host.reset_cancels == 1 && host.reset_confirms == 0 && !host.reset_warning &&
               !host.reset_confirmation.valid);
        ui_render(&state, &local, BACKGROUND, &clock);
        assert(reset_localized_label(screen, "Neues Gerät im Mesh"));
        reset_mesh_status = (KatmedInteractionStatus){0};
        ui_render(&state, &local, BACKGROUND, &clock);
        reset_pool_frame(display, "warning-declined");
        host.reset_marker = true;
        reset_simulate_hardware_boot(&host, true);
        ui_reset_show_warning();
        yes_text = reset_localized_label(screen, "Ja, zurücksetzen");
        assert(yes_text);
        yes = lv_obj_get_parent(yes_text);
        lv_obj_send_event(yes, LV_EVENT_CLICKED, NULL);
        assert(host.reset_confirms == 0 && host.reset_warning);
        assert(gated_pointer_tap(display, pointer, yes));
        assert(host.reset_confirms == 1 && !host.reset_warning &&
               !host.reset_confirmation.valid && host.submit_calls == 0);
        reset_pool_frame(display, "confirmation-ram-only");
    } else {
        const char *entry_key = "Werkseinstellungen zurücksetzen";
        ui_render(&state, &local, SETTINGS, &clock);
        lv_obj_t *entry = reset_localized_label(screen, entry_key);
        assert(entry);
        lv_obj_t *button = lv_obj_get_parent(entry);
        lv_obj_t *settings = lv_obj_get_parent(button);
        lv_obj_scroll_to_view(button, LV_ANIM_OFF);
        reset_pool_frame(display, "settings-scrolled");
        const int saved_scroll = lv_obj_get_scroll_y(settings);
        assert(saved_scroll > 0 && gated_pointer_tap(display, pointer, button));
        assert(host.reset_arms == 1 && host.reset_marker && host.reset_confirms == 0);
        reset_pool_frame(display, "preparation");
        check_reset_mesh_overlap(display, &host, &state, &local, SETTINGS, &clock);
        const char *instruction_key =
            "Um den Factory Reset durchzuführen, bitte die RESET-Taste links oben auf der Rückseite des Displays drücken, während diese Kachel offen ist.";
        lv_obj_t *instruction = reset_localized_label(screen, instruction_key);
        lv_obj_t *cancel_text = reset_localized_label(screen, "Abbrechen");
        assert(instruction && cancel_text);
        lv_obj_t *cancel = lv_obj_get_parent(cancel_text);
        reset_scroll_text(pointer, instruction, cancel);
        host.reset_cancel_blocked = true;
        assert(gated_pointer_tap(display, pointer, cancel));
        assert(host.reset_cancels == 0 && host.reset_marker && host.reset_confirms == 0);
        clock.monotonic_ms += 3025;
        ui_render(&state, &local, SETTINGS, &clock);
        reset_pool_frame(display, "preparation-periodic");
        assert(!reset_localized_label(screen, entry_key) &&
               reset_localized_label(screen, instruction_key) == instruction);
        host.reset_cancel_blocked = false;
        assert(gated_pointer_tap(display, pointer, cancel));
        assert(host.reset_cancels == 1 && !host.reset_marker && host.reset_confirms == 0);
        ui_render(&state, &local, SETTINGS, &clock);
        reset_pool_frame(display, "welcome-after-reset-cancel");
        assert(reset_localized_label(screen, "Neues Gerät im Mesh"));
        assert(!reset_localized_label(screen, entry_key));
        clock.monotonic_ms = reset_mesh_status.greeting_until_ms;
        ui_render(&state, &local, SETTINGS, &clock);
        reset_pool_frame(display, "settings-restored-after-welcome");
        assert(!reset_localized_label(screen, "Neues Gerät im Mesh"));
        entry = reset_localized_label(screen, entry_key);
        assert(entry && lv_obj_get_scroll_y(lv_obj_get_parent(lv_obj_get_parent(entry))) == saved_scroll);
        assert(!reset_localized_label(screen, instruction_key));
        host.reset_prepared = true;
        assert(!ui_reset_offer_from_web() && host.reset_arms == 1);
        host.reset_prepared = false;
        ui_render(&state, &local, SETTINGS, &clock);
        assert(reset_localized_label(screen, entry_key));
        assert(ui_reset_offer_from_web() && host.reset_arms == 2 && host.reset_marker);
        assert(reset_cancel(&host)); /* The remote caller clears its RAM marker. */
        ui_reset_close_remote();
        assert(!reset_localized_label(screen, entry_key));
        ui_render(&state, &local, SETTINGS, &clock);
        reset_pool_frame(display, "settings-restored-after-remote-close");
        entry = reset_localized_label(screen, entry_key);
        assert(entry && lv_obj_get_scroll_y(lv_obj_get_parent(lv_obj_get_parent(entry))) == saved_scroll);
        assert(host.reset_confirms == 0 && !host.reset_marker && host.submit_calls == 0);
    }
    lv_anim_delete(pointer, NULL);
    lv_indev_delete(pointer);
    lv_display_delete(display);
    lv_deinit();
    assert(surface_allocation_failures == 0);
    return 0;
}
#endif

static bool mesh_welcome_visible;
static uint64_t mesh_welcome_id;

static void mesh_welcome_status(void *context, KatmedInteractionStatus *out,
                                uint64_t now_ms)
{
    (void)context;
    *out = (KatmedInteractionStatus){.greeting_visible = mesh_welcome_visible,
                                     .greeting_id = mesh_welcome_id,
                                     .greeting_until_ms = now_ms + 1000};
}

static lv_obj_t *find_canvas(lv_obj_t *node)
{
    if (lv_obj_check_type(node, &lv_canvas_class)) return node;
    for (uint32_t i = 0; i < lv_obj_get_child_count(node); ++i) {
        lv_obj_t *found = find_canvas(lv_obj_get_child(node, i));
        if (found) return found;
    }
    return NULL;
}

static int check_mesh_welcome_layout(int width, int height)
{
    assert((width == 240 && height == 240) ||
           (width == 172 && height == 320) ||
           (width == 320 && height == 172));
    Host host = {.width = width, .height = height};
    host.frame = calloc((size_t)width * height, sizeof(*host.frame));
    uint16_t *buffer = calloc((size_t)width * 80, sizeof(*buffer));
    assert(host.frame && buffer);
    lv_init();
    lv_display_t *display = lv_display_create(width, height);
    assert(display);
    lv_display_set_color_format(display, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(display, buffer, NULL, (uint32_t)width * 80 * 2,
                           LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(display, flush);
    lv_display_set_user_data(display, &host);
    UiServices services = {.context = &host, .interaction_status = mesh_welcome_status};
    ui_set_services(&services);
    katmed_i18n_select(KATMED_LANG_DE);
    AppState state = {0};
    LocalSettings local = {.orientation = width > height ? ORIENTATION_90 : ORIENTATION_0};
    ClockSample clock = {.monotonic_ms = 1000, .domain = 1};
    ui_render(&state, &local, BACKGROUND, &clock);
    lv_obj_t *screen = lv_screen_active();
#ifdef KATMED_SURFACE_ALLOC_ACCOUNTING
    size_t base_count = 0, base_bytes = 0;
#endif
    for (unsigned cycle = 0; cycle < 4; ++cycle) {
        mesh_welcome_visible = true;
        mesh_welcome_id = cycle + 1;
        clock.monotonic_ms += 100;
        ui_render(&state, &local, BACKGROUND, &clock);
        lv_obj_update_layout(screen);
        lv_obj_t *canvas = find_canvas(screen);
        lv_obj_t *subtitle = find_label(screen, "Neues Gerät im Mesh");
        lv_obj_t *welcome = find_label(screen, "Herzlich willkommen");
        assert(canvas && subtitle && welcome && !find_label(screen, "Telacore"));
        const int scale = lv_image_get_scale(canvas);
        assert(scale > 256);
        if (width > height) assert(scale > 512);
        lv_area_t subtitle_area, welcome_area;
        lv_obj_get_coords(subtitle, &subtitle_area);
        lv_obj_get_coords(welcome, &welcome_area);
        const int top = lv_obj_get_y(canvas);
        const int bottom = top + (32 * scale + 255) / 256;
        assert(top >= 0 && top < height / 3);
        assert(bottom + 8 <= subtitle_area.y1);
        assert(subtitle_area.y2 < welcome_area.y1 && welcome_area.y2 < height);
        assert(subtitle_area.x1 >= 0 && subtitle_area.x2 < width);
        assert(welcome_area.x1 >= 0 && welcome_area.x2 < width);
        if (width == 240) {
            const lv_area_t rows[] = {subtitle_area, welcome_area};
            for (unsigned row = 0; row < 2; ++row) {
                const int xs[] = {rows[row].x1, rows[row].x2};
                const int ys[] = {rows[row].y1, rows[row].y2};
                for (unsigned x = 0; x < 2; ++x)
                    for (unsigned y = 0; y < 2; ++y) {
                        const int dx = xs[x] - 120, dy = ys[y] - 120;
                        assert(dx * dx + dy * dy <= 120 * 120);
                    }
            }
        }

        const lv_image_dsc_t *image = lv_canvas_get_image(canvas);
        assert(image && image->header.cf == LV_COLOR_FORMAT_A8);
        const uint8_t *mask = image->data;
        int source_min = 104, source_max = -1;
        for (int y = 0; y < 32; ++y)
            for (int x = 0; x < 104; ++x)
                if (mask[y * image->header.stride + x]) {
                    if (x < source_min) source_min = x;
                    if (x > source_max) source_max = x;
                }
        assert(source_min >= 0 && source_min < source_max && source_max < 104);
        int pen = 2;
        for (const char *ch = "Telacore"; *ch; ++ch) {
            lv_font_glyph_dsc_t glyph;
            assert(lv_font_get_glyph_dsc(&katmed_font_26, &glyph, *ch, 0));
            bool ink = false;
            for (int y = 0; y < 32 && !ink; ++y)
                for (int x = LV_MAX(0, pen + glyph.ofs_x);
                     x < LV_MIN(104, pen + glyph.ofs_x + glyph.box_w); ++x)
                    if (mask[y * image->header.stride + x]) ink = true;
            assert(ink && "every existing glyph must be in the mask");
            pen += glyph.adv_w;
        }

        lv_refr_now(display);
        const uint16_t background = host.frame[0];
        int min_x = width, max_x = -1;
        for (int y = top; y < subtitle_area.y1; ++y)
            for (int x = 0; x < width; ++x)
                if (host.frame[y * width + x] != background) {
                    if (x < min_x) min_x = x;
                    if (x > max_x) max_x = x;
                    if (width == 240) {
                        const int dx = x - 120, dy = y - 120;
                        assert(dx * dx + dy * dy <= 120 * 120);
                    }
                }
        const int minimum = width == 240 ? 155 : width == 172 ? 135 : 190;
        assert(max_x - min_x + 1 >= minimum);
        const int expected_min = width / 2 + (source_min - 52) * scale / 256;
        const int expected_max = width / 2 + (source_max - 52) * scale / 256;
        assert(abs(min_x - expected_min) <= 5 && abs(max_x - expected_max) <= 5);
#ifdef KATMED_SURFACE_ALLOC_ACCOUNTING
        assert(surface_allocation_failures == 0);
#endif
        mesh_welcome_visible = false;
        clock.monotonic_ms += 100;
        ui_render(&state, &local, BACKGROUND, &clock);
        lv_refr_now(display);
        assert(!find_canvas(screen) && !find_label(screen, "Herzlich willkommen"));
#ifdef KATMED_SURFACE_ALLOC_ACCOUNTING
        size_t after_count, after_bytes;
        surface_live_requests(&after_count, &after_bytes);
        if (cycle == 0) {
            base_count = after_count;
            base_bytes = after_bytes;
        } else assert(after_count == base_count && after_bytes == base_bytes);
        assert(surface_allocation_failures == 0);
#endif
    }
    lv_display_delete(display);
    lv_deinit();
    free(buffer);
    free(host.frame);
    return 0;
}

static uint32_t selected_test_upload(void *context, uint32_t standard)
{
    (void)standard;
    return *(const uint32_t *)context;
}

static int check_local_image_retry(void)
{
    lv_init();
    lv_display_t *display = lv_display_create(240, 240);
    assert(display);
    uint32_t selected = KATMED_DISPLAY_LOCAL_IMAGE | 42;
    const UiServices services = {.context = &selected, .display_image = selected_test_upload};
    ui_set_services(&services);
    AppState state = {.settings.rotation = ROTATION_NAME_ORDER, .image_count = 4, .image_id = 3};
    LocalSettings local = {.orientation = ORIENTATION_0, .clock_style = DIGITAL_LARGE};
    ClockSample clock = {.monotonic_ms = 1000, .domain = 1};
    local_image_failure = KATMED_IMAGE_UNAVAILABLE;
    ui_render(&state, &local, BACKGROUND, &clock);
    assert(last_presented_image == 3 && local_image_attempts == 1);
    local_image_failure = KATMED_IMAGE_OK;
    clock.monotonic_ms += 50;
    ui_render(&state, &local, BACKGROUND, &clock);
    assert(last_presented_image == 3 && local_image_attempts == 1);
    clock.monotonic_ms += 950;
    ui_render(&state, &local, BACKGROUND, &clock);
    const bool recovered = last_presented_image == selected && local_image_attempts == 2;
    printf("UI local image: attempts=%u fallback=%u same-id recovered=%u after 1000ms\n",
           local_image_attempts, state.image_id, (unsigned)recovered);
    if (recovered) {
        selected = KATMED_DISPLAY_LOCAL_IMAGE | 43;
        local_image_failure = KATMED_IMAGE_IO_ERROR;
        ui_render(&state, &local, BACKGROUND, &clock);
        assert(last_presented_image == 3 && local_image_attempts == 3);
        for (unsigned i = 0; i < 100; ++i) {
            clock.monotonic_ms += 50;
            ui_render(&state, &local, BACKGROUND, &clock);
        }
        assert(last_presented_image == 3 && local_image_attempts == 4);
        selected = KATMED_DISPLAY_LOCAL_IMAGE | 44;
        local_image_failure = KATMED_IMAGE_NOT_FOUND;
        ui_render(&state, &local, BACKGROUND, &clock);
        assert(last_presented_image == 3 && local_image_attempts == 5);
        clock.monotonic_ms += 1000;
        ui_render(&state, &local, BACKGROUND, &clock);
        assert(last_presented_image == 3 && local_image_attempts == 5);
        puts("UI retry: persistent IO bounded, missing upload stays on standard fallback PASS");
        selected = KATMED_DISPLAY_LOCAL_IMAGE | 45;
        local_image_failure = KATMED_IMAGE_BUSY;
        ui_render(&state, &local, BACKGROUND, &clock);
        clock.monotonic_ms += 1000;
        ui_render(&state, &local, BACKGROUND, &clock);
        assert(last_presented_image == 3 && local_image_attempts == 7);
        state.settings.rotation = ROTATION_OFF;
        clock.monotonic_ms += 1000;
        ui_render(&state, &local, BACKGROUND, &clock);
        assert(last_presented_image == 3 && local_image_attempts == 7);
        state.settings.rotation = ROTATION_NAME_ORDER;
        state.alarm_active = true;
        clock.monotonic_ms += 1000;
        ui_render(&state, &local, BACKGROUND, &clock);
        assert(last_presented_image == 3 && local_image_attempts == 7);
        state.alarm_active = false;
        local_image_failure = KATMED_IMAGE_OK;
        ui_render(&state, &local, BACKGROUND, &clock);
        assert(last_presented_image == selected && local_image_attempts == 8);
        puts("UI retry: clear transient condition retried at cadence and paused by rotation off or alarm PASS");
        selected = state.image_id;
        state.alarm_active = true;
        state.settings.rotation = ROTATION_OFF;
        const unsigned attempts = standard_image_attempts;
        standard_image_failure = KATMED_IMAGE_UNAVAILABLE;
        ui_render(&state, &local, BACKGROUND, &clock);
        assert(standard_image_attempts == attempts + 1);
        standard_image_failure = KATMED_IMAGE_BUSY;
        clock.monotonic_ms += 999;
        ui_render(&state, &local, BACKGROUND, &clock);
        assert(standard_image_attempts == attempts + 1);
        ++clock.monotonic_ms;
        ui_render(&state, &local, BACKGROUND, &clock);
        assert(standard_image_attempts == attempts + 2);
        standard_image_failure = KATMED_IMAGE_OK;
        clock.monotonic_ms += 1000;
        ui_render(&state, &local, BACKGROUND, &clock);
        assert(standard_image_attempts == attempts + 3 && last_presented_image == selected);
        clock.monotonic_ms += 1000;
        ui_render(&state, &local, BACKGROUND, &clock);
        assert(standard_image_attempts == attempts + 3);
        puts("UI retry: standard background recovered during alarm with rotation off and stopped retrying PASS");

        selected++;
        standard_image_failure = KATMED_IMAGE_BAD_HASH;
        ui_render(&state, &local, BACKGROUND, &clock);
        assert(standard_image_attempts == attempts + 4);
        clock.monotonic_ms += 1000;
        ui_render(&state, &local, BACKGROUND, &clock);
        assert(standard_image_attempts == attempts + 4);
        puts("UI retry: invalid standard image is not retried PASS");

        selected = KATMED_DISPLAY_LOCAL_IMAGE | 46;
        local_image_failure = KATMED_IMAGE_NOT_FOUND;
        standard_image_failure = KATMED_IMAGE_UNAVAILABLE;
        ui_render(&state, &local, BACKGROUND, &clock);
        assert(local_image_attempts == 9 && standard_image_attempts == attempts + 5);
        clock.monotonic_ms += 999;
        ui_render(&state, &local, BACKGROUND, &clock);
        assert(local_image_attempts == 9 && standard_image_attempts == attempts + 5);
        standard_image_failure = KATMED_IMAGE_BUSY;
        ++clock.monotonic_ms;
        ui_render(&state, &local, BACKGROUND, &clock);
        assert(local_image_attempts == 9 && standard_image_attempts == attempts + 6);
        standard_image_failure = KATMED_IMAGE_OK;
        clock.monotonic_ms += 1000;
        ui_render(&state, &local, BACKGROUND, &clock);
        assert(local_image_attempts == 9 && standard_image_attempts == attempts + 7);
        assert(last_presented_image == state.image_id);
        clock.monotonic_ms += 1000;
        ui_render(&state, &local, BACKGROUND, &clock);
        assert(local_image_attempts == 9 && standard_image_attempts == attempts + 7);
        puts("UI retry: temporary standard fallback outage recovered without retrying a missing upload PASS");

        selected++;
        local_image_failure = KATMED_IMAGE_BUSY;
        standard_image_failure = KATMED_IMAGE_UNAVAILABLE;
        ui_render(&state, &local, BACKGROUND, &clock);
        assert(local_image_attempts == 10 && standard_image_attempts == attempts + 8);
        state.alarm_active = false;
        state.settings.rotation = ROTATION_NAME_ORDER;
        local_image_failure = KATMED_IMAGE_OK;
        clock.monotonic_ms += 1000;
        ui_render(&state, &local, BACKGROUND, &clock);
        assert(last_presented_image == selected && local_image_attempts == 11);
        clock.monotonic_ms += 1000;
        ui_render(&state, &local, BACKGROUND, &clock);
        assert(local_image_attempts == 11 && standard_image_attempts == attempts + 8);
        puts("UI retry: recovered upload cancels the pending standard fallback PASS");

        ++selected;
        ui_render(&state, &local, SETTINGS, &clock);
        assert(local_image_attempts == 11 && "opaque settings must not load a background");
        ++selected;
        ui_render(&state, &local, UI_VIEW_STATUS, &clock);
        assert(local_image_attempts == 11);
        ui_render(&state, &local, UI_VIEW_PLACEHOLDER, &clock);
        assert(local_image_attempts == 12 && last_presented_image == selected);
        ui_render(&state, &local, SETTINGS, &clock);
        ++selected;
        ui_render(&state, &local, SETTINGS, &clock);
        assert(local_image_attempts == 12);
        state.alarm_active = true;
        ui_render(&state, &local, SETTINGS, &clock);
        assert(ui_current_view() == ALARM && local_image_attempts == 13 &&
               last_presented_image == selected);
        puts("UI background: opaque menus skip loads, emergency tile and alarm paint the latest image PASS");

        ++selected;
        local_image_failure = KATMED_IMAGE_NOT_FOUND;
        standard_image_failure = KATMED_IMAGE_OK;
        state.settings.rotation = ROTATION_OFF;
        ui_render(&state, &local, ALARM, &clock);
        assert(last_presented_image == state.image_id);
        lv_obj_t *background = lv_obj_get_child(lv_screen_active(), 0);
        assert(!lv_obj_is_hidden(background));
        const unsigned fallback_before = standard_image_attempts;
        const unsigned upload_before = local_image_attempts;
        /* Simulate the LVGL decoder hiding the already presented fallback. */
        lv_obj_set_hidden(background, true);
        ui_render(&state, &local, ALARM, &clock);
        clock.monotonic_ms += 999;
        ui_render(&state, &local, ALARM, &clock);
        assert(standard_image_attempts == fallback_before);
        ++clock.monotonic_ms;
        ui_render(&state, &local, ALARM, &clock);
        assert(standard_image_attempts == fallback_before + 1 &&
               !lv_obj_is_hidden(background) && local_image_attempts == upload_before);
        lv_obj_set_hidden(background, true);
        ui_render(&state, &local, ALARM, &clock);
        clock.monotonic_ms += 1000;
        ui_render(&state, &local, ALARM, &clock);
        assert(standard_image_attempts == fallback_before + 1 && local_image_attempts == upload_before);
        puts("UI retry: failed refresh of a standard fallback recovers once during an alarm PASS");

        /* With no factory catalog, the selected upload is the only background. */
        ++selected;
        state.image_count = 0;
        state.image_id = 0;
        state.alarm_active = false;
        local_image_failure = KATMED_IMAGE_BUSY;
        standard_image_failure = KATMED_IMAGE_BAD_ID;
        ui_render(&state, &local, BACKGROUND, &clock);
        assert(local_image_attempts == upload_before + 1);
        local_image_failure = KATMED_IMAGE_OK;
        clock.monotonic_ms += 999;
        ui_render(&state, &local, BACKGROUND, &clock);
        assert(local_image_attempts == upload_before + 1);
        ++clock.monotonic_ms;
        ui_render(&state, &local, BACKGROUND, &clock);
        if (local_image_attempts != upload_before + 2 || last_presented_image != selected) {
            fputs("UI retry: upload-only background did not recover with rotation off\n", stderr);
            lv_display_delete(display);
            lv_deinit();
            return 1;
        }
        puts("UI retry: upload-only background recovers with rotation off without changing image PASS");
    }
    lv_display_delete(display);
    lv_deinit();
    return recovered ? 0 : 1;
}

#ifdef KATMED_SURFACE_ALLOC_ACCOUNTING
static void check_clock_text_update(void)
{
    const uint8_t original_language = katmed_i18n_selected();
    katmed_i18n_select(KATMED_LANG_AR);
    lv_obj_t *view = clock_view_create(lv_screen_active());
    assert(view);
    ClockSample clock = {
        .utc_ms = 1791973800000LL, .utc_valid = true, .quality = CLOCK_HOLDOVER
    };
    clock_view_update(view, ANALOG, &clock);
    lv_obj_t *plate = lv_obj_get_child(view, 0);
    lv_obj_t *time = lv_obj_get_child(plate, 0);
    lv_obj_t *quality = lv_obj_get_child(plate, 2);
    const char *shown = lv_label_get_text(quality);
    assert(shown && *shown);
    assert(strcmp(shown, katmed_i18n_text("Zeit nicht synchronisiert")) != 0);
    const unsigned before_second = surface_malloc_calls;
    clock.utc_ms += 1000;
    clock_view_update(view, ANALOG, &clock);
    assert(surface_malloc_calls == before_second);

    surface_fail_next_malloc = true;
    lv_label_set_text(time, "failed allocation");
    assert(!surface_fail_next_malloc && !lv_label_get_text(time));
    clock_view_update(view, ANALOG, &clock);
    assert(lv_label_get_text(time));

    lv_obj_delete(view);
    katmed_i18n_select(original_language);
}
#endif

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "local-image-retry") == 0)
        return check_local_image_retry();
    if (argc == 4 && strcmp(argv[1], "mesh-welcome-layout") == 0)
        return check_mesh_welcome_layout(atoi(argv[2]), atoi(argv[3]));
#if defined(KATMED_SURFACE_ALLOC_ACCOUNTING) && LV_MEM_SIZE == (34 * 1024U)
    if (argc == 2 && strcmp(argv[1], "settings-rotation-scroll") == 0)
        return check_settings_rotation_scroll(SETTINGS_SCROLL_STANDARD);
    if (argc == 2 && strcmp(argv[1], "settings-scroll-roundtrip") == 0)
        return check_settings_rotation_scroll(SETTINGS_SCROLL_ROUNDTRIP);
    if (argc == 2 && strcmp(argv[1], "settings-scroll-roundtrip-drag") == 0)
        return check_settings_rotation_scroll(SETTINGS_SCROLL_ROUNDTRIP_DRAG);
    if (argc == 2 && strcmp(argv[1], "status-scroll-roundtrip") == 0)
        return check_status_scroll(false, false);
    if (argc == 2 && strcmp(argv[1], "status-scroll-roundtrip-drag") == 0)
        return check_status_scroll(false, true);
    if (argc == 2 && strcmp(argv[1], "status-scroll-columns-c3") == 0)
        return check_status_scroll(true, false);
    if (argc == 2 && strcmp(argv[1], "reset-language-rebuild") == 0)
        return check_reset_small_pool(172, 320, true, ORIENTATION_0, ORIENTATION_0);
    if (argc == 5 && strcmp(argv[1], "reset-rotation") == 0) {
        const int from = atoi(argv[2]), to = atoi(argv[3]);
        assert(from >= 0 && from <= ORIENTATION_270 && to >= 0 && to <= ORIENTATION_270 && from != to);
        assert(strcmp(argv[4], "prepare") == 0 || strcmp(argv[4], "warning") == 0);
        return check_reset_small_pool(from % 2 ? 320 : 172, from % 2 ? 172 : 320,
                                      strcmp(argv[4], "warning") == 0, from, to);
    }
    if (argc == 5 && strcmp(argv[1], "reset-small-pool") == 0) {
        assert(strcmp(argv[4], "prepare") == 0 || strcmp(argv[4], "warning") == 0);
        return check_reset_small_pool(atoi(argv[2]), atoi(argv[3]), strcmp(argv[4], "warning") == 0,
                                      -1, -1);
    }
#endif
    if (argc == 4 && strcmp(argv[1], "uat-certificate") == 0)
        return check_certificate_status(atoi(argv[2]), atoi(argv[3]));
    if ((argc == 4 || argc == 5) && strcmp(argv[1], "uat-clock") == 0)
        return check_uat_controls(atoi(argv[2]), atoi(argv[3]), argc == 5 ? argv[4] : "save");
    if (argc == 4 && strcmp(argv[1], "uat-reset") == 0)
        return check_uat_controls(atoi(argv[2]), atoi(argv[3]), NULL);
    if (argc == 4 && strcmp(argv[1], "option-sync") == 0)
        return check_option_sync(atoi(argv[2]), atoi(argv[3]), false);
    if (argc == 4 && strcmp(argv[1], "rotation-hitarea") == 0)
        return check_option_sync(atoi(argv[2]), atoi(argv[3]), true);
    assert(argc == 6);
    Host host = {.width = atoi(argv[1]), .height = atoi(argv[2]),
                 .result = UI_SUBMIT_COMMITTED, .reset_now_ms = 1000};
    int orientation_index = atoi(argv[3]);
    const char *dir = argv[4];
    const char *prefix = argv[5];
    assert(host.width > 0 && host.width <= 320 && host.height > 0 && host.height <= 320);
    assert(orientation_index >= ORIENTATION_0 && orientation_index <= ORIENTATION_270);
    host.frame = calloc((size_t)host.width * host.height, 2);
    uint8_t *draw_buffer = malloc((size_t)host.width * 16 * 2);
    assert(host.frame && draw_buffer);
    lv_init();
    text_shaping_allocation_failure();
    lv_display_t *display = lv_display_create(host.width, host.height);
    lv_display_set_color_format(display, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(display, draw_buffer, NULL, (uint32_t)host.width * 16 * 2,
                           LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(display, flush);
    lv_display_set_user_data(display, &host);
    report_memory("display");
#ifdef KATMED_SURFACE_ALLOC_ACCOUNTING
    check_clock_text_update();
#endif

    UiServices services = {.context = &host, .submit = submit, .connected = connected,
                           .network_status = network_status};
    ui_set_services(&services);
    LocalSettings local = {.orientation = (Orientation)orientation_index,
                           .clock_style = DIGITAL_LARGE};
    ClockSample clock = {.monotonic_ms = 0, .domain = 1,
                         .utc_ms = 1791973800000LL, .utc_valid = true,
                         .quality = CLOCK_SYNCHRONIZED};
    AppState state = {0};
    katmed_i18n_select(KATMED_LANG_DE); /* Existing surface assertions use German source copy. */
    state.alarm_active = true;
#if KATMED_APPSTORE_MAINTENANCE
    state.start_reason = START_BOOT; /* Synthetic maintenance boot notice. */
#else
    state.start_reason = START_SETTINGS; /* Synthetic fixture is a due reminder. */
#endif
    state.image_id = 0;
    state.round.origin = (EventId){.device = 1, .epoch = 1, .sequence = 1};
    state.round.ordinal = 1;
    ui_render(&state, &local, BACKGROUND, &clock);
    assert(find_label(lv_screen_active(), "Bild nicht verfügbar") &&
           "UI must supply the German image fallback label");
    report_memory("alarm-start");
    assert(ui_current_view() == ALARM);

#if KATMED_APPSTORE_MAINTENANCE
    {
    services.reset_arm = reset_arm;
    services.reset_cancel = reset_cancel;
    services.reset_prepare = reset_prepare_warning;
    services.reset_confirm = reset_confirm;
    ui_set_services(&services);
    lv_obj_t *screen = lv_screen_active();
    assert(!ui_reset_offer_from_web());
    ui_appmaint_show_status(0);
    assert(find_label(screen, "C6 AppStore-Wartung"));
    assert(ui_lvgl_touch_allowed(true, host.width / 2, host.height / 2, true, 100));
    assert(ui_lvgl_touch_allowed(false, host.width / 2, host.height / 2, true, 101));
    click_label(screen, "Wartung vorbereiten");
    assert(host.reset_arms == 1 && host.reset_confirms == 0 && host.reset_marker);
    assert(find_label_prefix(screen, "Nur App-Testdaten"));
    ui_reset_close_remote();
    reset_simulate_hardware_boot(&host, true);
    assert(host.reset_warning && !host.reset_marker && host.reset_confirms == 0);
    ui_reset_show_warning();
    assert(find_label_prefix(screen, "WARNUNG: Nach Ihrer Bestätigung"));
    lv_obj_t *confirm = lv_obj_get_parent(find_label(screen, "Ja, zurücksetzen"));
    lv_obj_send_event(confirm, LV_EVENT_PRESSED, NULL);
    lv_obj_send_event(confirm, LV_EVENT_CLICKED, NULL);
    assert(host.reset_confirms == 1 && !host.reset_warning);
    ui_appmaint_show_status(2);
    assert(find_label_prefix(screen, "Wartung abgeschlossen"));
    assert(!find_label(screen, "Wartung vorbereiten"));
    lv_display_delete(display);
    lv_deinit();
    free(draw_buffer);
    free(host.frame);
    return 0;
    }
#endif

    /* A boot contact is discarded until release. */
    ui_touch_sample(true, 100, 100, true, 10);
    ui_touch_sample(false, 0, 0, true, 110);
    assert(host.submit_calls == 0);
    ui_touch_sample(true, 100, 100, true, 200);
    ui_touch_sample(false, 0, 0, true, 300);
    assert(host.submit_calls == 1 && host.store_calls == 1);
    ui_touch_sample(true, 100, 100, true, 310);
    ui_touch_sample(false, 0, 0, true, 380);
    assert(host.submit_calls == 1);
    state.round.ordinal = 2;
    ui_render(&state, &local, ALARM, &clock);
    ui_touch_sample(true, 100, 100, true, 400);
    ui_touch_sample(false, 0, 0, false, 450);
    ui_touch_sample(false, 0, 0, true, 500);
    assert(host.submit_calls == 1);
    ui_touch_sample(true, 100, 100, true, 600);
    ui_touch_sample(false, 0, 0, true, 1300);
    assert(host.submit_calls == 1);
    swipe(60, 130, 1400);
    assert(ui_current_view() == ALARM && host.submit_calls == 1);

    /* The path of a contact matters even if it returns to its start. */
    ui_touch_sample(true, 90, 90, true, 1600);
    ui_touch_sample(true, 170, 90, true, 1660);
    ui_touch_sample(true, 90, 90, true, 1700);
    ui_touch_sample(false, 0, 0, true, 1750);
    assert(host.submit_calls == 1);

    /* A pressed contact belongs to the complete alarm round at touch-down. */
    ui_touch_sample(true, 90, 90, true, 1800);
    state.round.origin.sequence++;
    ui_render(&state, &local, ALARM, &clock);
    ui_touch_sample(false, 0, 0, true, 1880);
    assert(host.submit_calls == 1);

    lv_obj_t *screen = lv_screen_active();
    lv_obj_update_layout(screen);
    lv_obj_t *bar = find_alarm_bar(screen);
    assert(bar);
    int expected_y = host.height == 240 ? 30 : host.height == 320 ? 40 : 22;
    int expected_end = host.height == 240 ? 210 : host.height == 320 ? 280 : 151;
    assert(lv_obj_get_y(bar) == expected_y);
    assert(lv_obj_get_height(bar) == expected_end - expected_y);
    assert(lv_obj_get_style_bg_opa(bar, 0) == 217);
    /* Use a valid core alarm round for time-based presentation. Earlier
     * synthetic rounds intentionally exercise contact boundaries only. */
    AppState display_state = {0};
    SharedSettings display_settings = app_default_settings();
    ClockSample display_start = clock;
    const uint8_t display_catalog[KATMED_CATALOG_BYTES] = {1};
    assert(app_init(&display_state, &display_settings, &display_start,
                    (EventId){1, 1, 1}, 1, display_catalog) == APP_OK);
    clock.monotonic_ms = 2000;
    ui_render(&display_state, &local, ALARM, &clock);
    draw();
    assert(lv_obj_is_hidden(bar));
    unsigned first_strips = visible_alarm_strips(screen, bar);
    assert(first_strips > 0 && first_strips <= 6);
    char name[128];
    snprintf(name, sizeof(name), "%s_alarm_on", prefix);
    snapshot(&host, dir, name);
    clock.monotonic_ms = 2250;
    ui_render(&display_state, &local, ALARM, &clock);
    draw();
    assert(lv_obj_is_hidden(bar));
    unsigned second_strips = visible_alarm_strips(screen, bar);
    assert(second_strips < first_strips);
    snprintf(name, sizeof(name), "%s_alarm_off", prefix);
    snapshot(&host, dir, name);

    /* At all tempos the union of the existing six strips must cover exactly
     * the pixel interval, with neither holes nor a seven-step staircase. */
    const uint64_t stages[] = {0, 30 * 60000u, 60 * 60000u, 90 * 60000u, 120 * 60000u};
    for (unsigned stage = 0; stage < 5; ++stage) {
        int previous_edge = -1;
        unsigned distinct = 0;
        for (unsigned ms = 0; ms < 3000; ms += 10) {
            clock.monotonic_ms = stages[stage] + ms;
            AlarmAnimation animation;
            assert(app_alarm_animation(&display_state, &clock, &animation) == APP_OK);
            ui_render(&display_state, &local, ALARM, &clock);
            if (host.height == 240) {
                /* Endpoint frames are presentation obligations. Complete them
                 * before checking the unchanged same-time interval oracle. */
                for (unsigned settle = 0; settle < 3; ++settle) {
                    draw();
                    ui_render(&display_state, &local, ALARM, &clock);
                }
            }
            lv_obj_update_layout(screen);
            int total_height = expected_end - expected_y;
            int edge = animation.phase_permyriad < 5000 ?
                (animation.phase_permyriad * total_height + 4999) / 5000 :
                (animation.phase_permyriad - 5000) * total_height / 5000;
            int first = animation.phase_permyriad < 5000 ? 0 : edge;
            int last = animation.phase_permyriad < 5000 ? edge : total_height;
            int covered = 0;
            for (uint32_t n = 0; n < lv_obj_get_child_count(screen); ++n) {
                lv_obj_t *part = lv_obj_get_child(screen, n);
                if (part == bar || lv_obj_get_style_bg_opa(part, 0) != 217 ||
                    lv_obj_is_hidden(part)) continue;
                assert(lv_obj_get_y(part) == expected_y + first + covered);
                covered += lv_obj_get_height(part);
            }
            assert(covered == last - first);
            if (edge != previous_edge) ++distinct;
            previous_edge = edge;
        }
        assert(distinct > 80);
    }
    clock.monotonic_ms = 2250;

    /* Alarm beginning during a pressed contact discards its later release. */
    state.alarm_active = false;
    ui_render(&state, &local, ALARM, &clock);
    ui_touch_sample(false, 0, 0, true, 2300);
    ui_touch_sample(true, 90, 90, true, 2310);
    state.alarm_active = true;
    ui_render(&state, &local, BACKGROUND, &clock);
    ui_touch_sample(false, 0, 0, true, 2400);
    assert(host.submit_calls == 1);

    /* None of these service outcomes may be presented as a saved dose. */
    const UiSubmitResult failures[] = {UI_SUBMIT_UNAVAILABLE, UI_SUBMIT_REJECTED,
                                       UI_SUBMIT_PENDING, UI_SUBMIT_STALE};
    const char *messages[] = {"Speichern derzeit nicht verfügbar", "Änderung abgelehnt",
                              "Lokal gespeichert; Gruppe ausstehend", "Vorschau veraltet; erneut prüfen"};
    for (int i = 0; i < 4; ++i) {
        /* PENDING locally saves this round, so each service outcome needs a
         * fresh round before another confirmation request is meaningful. */
        state.round.ordinal++;
        ui_render(&state, &local, ALARM, &clock);
        host.result = failures[i];
        uint64_t t = 2500 + (uint64_t)i * 200;
        ui_touch_sample(true, 90, 90, true, t);
        ui_touch_sample(false, 0, 0, true, t + 80);
        assert(host.submit_calls == i + 2);
        assert(find_label(screen, messages[i]));
        assert(state.alarm_active);
    }
    host.result = UI_SUBMIT_COMMITTED;
    int before_unbound = host.submit_calls;
    ui_set_services(NULL);
    ui_touch_sample(true, 90, 90, true, 3300);
    ui_touch_sample(false, 0, 0, true, 3380);
    assert(host.submit_calls == before_unbound);
    assert(find_label(screen, "Speichern derzeit nicht verfügbar"));
    ui_set_services(&services);

    state.alarm_active = false;
    clock.monotonic_ms = 6000;
    ui_render(&state, &local, ALARM, &clock);
    swipe(60, 130, 6100);
    assert(ui_current_view() == CLOCK);
    ui_render(&state, &local, ui_current_view(), &clock);
    report_memory("clock");
    lv_obj_t *opening_clock = find_clock_view(screen);
    assert(opening_clock);
    lv_timer_handler();
    lv_tick_inc(100);
    lv_timer_handler();
    assert(lv_obj_get_x(opening_clock) == -host.width);
    lv_tick_inc(140);
    lv_timer_handler();
    assert(lv_obj_get_x(opening_clock) > -host.width && lv_obj_get_x(opening_clock) < 0);
    lv_tick_inc(100);
    lv_timer_handler();
    assert(lv_obj_get_x(opening_clock) == 0);
    draw();
    snprintf(name, sizeof(name), "%s_digital_large", prefix);
    snapshot(&host, dir, name);
    swipe(130, 60, 6300);
    assert(ui_current_view() == BACKGROUND);
    lv_tick_inc(100);
    lv_timer_handler();
    lv_tick_inc(140);
    lv_timer_handler();
    const int32_t closing_x = lv_obj_get_x(opening_clock);
    assert(closing_x > -host.width && closing_x < 0);
    swipe(60, 130, 6500);
    assert(ui_current_view() == CLOCK);
    lv_obj_update_layout(opening_clock);
    assert(lv_obj_get_x(opening_clock) == closing_x);
    draw();
    assert(lv_obj_get_x(opening_clock) == 0);
    ui_touch_sample(true, 90, 90, true, 6700);
    state.alarm_active = true;
    ui_render(&state, &local, CLOCK, &clock);
    assert(ui_current_view() == ALARM);
    assert(find_clock_view(screen) == NULL);
    int pre_alarm_calls = host.submit_calls;
    ui_touch_sample(false, 0, 0, true, 6800);
    assert(host.submit_calls == pre_alarm_calls);
    state.alarm_active = false;
    ui_render(&state, &local, ALARM, &clock);
    swipe(60, 130, 6900);
    assert(ui_current_view() == CLOCK);

    local.clock_style = DIGITAL_DATE;
    clock.utc_ms = 1792015200000LL; /* 2026-10-15 00:00 in Berlin. */
    ui_render(&state, &local, CLOCK, &clock);
    draw();
    const char *clock_date = host.width == 172 ? "15.10.\n2026" : "15.10.2026";
    lv_obj_t *date = find_label(screen, clock_date);
    if (!date) {
        lv_obj_t *clock_debug = find_clock_view(screen);
        lv_obj_t *plate_debug = lv_obj_get_child(clock_debug, 0);
        fprintf(stderr, "date actual: %s\n",
                lv_label_get_text(lv_obj_get_child(plate_debug, 1)));
    }
    assert(date);
    snprintf(name, sizeof(name), "%s_digital_date_midnight", prefix);
    snapshot(&host, dir, name);
    Orientation original_orientation = local.orientation;
    local.orientation = (Orientation)((orientation_index + 2) % 4);
    ui_render(&state, &local, CLOCK, &clock);
    lv_obj_t *rotated_clock = find_clock_view(screen);
    assert(rotated_clock);
    assert(!lv_obj_is_hidden(rotated_clock));
    assert(find_label(screen, clock_date));
    local.orientation = original_orientation;
    ui_render(&state, &local, CLOCK, &clock);

    local.clock_style = ANALOG;
    clock.utc_ms = 1791973800000LL; /* 12:30 in Berlin. */
    ui_render(&state, &local, CLOCK, &clock);
    draw();
    lv_obj_t *clock_obj = find_clock_view(screen);
    assert(clock_obj);
    lv_obj_t *plate = lv_obj_get_child(clock_obj, 0);
    lv_obj_t *dial = lv_obj_get_child(clock_obj, 1);
    assert(lv_obj_get_style_bg_opa(plate, 0) == LV_OPA_TRANSP);
    assert(lv_obj_get_style_border_width(dial, 0) == 0);
    for (unsigned mark = 0; mark < 12; ++mark)
        assert(lv_obj_is_hidden(lv_obj_get_child(dial, mark)));
    lv_obj_t *hour_outline = lv_obj_get_child(dial, 12);
    lv_obj_t *hour = lv_obj_get_child(dial, 13);
    lv_obj_t *minute_outline = lv_obj_get_child(dial, 14);
    lv_obj_t *minute_hand = lv_obj_get_child(dial, 15);
    lv_obj_t *second_outline = lv_obj_get_child(dial, 16);
    lv_obj_t *second_hand = lv_obj_get_child(dial, 17);
    lv_obj_t *hub_outline = lv_obj_get_child(dial, 18);
    lv_obj_t *hub = lv_obj_get_child(dial, 19);
    assert(lv_obj_get_style_line_width(second_outline, 0) == 3);
    assert(lv_obj_get_style_line_width(second_hand, 0) == 1);
    assert(lv_obj_get_style_line_rounded(second_outline, 0));
    assert(lv_color_to_u32(lv_obj_get_style_line_color(second_outline, 0)) ==
           lv_color_to_u32(lv_color_black()));
    assert(lv_color_to_u32(lv_obj_get_style_border_color(hub_outline, 0)) ==
           lv_color_to_u32(lv_color_black()));
    assert(lv_obj_get_style_border_width(hub, 0) == 2);
    assert(lv_obj_get_style_border_width(hub_outline, 0) == 3);
    assert(lv_obj_get_width(hub_outline) == lv_obj_get_width(hub) + 2);
    assert(!lv_obj_is_clickable(second_outline));
    assert(!lv_obj_is_clickable(hub_outline));
    assert(lv_obj_get_style_bg_opa(hub_outline, 0) == LV_OPA_TRANSP);
    assert(lv_obj_get_style_bg_opa(hub, 0) == LV_OPA_TRANSP);
    lv_obj_t *outlines[] = {hour_outline, minute_outline};
    for (unsigned h = 0; h < 2; ++h) {
        assert(lv_obj_get_style_line_width(outlines[h], 0) ==
               (lv_obj_get_width(dial) < 240 ? 4 : 5));
        assert(lv_color_to_u32(lv_obj_get_style_line_color(outlines[h], 0)) ==
               lv_color_to_u32(lv_color_black()));
        assert(!lv_obj_is_clickable(outlines[h]));
    }
    assert(lv_obj_get_width(dial) == (host.width < host.height ? host.width : host.height));
    assert(lv_color_to_u32(lv_obj_get_style_line_color(hour, 0)) ==
           lv_color_to_u32(lv_color_hex(0x6baede)));
    assert(lv_color_to_u32(lv_obj_get_style_line_color(minute_hand, 0)) ==
           lv_color_to_u32(lv_color_hex(0xffba19)));
    assert(lv_color_to_u32(lv_obj_get_style_line_color(second_hand, 0)) ==
           lv_color_to_u32(lv_color_hex(0xbdd731)));
    /* A tick within the same minute needs fewer transfers than the full dial. */
    unsigned second_flushes = 0;
    lv_display_add_event_cb(display, count_display_event, LV_EVENT_FLUSH_START, &second_flushes);
    clock.utc_ms += 1000;
    ui_render(&state, &local, CLOCK, &clock);
    draw();
    lv_display_remove_event_cb_with_user_data(display, count_display_event, &second_flushes);
    const unsigned dial_rows = (unsigned)lv_obj_get_height(dial);
    assert(second_flushes > 0 && second_flushes < (dial_rows + 15u) / 16u);

    /* Check projected real-time tips, including seconds within the same minute.
     * This exercises ui_render's cache as well as the actual shared LVGL objects. */
    const unsigned offsets_to_check[] = {0, 15, 30, 45, 59, 60, 11730};
    for (unsigned sample = 0; sample < 7; ++sample) {
        unsigned offset = offsets_to_check[sample];
        unsigned sec = offset % 60;
        unsigned minutes = (30 + offset / 60) % 60;
        unsigned hours = (12 + (30 + offset / 60) / 60) % 12;
        clock.utc_ms = 1791973800000LL + offset * 1000;
        ui_render(&state, &local, CLOCK, &clock);
        draw();
        double center = lv_obj_get_width(dial) / 2;
        double scale = lv_obj_get_width(dial) / 240.0;
        const double angles[] = {(hours + (minutes + sec / 60.0) / 60.0) *
                                 2 * 3.141592653589793 / 12,
                                 (minutes + sec / 60.0) * 2 * 3.141592653589793 / 60,
                                 sec * 2 * 3.141592653589793 / 60};
        lv_obj_t *hands[] = {hour, minute_hand, second_hand};
        const double radii[] = {58, 95, 97};
        for (unsigned h = 0; h < 3; ++h) {
            const lv_point_precise_t *points = lv_line_get_points(hands[h]);
            unsigned tip = h == 2 ? 1 : 2;
            double dx = points[tip].x - center, dy = points[tip].y - center;
            assert(fabs(dx - scale * radii[h] * sin(angles[h])) <= 0.6);
            assert(fabs(dy + scale * radii[h] * cos(angles[h])) <= 0.6);
            assert(hypot(dx, dy) > scale * radii[h] - 1);
            assert(lv_line_get_point_count(hands[h]) == (h == 2 ? 2 : 6));
        }
        for (unsigned h = 0; h < 2; ++h) {
            assert(lv_line_get_points(outlines[h]) == lv_line_get_points(hands[h]));
            assert(lv_line_get_point_count(outlines[h]) == 6);
            assert(lv_obj_get_style_line_width(hands[h], 0) == 3);
        }
        assert(lv_line_get_points(second_outline) == lv_line_get_points(second_hand));
        assert(lv_line_get_point_count(second_outline) == 2);
        const lv_point_precise_t *second_points = lv_line_get_points(second_hand);
        assert(fabs(second_points[0].x - center + scale * 17 * sin(angles[2])) <= .6);
        assert(fabs(second_points[0].y - center - scale * 17 * cos(angles[2])) <= .6);
        /* All three reference hues reach actual rendered pixels. */
        const uint16_t colors[] = {0x6d7b, 0xfdc3, 0xbea6};
        for (unsigned h = 0; h < 3; ++h) {
            unsigned count = 0;
            for (int pixel = 0; pixel < host.width * host.height; ++pixel)
                count += host.frame[pixel] == colors[h];
            assert(count > 5);
        }
        if (offset == 0) {
            /* Compare the real framebuffer with/without just the underlays.
             * Newly black pixels must border both sides of each colored stroke,
             * including the side facing the transparent polygon interior. */
            size_t bytes = (size_t)host.width * host.height * sizeof(uint16_t);
            uint16_t *without_outline = malloc(bytes);
            assert(without_outline);
            for (unsigned h = 0; h < 2; ++h)
                lv_obj_set_hidden(outlines[h], true);
            lv_obj_set_hidden(second_outline, true);
            lv_obj_set_hidden(hub_outline, true);
            draw();
            memcpy(without_outline, host.frame, bytes);
            for (unsigned h = 0; h < 2; ++h)
                lv_obj_set_hidden(outlines[h], false);
            lv_obj_set_hidden(second_outline, false);
            lv_obj_set_hidden(hub_outline, false);
            draw();
            lv_area_t area;
            lv_obj_get_coords(dial, &area);
            for (unsigned h = 0; h < 3; ++h) {
                const lv_point_precise_t *p = lv_line_get_points(hands[h]);
                double dx = p[1].x - p[0].x, dy = p[1].y - p[0].y;
                double length = hypot(dx, dy);
                unsigned sides[2] = {0, 0}, colored = 0;
                for (int y = 0; y < host.height; ++y)
                    for (int x = 0; x < host.width; ++x) {
                        double rx = x - area.x1 - p[0].x;
                        double ry = y - area.y1 - p[0].y;
                        double along = (rx * dx + ry * dy) / length;
                        double across = (rx * dy - ry * dx) / length;
                        if (along < length * .25 || along > length * .75 ||
                            fabs(across) > 4) continue;
                        size_t pixel = (size_t)y * host.width + x;
                        if (host.frame[pixel] == colors[h]) ++colored;
                        uint16_t a = host.frame[pixel], b = without_outline[pixel];
                        /* One-pixel antialiased black rims blend with the image. */
                        if (a != b && (a >> 11) <= (b >> 11) &&
                            ((a >> 5) & 63) <= ((b >> 5) & 63) &&
                            (a & 31) <= (b & 31)) ++sides[across > 0];
                    }

                printf("outline hand=%u black_sides=%u,%u colored=%u\n",
                       h, sides[0], sides[1], colored);
                fflush(stdout);
                assert(sides[0] > 1 && sides[1] > 1 && colored > 5);
            }
            free(without_outline);
            /* Interior of the long minute outline must reveal the background. */
            int x = host.width / 2;
            int y = host.height / 2 + (int)lround(60 * scale);
            if (lv_obj_get_width(dial) >= 240) {
                assert(host.frame[y * host.width + x] == test_image[y * host.width + x]);
            } else {
                /* On the 172px dial, rounding moves the narrow open center by
                 * a pixel. Require actual untouched interior pixels, not merely
                 * a transparent style property, in its central strip. */
                unsigned clear = 0;
                for (int radial = 30; radial < 85; ++radial)
                    for (int across = -1; across <= 1; ++across) {
                        int py = host.height / 2 + (int)lround(radial * scale);
                        size_t pixel = (size_t)py * host.width + x + across;
                        clear += host.frame[pixel] == test_image[pixel];
                    }
                assert(clear > 1);
            }
        }
        if (offset == 15) {
            /* Isolate only the new seconds underlays on the real framebuffer.
             * The forward arm, counterarm and transparent hub are all covered. */
            size_t bytes = (size_t)host.width * host.height * sizeof(uint16_t);
            uint16_t *without_seconds = malloc(bytes);
            assert(without_seconds);
            lv_obj_set_hidden(second_outline, true);
            lv_obj_set_hidden(hub_outline, true);
            draw();
            memcpy(without_seconds, host.frame, bytes);
            lv_obj_set_hidden(second_outline, false);
            lv_obj_set_hidden(hub_outline, false);
            draw();
            lv_area_t area;
            lv_obj_get_coords(dial, &area);
            const lv_point_precise_t *p = lv_line_get_points(second_hand);
            for (unsigned arm = 0; arm < 2; ++arm) {
                unsigned sides[2] = {0, 0}, colored = 0;
                int first = (int)lround((arm ? -15 : 25) * scale);
                int last = (int)lround((arm ? -10 : 85) * scale);
                for (int radial = first; radial <= last; ++radial)
                    for (int across = -2; across <= 2; ++across) {
                        int x = area.x1 + (int)center + radial;
                        int y = area.y1 + (int)p[0].y + across;
                        size_t pixel = (size_t)y * host.width + x;
                        uint16_t a = host.frame[pixel], b = without_seconds[pixel];
                        colored += a == colors[2];
                        if (a != b && (a >> 11) <= (b >> 11) &&
                            ((a >> 5) & 63) <= ((b >> 5) & 63) &&
                            (a & 31) <= (b & 31)) ++sides[across > 0];
                    }
                printf("seconds arm=%u black_sides=%u,%u colored=%u\n",
                       arm, sides[0], sides[1], colored);
                assert(sides[0] > 0 && sides[1] > 0 && colored > 0);
            }
            for (unsigned end = 0; end < 2; ++end) {
                int x = area.x1 + (int)p[end].x + (end ? 1 : -1);
                int y = area.y1 + (int)p[end].y;
                size_t pixel = (size_t)y * host.width + x;
                assert(host.frame[pixel] != without_seconds[pixel]);
                assert(host.frame[pixel] == 0); /* Rounded black endpoint cap. */
            }
            lv_area_t hub_area;
            lv_obj_get_coords(hub, &hub_area);
            unsigned rim = 0, clear = 0, green = 0;
            for (int y = hub_area.y1 - 1; y <= hub_area.y2 + 1; ++y)
                for (int x = hub_area.x1 - 1; x <= hub_area.x2 + 1; ++x) {
                    size_t pixel = (size_t)y * host.width + x;
                    rim += host.frame[pixel] != without_seconds[pixel];
                    green += host.frame[pixel] == colors[2];
                    if (x > hub_area.x1 + 2 && x < hub_area.x2 - 2 &&
                        y > hub_area.y1 + 2 && y < hub_area.y2 - 2)
                        clear += host.frame[pixel] == test_image[pixel];
                }
            printf("seconds hub rim=%u green=%u clear=%u\n", rim, green, clear);
            assert(rim > 0 && green > 0);
            /* Isolate the ring opening from the unchanged hands behind it. */
            lv_obj_t *behind_hub[] = {hour_outline, hour, minute_outline,
                                     minute_hand, second_outline, second_hand};
            for (unsigned h = 0; h < 6; ++h)
                lv_obj_set_hidden(behind_hub[h], true);
            draw();
            clear = 0;
            for (int y = hub_area.y1 + 2; y <= hub_area.y2 - 2; ++y)
                for (int x = hub_area.x1 + 2; x <= hub_area.x2 - 2; ++x) {
                    size_t pixel = (size_t)y * host.width + x;
                    clear += host.frame[pixel] == test_image[pixel];
                }
            printf("seconds isolated hub clear=%u\n", clear);
            assert(clear > 0);
            for (unsigned h = 0; h < 6; ++h)
                lv_obj_set_hidden(behind_hub[h], false);
            draw();
            free(without_seconds);
            snprintf(name, sizeof(name), "%s_analog_123015", prefix);
            snapshot(&host, dir, name);
        }
    }

    clock.utc_valid = false;
    clock.quality = CLOCK_UNAVAILABLE;
#ifdef KATMED_SURFACE_ALLOC_ACCOUNTING
    lv_obj_t *unavailable_time = lv_obj_get_child(plate, 0);
    surface_fail_next_malloc = true;
    ui_render(&state, &local, CLOCK, &clock);
    assert(!surface_fail_next_malloc && !lv_label_get_text(unavailable_time));
    clock.monotonic_ms += 1000;
#endif
    ui_render(&state, &local, CLOCK, &clock);
#ifdef KATMED_SURFACE_ALLOC_ACCOUNTING
    assert(lv_label_get_text(unavailable_time) &&
           "same unavailable clock state must retry failed text");
#endif
    draw();
    assert(find_label(screen, "--:--") || find_label(screen,"--:\n--"));
    assert(find_label(screen, "Uhrzeit nicht verfügbar"));
    assert(lv_obj_get_style_bg_opa(plate, 0) == LV_OPA_TRANSP);
    assert(lv_obj_get_style_border_width(dial, 0) == 0);
    /* Re-enter with the same unavailable time and persisted analog style:
     * a new view must apply style even when every cached value is unchanged. */
    ui_render(&state, &local, SETTINGS, &clock);
    assert(find_clock_view(screen) == NULL);
    ui_render(&state, &local, CLOCK, &clock);
    clock_obj = find_clock_view(screen);
    plate = lv_obj_get_child(clock_obj, 0);
    dial = lv_obj_get_child(clock_obj, 1);
    assert(lv_obj_get_style_bg_opa(plate, 0) == LV_OPA_TRANSP);
    assert(lv_obj_get_style_border_width(dial, 0) == 0);
    assert(lv_obj_is_hidden(dial));
    snprintf(name, sizeof(name), "%s_clock_unavailable", prefix);
    snapshot(&host, dir, name);
    clock.utc_valid = true;
    clock.quality = CLOCK_HOLDOVER;
    ui_render(&state, &local, CLOCK, &clock);
    draw();
    assert(find_label(screen, "Zeit nicht synchronisiert"));
    snprintf(name, sizeof(name), "%s_clock_holdover", prefix);
    snapshot(&host, dir, name);

    swipe(130, 60, 7100);
    assert(ui_current_view() == BACKGROUND);
    swipe(130, 60, 7300);
    assert(ui_current_view() == SETTINGS);
    ui_render(&state, &local, SETTINGS, &clock);
    report_memory("settings");
    draw();
    snprintf(name, sizeof(name), "%s_settings", prefix);
    snapshot(&host, dir, name);
    lv_obj_t *placeholder = find_label(screen,
                                       "Lade Bilder von URL/Github\nSpäter verfügbar");
    assert(placeholder);
    lv_obj_t *import = lv_obj_get_parent(placeholder);
    assert(lv_obj_has_state(import, LV_STATE_DISABLED));
    int previous = host.submit_calls;
    int old_network = host.network_calls;
    int old_store = host.store_calls;
    lv_obj_send_event(import, LV_EVENT_CLICKED, NULL);
    assert(host.submit_calls == previous && host.network_calls == old_network &&
           host.store_calls == old_store);
    assert(ui_current_view() == SETTINGS);
    click_label(screen, "Rotation");
    const char *angle_names[] = {"0°", "90°", "180°", "270°"};
    for (int i = 0; i < 4; ++i) {
        click_label(screen, angle_names[i]);
        assert(host.last_request.kind == UI_REQUEST_SET_ORIENTATION);
        assert(host.last_request.value.orientation == (Orientation)i);
    }
    settings_parent();click_label(screen,"Diashow / Abspielreienfolge");
    const char *rotation_names[] = {"Aus", "Nach Namen", "Zufall"};
    for (int i = 0; i < 3; ++i) {
        click_label(screen, rotation_names[i]);
        assert(host.last_request.kind == UI_REQUEST_SET_ROTATION_MODE);
        assert(host.last_request.value.rotation == (RotationMode)i);
    }

    settings_parent();
    int before_style = host.submit_calls;
    click_label(screen, "Uhrdesign");
    report_memory("style-dialog");
    draw();
    snprintf(name, sizeof(name), "%s_style_dialog", prefix);
    snapshot(&host, dir, name);
    click_label(screen, "Digital groß");
    assert(host.submit_calls == before_style);
    click_label(screen, "Abbrechen");
    assert(host.submit_calls == before_style && local.clock_style == ANALOG);
    click_label(screen, "Uhrdesign");
    click_label(screen, "Digital mit Datum");
    host.result = UI_SUBMIT_REJECTED;
    click_label(screen, "Speichern");
    assert(host.submit_calls == before_style + 1);
    assert(find_label(screen, "Änderung abgelehnt"));
    assert(local.clock_style == ANALOG);
    host.result = UI_SUBMIT_COMMITTED;
    click_label(screen, "Speichern");
    assert(host.submit_calls == before_style + 2);
    assert(host.last_request.kind == UI_REQUEST_SET_CLOCK_STYLE);
    assert(host.last_request.value.clock_style == DIGITAL_DATE);
    assert(local.clock_style == ANALOG);
    lv_obj_t *saved_feedback = find_label(screen, "Gespeichert");
    lv_obj_t *rebuilt_menu = lv_obj_get_parent(find_label(screen, "Einstellungen"));
    assert(saved_feedback && rebuilt_menu);
    assert(!lv_obj_is_hidden(saved_feedback));
    assert(lv_obj_get_index(saved_feedback) > lv_obj_get_index(rebuilt_menu));
    draw();
    snprintf(name, sizeof(name), "%s_style_saved_feedback", prefix);
    snapshot(&host, dir, name);

    clock.quality = CLOCK_SYNCHRONIZED;
    clock.utc_ms = 1774744200000LL; /* 2026-03-29 01:30 CET. */
    ui_render(&state, &local, SETTINGS, &clock);
    click_label(screen, "Sprachen");
    assert(find_label(screen, "Ostfränkisch"));
    assert(find_label(screen, "tlhIngan Hol"));
    int before_language = host.submit_calls;
    click_label(screen, "Ostfränkisch");
    assert(host.submit_calls == before_language + 1 &&
           host.last_request.kind == UI_REQUEST_SET_LANGUAGE &&
           host.last_request.value.language == KATMED_LANG_BAR);
    click_label(screen, "tlhIngan Hol");
    assert(host.submit_calls == before_language + 2 &&
           host.last_request.kind == UI_REQUEST_SET_LANGUAGE &&
           host.last_request.value.language == KATMED_LANG_TLH_LATN);
    settings_parent();click_label(screen,"Zeiten");
    click_label(screen, "Nächste Fälligkeit HH:MM");
    report_memory("time-keypad");
    click_label(screen, "0");
    click_label(screen, "2");
    /* The HHMM keypad inserts its separator after digit entry. */
    click_label(screen, "3");
    click_label(screen, "0");
    lv_obj_t *skip = find_label_prefix(screen, "02:30 heute nicht vorhanden");
    assert(skip && strstr(lv_label_get_text(skip), "30.03.2026"));
    draw();
    snprintf(name, sizeof(name), "%s_dst_gap_preview", prefix);
    snapshot(&host, dir, name);
    click_label(screen, "Abbrechen");

    /* At midnight, 02:30 remains the regular time but no longer advances to midnight. */
    clock.utc_ms = 1792015199000LL;
    ui_render(&state, &local, SETTINGS, &clock);
    const int before_night_due = host.submit_calls;
    click_label(screen, "Nächste Fälligkeit HH:MM");
    click_label(screen, "0");
    click_label(screen, "2");
    click_label(screen, "3");
    click_label(screen, "0");
    lv_obj_t *night_preview = find_label_prefix(screen, "Wirksam:");
    assert(night_preview && strstr(lv_label_get_text(night_preview), "00:00"));
    clock.utc_ms += 1000;
    clock.monotonic_ms += 1000;
    ui_render(&state, &local, SETTINGS, &clock);
    click_label(screen, "Speichern");
    assert(host.submit_calls == before_night_due &&
           "an effective time change alone requires renewed confirmation");
    night_preview = find_label_prefix(screen, "Wirksam:");
    assert(night_preview && strstr(lv_label_get_text(night_preview), "02:30"));
    click_label(screen, "Abbrechen");

    clock.utc_ms = 1791973799000LL; /* One second before today's 12:30 in Berlin. */
    ui_render(&state, &local, SETTINGS, &clock);
    const int before_due_edit = host.submit_calls;
    click_label(screen, "Nächste Fälligkeit HH:MM");
    assert(host.submit_calls == before_due_edit);
    click_label(screen, "1");
    click_label(screen, "2");
    /* The HHMM keypad inserts its separator after digit entry. */
    click_label(screen, "3");
    click_label(screen, "0");
    lv_obj_t *due_preview = find_label_prefix(screen, "Wirksam:");
    assert(due_preview && strstr(lv_label_get_text(due_preview), "14.10.2026"));
    clock.utc_ms += 1000; /* The previously displayed occurrence is now due. */
    clock.monotonic_ms += 1000;
    ui_render(&state, &local, SETTINGS, &clock);
    click_label(screen, "Speichern");
    assert(host.submit_calls == before_due_edit && "a changed preview requires a second press");
    assert(find_label(screen, "Vorschau veraltet; erneut prüfen"));
    due_preview = find_label_prefix(screen, "Wirksam:");
    assert(due_preview && strstr(lv_label_get_text(due_preview), "15.10.2026"));
    draw();
    snprintf(name, sizeof(name), "%s_hhmm_preview", prefix);
    snapshot(&host, dir, name);
    click_label(screen, "Speichern");
    assert(host.last_request.kind == UI_REQUEST_SET_NEXT_LOCAL_TIME);
    assert(host.last_request.value.local_time.hour == 12);
    assert(host.last_request.value.local_time.minute == 30);
    assert(host.last_request.value.local_time.preview.effective_utc.valid);
    assert(host.submit_calls == before_due_edit + 1);
    puts("A changed regular or effective due time requires a fresh Save press");

    /* Reproject the committed deadline, as Main does after accepting a save. */
    state.deadline.regular_utc = host.last_request.value.local_time.preview.regular_utc;
    state.deadline.effective_utc = host.last_request.value.local_time.preview.effective_utc;
    ui_render(&state, &local, SETTINGS, &clock);
    click_label(screen, "Nächste Fälligkeit HH:MM");
    assert(find_label(screen, "12:30"));
    assert(host.submit_calls == before_due_edit + 1);
    click_label(screen, "Abbrechen");
    click_label(screen, "Status");
    assert(find_label(screen, "Nächster Alarm: 15.10.2026 12:30 CEST"));
    assert(host.submit_calls == before_due_edit + 1);
    click_label(screen, "Zurück");

    state.has_last_confirmation = true;
    state.last_confirmation.utc_valid = true;
    state.last_confirmation.utc_ms = 1791973800000LL;
    state.deadline.effective_utc = (UtcInstant){true, 1792015200000LL};
    state.confirmation_pending_sync = true;
    ui_render(&state, &local, SETTINGS, &clock);
    snprintf(host.network.device_name, sizeof(host.network.device_name), "KatmedESP-002");
    host.network.device_name_assigned = true;
    click_label(screen, "Status");
    report_memory("status");
    lv_obj_t *feedback = find_label(screen, "Gespeichert");
    assert(feedback && lv_obj_is_hidden(feedback));
    assert(find_label_prefix(screen, "Letzte Gabe: 14.10.2026"));
    assert(find_label_prefix(screen, "Nächster Alarm: 15.10.2026"));
    assert(find_label(screen, "Gerätename: KatmedESP-002"));
    assert(find_label(screen, "Bestätigung noch nicht synchronisiert"));
    draw();
    snprintf(name, sizeof(name), "%s_status", prefix);
    snapshot(&host, dir, name);
    lv_obj_t *status_panel = lv_obj_get_parent(find_label_prefix(screen, "Letzte Gabe:"));
    assert(!find_label(status_panel, "Zurück"));
    click_label(screen, "Zurück");
    click_label(screen, "Bilder: Stunden");
    assert(find_label(screen, "Positive Stundenzahl eingeben"));
    local.orientation = (Orientation)((orientation_index + 2) % 4);
    ui_render(&state, &local, SETTINGS, &clock);
    assert(find_label(screen, "Eingabe nach Drehung verworfen"));
    assert(!find_label(screen, "Positive Stundenzahl eingeben"));
    click_label(screen, "Medikamente: Stunden");
    assert(find_label(screen, "Positive Stundenzahl eingeben"));
    int calls_before_invalid = host.submit_calls;
    click_label(screen, "Speichern");
    assert(host.submit_calls == calls_before_invalid);
    click_label(screen, "Abbrechen");

    lv_mem_monitor_t before_cycles, after_cycles;
    swipe(35, 185, 2500);
    cycle_views(screen);
    size_t minimum_free_before=SIZE_MAX,minimum_free_after=SIZE_MAX;
    for (int i = 0; i < 50; ++i) {
        cycle_views(screen);
        lv_mem_monitor(&before_cycles);
        if(before_cycles.free_size<minimum_free_before)
            minimum_free_before=before_cycles.free_size;
    }
    lv_mem_monitor(&before_cycles);
#ifdef KATMED_SURFACE_ALLOC_ACCOUNTING
    size_t requested_count_before, requested_bytes_before;
    surface_live_requests(&requested_count_before, &requested_bytes_before);
    assert(requested_count_before == before_cycles.used_cnt);
#endif
    for (int i = 0; i < 50; ++i) {
        cycle_views(screen);
        lv_mem_monitor(&after_cycles);
        if(after_cycles.free_size<minimum_free_after)
            minimum_free_after=after_cycles.free_size;
    }
    lv_mem_monitor(&after_cycles);
    if (minimum_free_after < minimum_free_before)
        fprintf(stderr, "cycle minimum free before=%zu after=%zu\n",
                minimum_free_before,minimum_free_after);
#ifdef KATMED_SURFACE_ALLOC_ACCOUNTING
    size_t requested_count_after, requested_bytes_after;
    surface_live_requests(&requested_count_after, &requested_bytes_after);
    assert(requested_count_after == after_cycles.used_cnt);
    assert(requested_count_after <= requested_count_before);
    assert(requested_bytes_after <= requested_bytes_before);
#else
    assert(minimum_free_after >= minimum_free_before);
#endif

    /* A direct view switch must free the old menu before creating the clock. */
    ui_render(&state, &local, CLOCK, &clock);
    assert(ui_current_view() == CLOCK && find_clock_view(screen));
    assert(!find_label(screen, "Einstellungen"));
    ui_render(&state, &local, SETTINGS, &clock);
    assert(ui_current_view() == SETTINGS && find_label(screen, "Einstellungen"));
    ui_set_pairing_code("314159");
    assert(find_label(screen, "Web-Code: 314159"));
    ui_render(&state, &local, UI_VIEW_STATUS, &clock);
    assert(find_label(screen, "Web-Code: 314159"));
    ui_clear_pairing_code();
    assert(!find_label(screen, "Web-Code: 314159"));
    ui_set_pairing_code("12345x");
    assert(!find_label_prefix(screen, "Web-Code:"));
    ui_set_pairing_code("271828");
    ui_render(&state, &local, BACKGROUND, &clock);
    ui_render(&state, &local, SETTINGS, &clock);
    assert(find_label(screen, "Web-Code: 271828"));
    ui_clear_pairing_code();
    click_label(screen, "Uhrdesign");
    assert(find_label(screen, "Uhrdesign wählen"));
    ui_render(&state, &local, CLOCK, &clock);
    assert(ui_current_view() == CLOCK && find_clock_view(screen));
    assert(!find_label(screen, "Uhrdesign wählen"));
    ui_render(&state, &local, SETTINGS, &clock);
    assert(find_label(screen, "Einstellungen"));
    const char *hour_values[] = {"1.5", "1,5", "0", "999999999999999999999999",
                                 "1..2"};
    click_label(screen, "Zeiten");
    for (unsigned i = 0; i < 5; ++i) {
        int before = host.submit_calls;
        click_label(screen, "Bilder: Stunden");
        enter_keys(screen, hour_values[i]);
        click_label(screen, "Speichern");
        if (i < 2) {
            assert(host.submit_calls == before + 1);
            assert(host.last_request.value.seconds == 5400);
        } else {
            if (host.submit_calls != before)
                fprintf(stderr, "invalid hours '%s' reached service\n", hour_values[i]);
            assert(host.submit_calls == before);
            click_label(screen, "Abbrechen");
        }
    }
    swipe(35, 185, 31000);
    click_label(screen,"Diashow / Abspielreienfolge");
    lv_obj_t *rotation_matrix = find_matrix_with_first_button(screen, "Aus");assert(rotation_matrix);
    for (uint32_t i = 0; i < 3; ++i)
        assert(lv_buttonmatrix_has_button_ctrl(rotation_matrix, i,
               LV_BUTTONMATRIX_CTRL_CLICK_TRIG | LV_BUTTONMATRIX_CTRL_NO_REPEAT));
    settings_parent();click_label(screen,"Rotation");
    lv_obj_t *angle_matrix = find_matrix_with_first_button(screen, "0°");assert(angle_matrix);
    for (uint32_t i = 0; i < 4; ++i)
        assert(lv_buttonmatrix_has_button_ctrl(angle_matrix, i,
               LV_BUTTONMATRIX_CTRL_CLICK_TRIG | LV_BUTTONMATRIX_CTRL_NO_REPEAT));

    lv_indev_t *pointer = lv_indev_create();
    assert(pointer);
    lv_indev_set_type(pointer, LV_INDEV_TYPE_POINTER);
    lv_indev_set_display(pointer, display);
    lv_indev_set_read_cb(pointer, pointer_read);
    lv_obj_scroll_to_view(angle_matrix, LV_ANIM_OFF);
    lv_obj_update_layout(screen);
    lv_area_t matrix_area;
    lv_obj_get_coords(angle_matrix, &matrix_area);
    pointer_point.x = (matrix_area.x1 + matrix_area.x2) / 2;
    pointer_point.y = matrix_area.y1 + 16;
    assert(pointer_point.x >= 0 && pointer_point.x < host.width);
    assert(pointer_point.y >= 0 && pointer_point.y < host.height);
    int calls_before_pointer = host.submit_calls;
    pointer_down = true;
    lv_indev_read(pointer);
    assert(host.submit_calls == calls_before_pointer);
    lv_tick_inc(1000);
    lv_indev_read(pointer);
    assert(host.submit_calls == calls_before_pointer);
    pointer_down = false;
    lv_indev_read(pointer);
    assert(host.submit_calls == calls_before_pointer + 1);
    assert(host.last_request.kind == UI_REQUEST_SET_ORIENTATION);
    assert(host.last_request.value.orientation == ORIENTATION_0);
    pointer_down = true;
    lv_indev_read(pointer);
    assert(host.submit_calls == calls_before_pointer + 1);
    lv_indev_reset(pointer, NULL);
    pointer_down = false;
    lv_indev_read(pointer);
    assert(host.submit_calls == calls_before_pointer + 1);
    lv_indev_delete(pointer);
    draw();
    report_memory("final");

    settings_parent();
    /* Settings right -> home, then vertical home gesture reuses status. */
    ui_render(&state, &local, SETTINGS, &clock);
    swipe(60, 140, 50000);
    assert(ui_current_view() == BACKGROUND);
    ui_render(&state, &local, BACKGROUND, &clock);
    assert(!find_label(screen, "Einstellungen"));
    ui_touch_sample(true, 100, 180, true, 51000);
    ui_touch_sample(true, 100, 80, true, 51100);
    ui_touch_sample(false, 0, 0, true, 51200);
    ui_render(&state, &local, ui_current_view(), &clock);
    assert(find_label(screen, "Status"));
    assert(find_label(screen, "WLAN: nicht konfiguriert"));
    assert(find_label(screen, "Mesh-Funkkanal: inaktiv"));
    host.network = (UiNetworkStatus){.configured = true, .connected = true};
    clock.monotonic_ms += 1000;
    ui_render(&state, &local, ui_current_view(), &clock);
    assert(find_label(screen, "DNS-IP: unbekannt"));
    assert(find_label(screen, "Zeitserver-IP (letzter lokaler Sync): unbekannt"));
    host.network = (UiNetworkStatus){.configured = true, .connected = true,
        .dns_ip = "192.0.2.53", .sync_server_ip = "203.0.113.1",
        .mesh_active = true, .mesh_channel = 6,
        .mesh_current_count = 2, .mesh_history_count = 3, .mesh_quality = 16,
        .mesh_current_valid = true, .mesh_history_complete = true,
        .station_ip = "192.0.2.10", .gateway = "192.0.2.1", .ap_ip = "192.0.2.129"};
    clock.monotonic_ms += 1000;
    ui_render(&state, &local, ui_current_view(), &clock);
    assert(find_label(screen, "Mesh-Funkkanal: 6"));
    assert(find_label(screen, "IP: 192.0.2.10"));
    assert(find_label(screen, "Gateway: 192.0.2.1"));
    assert(find_label(screen, "AP-IP: 192.0.2.129"));
    assert(find_label(screen, "DNS-IP: 192.0.2.53"));
    assert(find_label(screen, "Zeitserver-IP (letzter lokaler Sync): 203.0.113.1"));
    assert(find_label(screen, "Mesh aktuell (inkl. Gerät): 2"));
    assert(find_label(screen, "Mesh bisher erfasst (ab Einführung): 3"));
    host.network.mesh_quality = 2;
    host.network.mesh_history_complete = false;
    clock.monotonic_ms += 1000;ui_render(&state, &local, ui_current_view(), &clock);
    assert(find_label(screen, "Mesh bisher erfasst (ab Einführung): mindestens 3 (Speicherfehler)"));
    host.network.mesh_quality = 1;
    clock.monotonic_ms += 1000;ui_render(&state, &local, ui_current_view(), &clock);
    assert(find_label(screen, "Mesh bisher erfasst (ab Einführung): mindestens 3 (Speicher voll)"));
    host.network.mesh_quality = 4;
    clock.monotonic_ms += 1000;ui_render(&state, &local, ui_current_view(), &clock);
    assert(find_label(screen, "Mesh aktuell (inkl. Gerät): mindestens 2 (Wiederaufbau)"));
    assert(find_label(screen, "Mesh bisher erfasst (ab Einführung): mindestens 3 (Abgleich)"));
    host.network.mesh_quality = 8;
    clock.monotonic_ms += 1000;ui_render(&state, &local, ui_current_view(), &clock);
    assert(find_label(screen, "Mesh aktuell (inkl. Gerät): mindestens 2 (unvollständig)"));
    host.network.mesh_current_valid = false;
    clock.monotonic_ms += 1000;ui_render(&state, &local, ui_current_view(), &clock);
    assert(find_label(screen, "Mesh aktuell (inkl. Gerät): unbekannt"));
    host.network.mesh_quality = 16;host.network.mesh_current_valid = true;
    host.network.mesh_history_complete = true;
    clock.monotonic_ms += 1000;ui_render(&state, &local, ui_current_view(), &clock);
    lv_obj_t *server_label = find_label(screen, "Zeitserver-IP (letzter lokaler Sync): 203.0.113.1");
    lv_obj_update_layout(screen);
    assert(lv_obj_get_width(server_label) <= host.width - (host.width == 240 ? 100 : 20));
    lv_obj_scroll_to_view(server_label, LV_ANIM_OFF);
    lv_refr_now(display);
    snprintf(name, sizeof(name), "%s-status-servers", prefix);
    snapshot(&host, dir, name);
    /* An unchanged one-second refresh preserves rows, text storage and scroll. */
    status_panel = lv_obj_get_parent(server_label);
    status_row_creations = status_row_deletions = 0;
    lv_obj_add_event_cb(status_panel, status_row_event, LV_EVENT_CHILD_CREATED, NULL);
    lv_obj_add_event_cb(server_label, status_row_event, LV_EVENT_DELETE, NULL);
    int32_t scroll_before = lv_obj_get_scroll_y(status_panel);
    const char *server_text = lv_label_get_text(server_label);
    uint32_t rows_before = lv_obj_get_child_count(status_panel);
    const unsigned status_flushes = host.flush_calls;
    clock.monotonic_ms += 1000;
    ui_render(&state, &local, ui_current_view(), &clock);
    lv_obj_update_layout(screen);
    lv_refr_now(display);
    printf("Status idle refresh: %u panel transfers\n", host.flush_calls - status_flushes);
    fflush(stdout);
    assert(host.flush_calls == status_flushes && "unchanged status must not flush");
    assert(find_label(screen, "Zeitserver-IP (letzter lokaler Sync): 203.0.113.1") == server_label);
    assert(lv_label_get_text(server_label) == server_text);
    assert(lv_obj_get_child_count(status_panel) == rows_before);
    assert(lv_obj_get_scroll_y(status_panel) == scroll_before);
    assert(status_row_creations == 0 && status_row_deletions == 0);
    printf("status_unchanged_refresh rows=%u created=%u deleted=%u scroll=%d\n",
           rows_before, status_row_creations, status_row_deletions, (int)scroll_before);
    host.network.connected = false; /* Even a faulty provider's stale STA strings stay hidden. */
    clock.monotonic_ms += 1000;
    ui_render(&state, &local, ui_current_view(), &clock);
    assert(find_label(screen, "WLAN: getrennt"));
    assert(!find_label(screen, "IP: 192.0.2.10"));
    assert(!find_label(screen, "Gateway: 192.0.2.1"));
    assert(find_label(screen, "Gateway: nicht verfügbar"));
    assert(!find_label(screen, "DNS-IP: 192.0.2.53"));
    assert(!find_label(screen, "Zeitserver-IP (letzter lokaler Sync): 203.0.113.1"));
    assert(find_label(screen, "DNS-IP: unbekannt"));
    assert(find_label(screen, "Zeitserver-IP (letzter lokaler Sync): unbekannt"));
    lv_refr_now(display);
    assert(host.flush_calls > status_flushes);
    host.network.mesh_channel = 0;
    clock.monotonic_ms += 1000;
    ui_render(&state, &local, ui_current_view(), &clock);
    assert(find_label(screen, "Mesh-Funkkanal: unbekannt"));
    host.network.mesh_active = false;
    host.network.mesh_channel = 6; /* Inactive must suppress a stale channel. */
    clock.monotonic_ms += 1000;
    ui_render(&state, &local, ui_current_view(), &clock);
    assert(find_label(screen, "Mesh-Funkkanal: inaktiv"));
    click_label(screen, "Zurück");
    assert(ui_current_view() == BACKGROUND && !find_label(screen, "Status"));
    assert(!find_label(screen, "Einstellungen"));

    /* Physical reset: preparing a tile never confirms, and an unrelated
     * page gesture cannot turn the first contact into a destructive click. */
    services.reset_arm = reset_arm;
    services.reset_cancel = reset_cancel;
    services.reset_prepare = reset_prepare_warning;
    services.reset_confirm = reset_confirm;
    ui_set_services(&services);
    ui_render(&state, &local, SETTINGS, &clock);
    click_label(screen, "Werkseinstellungen zurücksetzen");
    assert(host.reset_arms == 1 && host.reset_confirms == 0);
    assert(find_label_prefix(screen, "Um den Factory Reset durchzuführen"));
    swipe(100, 30, clock.monotonic_ms + 1000);
    assert(ui_current_view() == SETTINGS && host.reset_confirms == 0);
    lv_obj_t *cancel_button = lv_obj_get_parent(find_label(screen, "Abbrechen"));
    lv_obj_send_event(cancel_button, LV_EVENT_PRESSED, NULL);
    lv_obj_send_event(cancel_button, LV_EVENT_CLICKED, NULL);
    assert(host.reset_cancels == 1 && !host.reset_prepared && !host.reset_marker);

    state.alarm_active = true;
    ui_render(&state, &local, SETTINGS, &clock);
    assert(!ui_reset_offer_from_web() && host.reset_arms == 1);
    state.alarm_active = false;
    ui_render(&state, &local, SETTINGS, &clock);
    assert(ui_reset_offer_from_web());
    assert(host.reset_arms == 2 && host.reset_confirms == 0 && host.reset_marker);
    ui_reset_close_remote(); /* EN/REST reboot destroys the old tile. */
    reset_simulate_hardware_boot(&host, true);
    assert(host.reset_warning && !host.reset_marker);
    ui_reset_show_warning();
    lv_obj_t *warning = find_label_prefix(screen, "WARNUNG: Löscht");
    assert(warning);
    char reset_stress[258];
    const char *stress_unit = "Safety warning: stored settings, alarm history and sessions are erased. ";
    for (size_t i = 0; i < sizeof(reset_stress) - 1; ++i)
        reset_stress[i] = stress_unit[i % strlen(stress_unit)];
    reset_stress[sizeof(reset_stress) - 1] = '\0';
    const char *reset_text = getenv("KATMED_TEST_RESET_WARNING");
    if (!reset_text) reset_text = reset_stress;
    assert(*reset_text);
    lv_label_set_text(warning, reset_text);
    lv_obj_t *yes_text = find_label(screen, "Ja, zurücksetzen");
    assert(yes_text);
    const char *translated_yes = getenv("KATMED_TEST_RESET_YES");
    if (translated_yes) lv_label_set_text(yes_text, translated_yes);
    lv_obj_t *no_text = find_label(screen, "Nein");
    assert(no_text);
    const char *translated_no = getenv("KATMED_TEST_RESET_NO");
    if (translated_no) lv_label_set_text(no_text, translated_no);
    lv_obj_update_layout(screen);
    lv_obj_t *yes = lv_obj_get_parent(yes_text);
    lv_obj_t *no = lv_obj_get_parent(no_text);
    lv_obj_t *warning_view = lv_obj_get_parent(warning);
    lv_area_t warning_area, warning_view_area, yes_area, yes_text_area,
              no_area, no_text_area, dialog_area;
    lv_obj_get_coords(warning, &warning_area);
    lv_obj_get_coords(warning_view, &warning_view_area);
    lv_obj_get_coords(yes, &yes_area);
    lv_obj_get_coords(yes_text, &yes_text_area);
    lv_obj_get_coords(no, &no_area);
    lv_obj_get_coords(no_text, &no_text_area);
    lv_obj_get_coords(lv_obj_get_parent(no), &dialog_area);
    assert(lv_obj_is_scrollable(warning_view));
    assert(!lv_obj_is_scrollable(lv_obj_get_parent(no)));
    assert(yes_area.x2 > yes_area.x1 && yes_area.y2 > yes_area.y1);
    assert(no_area.x2 > no_area.x1 && no_area.y2 > no_area.y1);
    assert(yes_text_area.x1 >= yes_area.x1 && yes_text_area.x2 <= yes_area.x2 &&
           yes_text_area.y1 >= yes_area.y1 && yes_text_area.y2 <= yes_area.y2);
    assert(no_text_area.x1 >= no_area.x1 && no_text_area.x2 <= no_area.x2 &&
           no_text_area.y1 >= no_area.y1 && no_text_area.y2 <= no_area.y2);
    assert(lv_obj_get_width(yes) * 10 == lv_obj_get_width(no) * 7);
    assert(lv_obj_get_height(yes) * 10 == lv_obj_get_height(no) * 7);
    assert(warning_view_area.y1 >= dialog_area.y1 &&
           warning_view_area.y2 < yes_area.y1 &&
           yes_area.y2 < no_area.y1 && no_area.y2 < dialog_area.y2);
    int32_t scroll_needed = lv_obj_get_scroll_bottom(warning_view);
    if (warning_area.y2 > warning_view_area.y2)
        assert(scroll_needed > 0);
    lv_refr_now(display);
    snprintf(name, sizeof(name), "%s-reset-warning-top", prefix);
    snapshot(&host, dir, name);
    lv_indev_t *reset_pointer = NULL;
    if (scroll_needed > 16) {
        reset_pointer = lv_indev_create();
        assert(reset_pointer);
        lv_indev_set_type(reset_pointer, LV_INDEV_TYPE_POINTER);
        lv_indev_set_display(reset_pointer, display);
        lv_indev_set_read_cb(reset_pointer, pointer_read);
        pointer_point.x = (warning_view_area.x1 + warning_view_area.x2) / 2;
        pointer_point.y = warning_view_area.y2 - 10;
        pointer_down = true;
        lv_indev_read(reset_pointer);
        lv_tick_inc(80);
        pointer_point.y = warning_view_area.y1 + 10;
        lv_indev_read(reset_pointer);
        pointer_down = false;
        lv_indev_read(reset_pointer);
        assert(lv_obj_get_scroll_y(warning_view) > 0);
        /* Finish pending invalidations before deleting this input device. */
    }
    lv_obj_scroll_to_y(warning_view, 10000, LV_ANIM_OFF);
    lv_obj_update_layout(screen);
    lv_obj_get_coords(warning, &warning_area);
    assert(lv_obj_get_scroll_bottom(warning_view) <= 0);
    assert(warning_area.y2 <= warning_view_area.y2);
    lv_area_t scrolled_no_area;
    lv_obj_get_coords(no, &scrolled_no_area);
    assert(scrolled_no_area.y1 == no_area.y1 && scrolled_no_area.y2 == no_area.y2);
    assert(host.reset_confirms == 0);
    lv_refr_now(display);
    snprintf(name, sizeof(name), "%s-reset-warning-bottom", prefix);
    snapshot(&host, dir, name);
    fprintf(stderr, "reset-long geometry %dx%d: text=%zu scroll=%ld view=%d..%d yes=%d..%d no=%d..%d buttons=%dx%d/%dx%d dialog bottom=%d\n",
            host.width, host.height, strlen(reset_text), (long)scroll_needed,
            warning_view_area.y1, warning_view_area.y2, yes_area.y1, yes_area.y2,
            no_area.y1, no_area.y2, lv_obj_get_width(yes), lv_obj_get_height(yes),
            lv_obj_get_width(no), lv_obj_get_height(no), dialog_area.y2);
    assert(lv_obj_get_width(yes) * 10 == lv_obj_get_width(no) * 7);
    assert(lv_obj_get_height(yes) * 10 == lv_obj_get_height(no) * 7);
    assert(lv_obj_has_state(no, LV_STATE_FOCUSED));
    lv_obj_send_event(yes, LV_EVENT_CLICKED, NULL);
    assert(host.reset_confirms == 0); /* No touch-through into Ja. */
    char cancelled_token[33];
    memcpy(cancelled_token, host.reset_confirmation.token, sizeof(cancelled_token));
    pointer_click(display, no);
    assert(host.reset_confirms == 0 && !host.reset_warning &&
           !host.reset_confirmation.valid);
    assert(reset_confirm(&host, cancelled_token, 32) == 1);

    assert(ui_reset_offer_from_web());
    ui_reset_close_remote();
    reset_simulate_hardware_boot(&host, false); /* Unknown reset cause: no prompt. */
    assert(!host.reset_warning && !host.reset_marker);
    reset_simulate_hardware_boot(&host, true); /* A discarded marker cannot return. */
    assert(!host.reset_warning);
    ui_reset_show_warning();
    assert(!find_label(screen, "Ja, zurücksetzen"));

    assert(ui_reset_offer_from_web());
    ui_reset_close_remote();
    reset_simulate_hardware_boot(&host, true); /* Includes power restoration. */
    assert(host.reset_warning && !host.reset_marker);
    ui_reset_show_warning();
    char accepted_token[33];
    memcpy(accepted_token, host.reset_confirmation.token, sizeof(accepted_token));
    yes = lv_obj_get_parent(find_label(screen, "Ja, zurücksetzen"));
    pointer_click(display, yes);
    assert(host.reset_confirms == 1 && !host.reset_warning &&
           !host.reset_confirmation.valid);
    assert(reset_confirm(&host, accepted_token, 32) == 1);

    /* A boot alarm may be active when the one-boot warning appears. Its
     * gesture path stays blocked, while the warning's Nein remains usable. */
    state.alarm_active = true;
    state.start_reason = START_BOOT;
    clock.monotonic_ms += 1000;
    ui_render(&state, &local, ui_current_view(), &clock);
    host.reset_marker = true;
    reset_simulate_hardware_boot(&host, true);
    ui_reset_show_warning();
    assert(ui_lvgl_touch_allowed(true, host.width / 2, host.height / 2,
                                 true, clock.monotonic_ms));
    assert(ui_lvgl_touch_allowed(false, host.width / 2, host.height / 2,
                                 true, clock.monotonic_ms + 30));
    no = lv_obj_get_parent(find_label(screen, "Nein"));
    lv_obj_send_event(no, LV_EVENT_PRESSED, NULL);
    lv_obj_send_event(no, LV_EVENT_CLICKED, NULL);
    assert(host.reset_confirms == 1 && !host.reset_warning);

    /* A real dose reminder can replace the boot notice without leaving ALARM. */
    ui_touch_sample(false, host.width / 2, host.height / 2, true, clock.monotonic_ms);
    const int before_reset_alarm = host.submit_calls;
    host.reset_marker = true;
    reset_simulate_hardware_boot(&host, true);
    ui_reset_show_warning();
    yes = lv_obj_get_parent(find_label(screen, "Ja, zurücksetzen"));
    lv_obj_send_event(yes, LV_EVENT_PRESSED, NULL);
    assert(ui_current_view() == ALARM && host.reset_warning && host.reset_confirmation.valid);
    state.start_reason = START_CONFIRMATION;
    clock.monotonic_ms += 1000;
    ui_render(&state, &local, ui_current_view(), &clock);
    assert(!find_label(screen, "Ja, zurücksetzen") && "a due alarm must dismiss the boot reset warning");
    assert(ui_current_view() == ALARM && !host.reset_warning && !host.reset_confirmation.valid);
    assert(host.reset_confirms == 1);
    ui_touch_sample(true, host.width / 2, host.height / 2, true, clock.monotonic_ms + 25);
    ui_touch_sample(false, host.width / 2, host.height / 2, true, clock.monotonic_ms + 85);
    assert(host.submit_calls == before_reset_alarm && "a held reset contact cannot confirm the alarm");
    ui_touch_sample(true, host.width / 2, host.height / 2, true, clock.monotonic_ms + 110);
    ui_touch_sample(false, host.width / 2, host.height / 2, true, clock.monotonic_ms + 170);
    assert(host.submit_calls == before_reset_alarm + 1 && host.last_request.kind == UI_REQUEST_CONFIRM);
    puts("A due alarm replaces the boot reset warning and requires a fresh touch");

    /* Real LVGL glyph lookup and framebuffer snapshots for non-Latin copy. */
    lv_font_glyph_dsc_t glyph = {0};
    const uint32_t codepoint[] = {0x0627, 0x0651, 0xfe8d, 0x6307, 0x7d0b, 0x7eb9, 0x836f, 0x85ac,
                                  0x0109, 0x011d, 0x0135, 0x015c, 0x015d,
                                  0x0406, 0x0454, 0x0456, 0x0457};
    for (unsigned font_index = 0; font_index < 2; ++font_index) {
        const lv_font_t *font = font_index ? &katmed_font_14 : &katmed_font_12;
        for (unsigned i = 0; i < sizeof(codepoint) / sizeof(codepoint[0]); ++i) {
            assert(lv_font_get_glyph_dsc(font, &glyph, codepoint[i], 0) && !glyph.is_placeholder);
            /* Arabic shadda is a combining mark and may have no advance. */
            assert((glyph.adv_w > 0 || codepoint[i] == 0x0651) && glyph.box_w > 0 && glyph.box_h > 0);
            lv_draw_buf_t *bitmap = lv_draw_buf_create(glyph.box_w, glyph.box_h,
                                                        LV_COLOR_FORMAT_A8, 0);
            assert(bitmap && lv_font_get_glyph_bitmap(&glyph, bitmap));
            bool drawn = false;
            for (uint32_t byte = 0; byte < bitmap->data_size; ++byte)
                if (((const uint8_t *)bitmap->data)[byte]) { drawn = true; break; }
            assert(drawn);
            lv_font_glyph_release_draw_data(&glyph);
            lv_draw_buf_destroy(bitmap);
        }
    }
    assert(lv_font_get_glyph_dsc(&katmed_font_30, &glyph, '-', 0));
    assert(lv_font_get_glyph_dsc(&katmed_font_30, &glyph, '/', 0));
    state.alarm_active = false;
    for (unsigned i = 0; i < 3; ++i) {
        const uint8_t languages[] = {KATMED_LANG_AR, KATMED_LANG_ZH_HANS, KATMED_LANG_JA};
        const char *suffix[] = {"arabic", "chinese", "japanese"};
        katmed_i18n_select(languages[i]);
        clock.monotonic_ms += 1000;
        ui_render(&state, &local, SETTINGS, &clock);
        ui_render(&state, &local, SETTINGS, &clock);
        assert(ui_current_view() == SETTINGS);
        const char *title = katmed_i18n_text("Einstellungen");
        char shaped[128];
        if (languages[i] == KATMED_LANG_AR) {
            assert(lv_text_ap_strlen(title) < sizeof(shaped));
            lv_text_ap_proc(title, shaped);
            title = shaped;
        }
        lv_obj_t *translated = find_label(screen, title);
        if (!translated) translated = find_label(screen, katmed_i18n_text("Sprache"));
        assert(translated);
        lv_obj_scroll_to_view(translated, LV_ANIM_OFF);
        lv_obj_update_layout(screen);
        report_memory(suffix[i]);
        lv_refr_now(display);
        snprintf(name, sizeof(name), "%s-i18n-%s", prefix, suffix[i]);
        snapshot(&host, dir, name);
        if (languages[i] == KATMED_LANG_AR) {
            ui_render(&state, &local, UI_VIEW_STATUS, &clock);
            lv_refr_now(display);
            const unsigned idle_flushes = host.flush_calls;
            const unsigned idle_network_reads = host.network_reads;
            clock.monotonic_ms += 1000;
            ui_render(&state, &local, UI_VIEW_STATUS, &clock);
            lv_refr_now(display);
            printf("Arabic status idle refresh: %u panel transfers\n", host.flush_calls - idle_flushes);
            fflush(stdout);
            assert(host.flush_calls == idle_flushes && "unchanged Arabic status must not flush");
            assert(host.network_reads == idle_network_reads + 1 &&
                   "status refresh must read network interfaces only once");
        }
    }
    katmed_i18n_select(KATMED_LANG_EN);
    clock.monotonic_ms+=1000;ui_render(&state,&local,SETTINGS,&clock);
    click_label(screen,"Configure night mode");
    for(uint8_t language=0;language<KATMED_LANGUAGE_COUNT;++language){
        katmed_i18n_select(language);clock.monotonic_ms+=1000;
        ui_render(&state,&local,SETTINGS,&clock);
        const char *copy=katmed_i18n_text("Setze Nachtmodus global auf allen Geräten im Mesh");
        char shaped_copy[512];
        if(language==KATMED_LANG_AR){
            assert(lv_text_ap_strlen(copy)<sizeof(shaped_copy));lv_text_ap_proc(copy,shaped_copy);copy=shaped_copy;
        }
        assert(find_label(screen,copy));
        lv_obj_update_layout(screen);lv_refr_now(display);
    }
    puts("night actual LVGL page: all12 locales render within the unchanged pool");
    settings_parent();
    katmed_i18n_select(KATMED_LANG_FR);
    clock.monotonic_ms += 1000;
    /* This is an isolated typography fixture, not a second settings overlay.
     * The actual physical-reset dialog/confirmation is exercised above. */
    ui_render(&state, &local, CLOCK, &clock);
    lv_obj_t *long_dialog = lv_obj_create(screen);
    lv_obj_set_size(long_dialog, host.width - 16, host.height - 16);
    lv_obj_center(long_dialog);
    lv_obj_t *long_label = lv_label_create(long_dialog);
    lv_obj_set_width(long_label, host.width - 40);
    lv_obj_set_style_text_font(long_label, &katmed_font_12, 0);
    lv_label_set_text(long_label, katmed_i18n_text(
        "WARNUNG: Löscht WLAN, Laufzeittexte, Mesh, Alarm/Verlauf, Webzugang, Zertifikate/ACME, Uploads und Cache. Firmware und Standardbilder bleiben. In einem privaten Build bleiben einkompilierte private Vorgaben erhalten."));
    lv_obj_update_layout(screen);
    assert(lv_obj_get_height(long_label) > 60);
    lv_refr_now(display);
    snprintf(name, sizeof(name), "%s-i18n-long-french", prefix);
    snapshot(&host, dir, name);
    lv_obj_delete(long_dialog);
    katmed_i18n_select(KATMED_LANG_EN);
    local.clock_style = DIGITAL_DATE;
    clock.monotonic_ms += 1000;
    ui_render(&state, &local, CLOCK, &clock);
    assert(find_label(screen, "Image not available") &&
           "UI must localize the image fallback before adapter presentation");
    LocalDateTime date_parts = {0};
    assert(app_berlin_local_time(clock.utc_ms, &date_parts) == APP_OK);
    char localized_date[16];
    katmed_i18n_format_date(localized_date, sizeof(localized_date),
                             (unsigned)date_parts.year, date_parts.month, date_parts.day);
    char visible_date[18];
    if (host.width == 172)
        snprintf(visible_date, sizeof(visible_date), "%.5s\n%s", localized_date,
                 localized_date + 5);
    else
        snprintf(visible_date, sizeof(visible_date), "%s", localized_date);
    assert(find_label(screen, visible_date));
    lv_refr_now(display);
    snprintf(name, sizeof(name), "%s-i18n-english-date", prefix);
    snapshot(&host, dir, name);
    katmed_i18n_format_date(localized_date, sizeof(localized_date), 2026, 10, 20);
    assert(strcmp(localized_date, "2026-10-20") == 0);
    katmed_i18n_select(KATMED_LANG_FR);
    katmed_i18n_format_date(localized_date, sizeof(localized_date), 2026, 10, 20);
    assert(strcmp(localized_date, "20/10/2026") == 0);
    katmed_i18n_select(KATMED_LANG_DE);
    katmed_i18n_format_date(localized_date, sizeof(localized_date), 2026, 10, 20);
    assert(strcmp(localized_date, "20.10.2026") == 0);
    katmed_i18n_select(KATMED_LANG_EN);

    if (reset_pointer) lv_indev_delete(reset_pointer);
    lv_display_delete(display);
    lv_deinit();
    free(draw_buffer);
    free(host.frame);
    printf("layout=%dx%d orientation=%d touch/store=%d network=%d artifacts=21\n",
           host.width, host.height, orientation_index * 90,
           host.store_calls, host.network_calls);
    return 0;
}
