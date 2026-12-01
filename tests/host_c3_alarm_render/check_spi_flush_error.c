/* Compile the pinned, prepared port's real LVGL9 partial-flush and IO
 * completion functions, inserted by check_spi_flush_error.py. */
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define LVGL_PORT_PPA 0
#define LVGL_PORT_HANDLE_FLUSH_READY 1
#define LV_DISPLAY_ROTATION_0 0
#define LV_DISPLAY_ROTATION_90 1
#define LV_DISPLAY_ROTATION_180 2
#define LV_DISPLAY_ROTATION_270 3
#define LVGL_PORT_DISP_TYPE_OTHER 0
#define LVGL_PORT_DISP_TYPE_RGB 1
#define LVGL_PORT_DISP_TYPE_DSI 2
#define ESP_OK 0
#define DRAW_ERROR 5
#define DRAIN_ERROR 7

typedef int esp_err_t;
typedef int lv_color_format_t;
typedef struct { int x1, y1, x2, y2; } lv_area_t;
typedef struct Display lv_display_t;
typedef struct Display lv_obj_t;
typedef int lv_result_t;
typedef int lv_event_code_t;
#define LV_RESULT_OK 1
typedef struct Io *esp_lcd_panel_io_handle_t;
typedef struct Panel *esp_lcd_panel_handle_t;
typedef struct { int unused; } esp_lcd_panel_io_event_data_t;
typedef struct { unsigned char unused; } lv_color_t;
typedef void *SemaphoreHandle_t;
typedef void (*lvgl_port_rounder_cb_t)(lv_area_t *);
typedef int lvgl_port_disp_type_t;
typedef struct { bool swap_xy, mirror_x, mirror_y; } lvgl_port_rotation_cfg_t;

typedef int lv_display_rotation_t;
/* INSERT PREPARED PORT CONTEXT */

struct Display { lvgl_port_display_ctx_t *driver_data; int ready, flushing, width, height; bool rendering; };
typedef struct { void *user_data; void *param; int code; } lv_event_t;
#define LV_EVENT_REFR_START 1
#define LV_EVENT_REFR_REQUEST 2
#define LVGL_PORT_EVENT_DISPLAY 1
static unsigned retry_invalidations, retry_requests;
static lv_area_t retry_invalidated_area;
static void *lv_event_get_user_data(lv_event_t *event) { return event->user_data; }
static void *lv_event_get_param(lv_event_t *event) { return event->param; }
static lv_event_code_t lv_event_get_code(lv_event_t *event) { return event->code; }
static void lvgl_port_task_wake(int event, void *data) { (void)event; (void)data; }
static lv_obj_t *lv_display_get_screen_active(lv_display_t *drv) { return drv; }
static lv_result_t lv_display_send_event(lv_display_t *drv, lv_event_code_t code, void *param)
{ (void)drv; (void)param; assert(code == LV_EVENT_REFR_REQUEST); ++retry_requests; return LV_RESULT_OK; }
static lv_result_t lv_obj_invalidate_area(const lv_obj_t *screen, const lv_area_t *area);
struct Io { int pending, drains, callbacks, probe_callbacks, drain_error; };
struct Panel { struct Io *io; };
static struct Io io;
static struct Panel panel = {&io};
static struct Display display;
static lvgl_port_display_ctx_t context;
static uint8_t pixels[38400];
static const char *TAG = "LVGL";
static int mode, start_y, rows, draw_error_logs, drain_error_logs;
static lv_result_t lv_obj_invalidate_area(const lv_obj_t *screen, const lv_area_t *area)
{
    assert(screen == &display && !display.rendering && !display.flushing && io.pending == 0);
    ++retry_invalidations;
    retry_invalidated_area = *area;
    return LV_RESULT_OK;
}

enum { DEFERRED, EARLY, REJECT, REJECT_SPLIT, DRAIN_FAIL, SPLIT_OK };

#ifdef KATMED_TEST_REAL_ALARM_PROBE
static bool unexpected_ready;
#endif

static void lv_disp_flush_ready(lv_display_t *drv)
{
#ifdef KATMED_TEST_REAL_ALARM_PROBE
    if (!unexpected_ready)
#endif
    assert(drv == &display && drv->flushing && io.pending == 0);
    ++drv->ready;
    drv->flushing = 0;
}

static const char *esp_err_to_name(esp_err_t err)
{
    return err == DRAW_ERROR ? "DRAW_ERROR" : "DRAIN_ERROR";
}

static void log_error(const char *tag, const char *format, const char *reason)
{
    assert(tag == TAG);
    if (strstr(format, "draw failed")) {
        assert(!strcmp(reason, "DRAW_ERROR"));
        ++draw_error_logs;
    } else {
        assert(strstr(format, "drain failed") && !strcmp(reason, "DRAIN_ERROR"));
        ++drain_error_logs;
    }
}
#define ESP_LOGE(tag, format, reason) log_error(tag, format, reason)

static lvgl_port_display_ctx_t *lv_display_get_driver_data(lv_display_t *drv) { return drv->driver_data; }
static int lv_area_get_width(const lv_area_t *a) { return a->x2 - a->x1 + 1; }
static int lv_area_get_height(const lv_area_t *a) { return a->y2 - a->y1 + 1; }
static size_t lv_area_get_size(const lv_area_t *a) { return (size_t)lv_area_get_width(a) * lv_area_get_height(a); }
static int lv_display_get_horizontal_resolution(lv_display_t *drv) { return drv->width; }
static int lv_display_get_vertical_resolution(lv_display_t *drv) { return drv->height; }
static lv_color_format_t lv_display_get_color_format(lv_display_t *drv) { (void)drv; return 0; }
static uint32_t lv_draw_buf_width_to_stride(int width, lv_color_format_t format) { (void)format; return (uint32_t)width * 2; }
static void lv_draw_sw_rotate(const void *a, void *b, int c, int d, int e, int f, int g, int h)
{ (void)a; (void)b; (void)c; (void)d; (void)e; (void)f; (void)g; (void)h; assert(0); }
static void lvgl_port_rotate_area(lv_display_t *drv, lv_area_t *area) { (void)drv; (void)area; assert(0); }
static void lv_draw_sw_rgb565_swap(void *data, size_t count) { (void)data; (void)count; assert(0); }
static void _lvgl_port_transform_monochrome(lv_display_t *drv, const lv_area_t *area, uint8_t **data)
{ (void)drv; (void)area; (void)data; assert(0); }
static int lv_disp_flush_is_last(lv_display_t *drv) { (void)drv; return 1; }
static int lv_disp_get_hor_res(lv_display_t *drv) { return drv->width; }
static int lv_disp_get_ver_res(lv_display_t *drv) { return drv->height; }
static void xSemaphoreTake(SemaphoreHandle_t sem, int delay) { (void)sem; (void)delay; assert(0); }
#define portMAX_DELAY 0

static bool lvgl_port_flush_io_ready_callback(esp_lcd_panel_io_handle_t panel_io,
        esp_lcd_panel_io_event_data_t *edata, void *user_ctx);

static esp_err_t esp_lcd_panel_draw_bitmap(esp_lcd_panel_handle_t handle, int x1, int y1,
                                           int x2, int y2, const void *data)
{
    assert(handle == &panel && handle->io == &io && data == pixels);
    assert(x1 == 0 && y1 == start_y && x2 == display.width && y2 == start_y + rows);
    if (mode == REJECT) return DRAW_ERROR;
    io.pending = mode == REJECT_SPLIT || mode == SPLIT_OK ? 2 : 1;
    if (mode == REJECT_SPLIT || mode == DRAIN_FAIL) return DRAW_ERROR;
    if (mode == EARLY) {
        io.pending = 0;
        ++io.callbacks;
        assert(!lvgl_port_flush_io_ready_callback(&io, NULL, &display));
    }
    return ESP_OK;
}

static esp_err_t esp_lcd_panel_io_tx_param(esp_lcd_panel_io_handle_t handle,
                                           int command, const void *data, size_t size)
{
    assert(handle == &io && command == -1 && data == NULL && size == 0);
    ++io.drains;
    if (io.drain_error) return DRAIN_ERROR;
    io.pending = 0;
    return ESP_OK;
}

#ifdef KATMED_TEST_REAL_ALARM_PROBE
/* All host calls run on one thread. Check balanced, non-nested lock use. */
typedef bool portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED false
#define portENTER_CRITICAL(mux) do { assert(!*(mux)); *(mux) = true; } while (0)
#define portEXIT_CRITICAL(mux) do { assert(*(mux)); *(mux) = false; } while (0)
#define portENTER_CRITICAL_ISR(mux) portENTER_CRITICAL(mux)
#define portEXIT_CRITICAL_ISR(mux) portEXIT_CRITICAL(mux)
#define IRAM_ATTR
#include "esp_lvgl_port_c3_alarm_probe.c"
#elif defined(KATMED_C3_ALARM_DIAG) && KATMED_C3_ALARM_DIAG
static esp_err_t lvgl_port_c3_alarm_probe_draw(lv_display_t *drv, esp_lcd_panel_io_handle_t handle,
    esp_lcd_panel_handle_t panel_handle, int x1, int y1, int x2, int y2,
    uint8_t *data, bool swap_bytes, bool orientation_zero)
{
    assert(drv == &display && handle == context.io_handle && !swap_bytes && orientation_zero);
    return esp_lcd_panel_draw_bitmap(panel_handle, x1, y1, x2, y2, data);
}
static void lvgl_port_c3_alarm_probe_color_done(lv_display_t *drv, esp_lcd_panel_io_handle_t handle)
{ assert(drv == &display && handle == &io); ++io.probe_callbacks; }
static void lvgl_port_c3_alarm_probe_drain_done(lv_display_t *drv, esp_lcd_panel_io_handle_t handle)
{ assert(drv == &display && handle == &io && handle->pending == 0); }
#endif

/* INSERT PREPARED PORT FUNCTIONS */

#ifdef KATMED_TEST_REAL_ALARM_PROBE
#include "check_alarm_probe_cases.h"
#else

static void one_case(int selected, int width)
{
    memset(&io, 0, sizeof(io));
    memset(&display, 0, sizeof(display));
    memset(&context, 0, sizeof(context));
    mode = selected;
    rows = selected == REJECT_SPLIT || selected == SPLIT_OK ? 80 : (width == 240 ? 8 : 16);
    draw_error_logs = drain_error_logs = 0;
    io.drain_error = selected == DRAIN_FAIL;
    context.disp_type = LVGL_PORT_DISP_TYPE_OTHER;
    context.io_handle = &io;
    context.panel_handle = &panel;
    context.flags.spi_flush_recovery = 1;
    context.current_rotation = LV_DISPLAY_ROTATION_0;
    display.driver_data = &context;
    display.width = width;
    display.height = 320;
    display.flushing = 1;
    const lv_area_t area = {0, 0, width - 1, rows - 1};
    if (selected == REJECT || selected == REJECT_SPLIT) {
        context.retry_pending = true;
        context.retry_area = selected == REJECT ? (lv_area_t){10, -4, width + 5, rows - 2}
                                               : (lv_area_t){-4, 10, width - 2, rows + 5};
    }
    lvgl_port_flush_callback(&display, &area, pixels);
    if (selected == REJECT) {
        const lv_area_t merged = {0, -4, width + 5, rows - 1};
        assert(!memcmp(&context.retry_area, &merged, sizeof(merged)));
    } else if (selected == REJECT_SPLIT) {
        const lv_area_t merged = {-4, 0, width - 1, rows + 5};
        assert(!memcmp(&context.retry_area, &merged, sizeof(merged)));
    }
    const bool failed = selected == REJECT || selected == REJECT_SPLIT || selected == DRAIN_FAIL;
    /* Ownership is the primary regression: an old port returns without
     * flush_ready on a rejected final segment. */
    assert(display.ready == (int)(selected == EARLY || selected == REJECT || selected == REJECT_SPLIT));
    assert(io.drains == (int)failed);
    assert(draw_error_logs == (int)failed);
    assert(context.retry_pending == (failed && selected != DRAIN_FAIL));
    assert(drain_error_logs == (int)(selected == DRAIN_FAIL));
#if defined(KATMED_C3_ALARM_DIAG) && KATMED_C3_ALARM_DIAG
    assert(io.probe_callbacks == (int)(selected == EARLY));
#else
    assert(io.probe_callbacks == 0);
#endif
    if (selected == DEFERRED || selected == SPLIT_OK) {
        assert(io.pending == (selected == SPLIT_OK ? 2 : 1) && display.flushing);
        io.pending = 0; /* The pinned SPI IO calls back only for the final accepted segment. */
        ++io.callbacks;
        assert(!lvgl_port_flush_io_ready_callback(&io, NULL, &display));
        assert(display.ready == 1 && io.drains == 0);
#if defined(KATMED_C3_ALARM_DIAG) && KATMED_C3_ALARM_DIAG
        assert(io.probe_callbacks == 1);
#endif
    }
    if (selected == DRAIN_FAIL) assert(io.pending == 1 && display.flushing && display.ready == 0);
    if (failed) assert(io.callbacks == 0);
    if (selected == REJECT_SPLIT) assert(io.pending == 0);
}

static void non_spi_case(int type, bool marked, bool has_io)
{
    memset(&io, 0, sizeof(io));
    memset(&display, 0, sizeof(display));
    memset(&context, 0, sizeof(context));
    mode = REJECT;
    rows = 8;
    draw_error_logs = drain_error_logs = 0;
    context.disp_type = type;
    context.io_handle = has_io ? &io : NULL;
    context.panel_handle = &panel;
    context.flags.spi_flush_recovery = marked;
    display.driver_data = &context;
    display.width = 240;
    display.height = 240;
    display.flushing = 1;
    const lv_area_t area = {0, 0, 239, 7};
    lvgl_port_flush_callback(&display, &area, pixels);
    /* RGB's existing synchronous completion is exactly once. Partial DSI
     * and unmarked OTHER keep their previous callback/unfinished behavior. */
    assert(display.ready == (type == LVGL_PORT_DISP_TYPE_RGB));
    assert(display.flushing == (type != LVGL_PORT_DISP_TYPE_RGB));
    assert(io.drains == 0 && io.callbacks == 0 && io.pending == 0);
    assert(draw_error_logs == 0 && drain_error_logs == 0);
    assert(!context.retry_pending);
}

static int lost_clear_retry(void)
{
    memset(&io, 0, sizeof(io)); memset(&display, 0, sizeof(display));
    memset(&context, 0, sizeof(context)); memset(pixels, 0, sizeof(pixels));
    retry_invalidations = retry_requests = 0;
    context.disp_type = LVGL_PORT_DISP_TYPE_OTHER;
    context.io_handle = &io; context.panel_handle = &panel;
    context.flags.spi_flush_recovery = 1;
    context.disp_drv = &display;
    display.driver_data = &context; display.width = display.height = 240;
    start_y = 80; rows = 8; mode = REJECT;
    const lv_area_t area = {0, 80, 239, 87};
    bool old_panel_band_present = true;
    for (unsigned attempt = 0; attempt < 2; ++attempt) {
        display.flushing = 1; display.rendering = true;
        lvgl_port_flush_callback(&display, &area, pixels);
        assert(!display.flushing && io.pending == 0 && io.drains == (int)attempt + 1);
        assert(retry_requests == attempt + 1);
        assert(retry_invalidations == attempt && old_panel_band_present);
        display.rendering = false;
        lv_event_t next_refresh = {.user_data = &context, .code = LV_EVENT_REFR_START};
        lvgl_port_display_invalidate_callback(&next_refresh);
        if (retry_invalidations != attempt + 1) {
            puts("lost_clear: drained_buffer_safe=1 panel_old_band=1 exact_retry_requested=0");
            return 1;
        }
        assert(!memcmp(&retry_invalidated_area, &area, sizeof(area)));
    }
    /* The existing owner presents only the requested rectangle again. The
     * fake transport accepts it; its final completion releases the same DMA. */
    mode = DEFERRED; display.flushing = 1; display.rendering = true;
    lvgl_port_flush_callback(&display, &retry_invalidated_area, pixels);
    assert(io.pending == 1 && display.flushing && retry_invalidations == 2);
    io.pending = 0; old_panel_band_present = false;
    lvgl_port_flush_io_ready_callback(&io, NULL, &display);
    display.rendering = false;
    lv_event_t after_success = {.user_data = &context, .code = LV_EVENT_REFR_START};
    lvgl_port_display_invalidate_callback(&after_success);
    assert(!old_panel_band_present && retry_invalidations == 2 && !display.flushing);
    puts("lost_clear: repeated_failure_safe=1 selective_retry_exact=1 accepted_clear_completed=1");
    return 0;
}

int main(void)
{
#ifdef KATMED_TEST_RETRY_REPRODUCER
    return lost_clear_retry();
#endif
    for (int width = 240; width <= 320; width += 80) {
#if defined(KATMED_C3_ALARM_DIAG) && KATMED_C3_ALARM_DIAG
        if (width != 240) continue;
#endif
        for (int selected = DEFERRED; selected <= SPLIT_OK; ++selected) {
            if (width == 320 && (selected == REJECT_SPLIT || selected == SPLIT_OK)) continue;
            one_case(selected, width);
        }
    }
    non_spi_case(LVGL_PORT_DISP_TYPE_RGB, false, true);
    non_spi_case(LVGL_PORT_DISP_TYPE_RGB, true, true);
    non_spi_case(LVGL_PORT_DISP_TYPE_DSI, false, true);
    non_spi_case(LVGL_PORT_DISP_TYPE_DSI, true, true);
    non_spi_case(LVGL_PORT_DISP_TYPE_OTHER, false, true);
    non_spi_case(LVGL_PORT_DISP_TYPE_OTHER, false, false);
    puts("prepared_port_flush_error: SPI success/early/reject/drain/split and non-SPI bypass OK");
}
#endif
