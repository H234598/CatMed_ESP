#ifndef ESP_PLATFORM
#define _POSIX_C_SOURCE 200809L
#endif
#include "katmed_ui.h"
#include "clock_view.h"
#include "katmed_core.h"
#include "katmed_font.h"
#include "katmed_i18n.h"
#include "katmed_images.h"
#include "katmed_morse.h"
#if LV_USE_ARABIC_PERSIAN_CHARS
#include "src/misc/lv_text_ap.h"
#endif
#define T(source) katmed_i18n_text(source)
#ifdef ESP_PLATFORM
#include "katmed_private_ui_profile.h"
#endif
#include "katmed_ui_defaults.h"
#if defined(KATMED_C3_ALARM_DIAG) && KATMED_C3_ALARM_DIAG
#include "esp_lvgl_port_c3_alarm_probe.h"
#endif

#include <stdio.h>
#include <inttypes.h>
#include <limits.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#ifdef ESP_PLATFORM
#include "esp_timer.h"
#else
#include <time.h>
#endif

typedef enum { EDIT_NONE, EDIT_MEDICATION, EDIT_IMAGE, EDIT_NEXT_TIME, EDIT_SYSTEM_TIME, EDIT_NIGHT_START, EDIT_NIGHT_END } EditKind;
typedef enum { CLOCK_PROMPT_PENDING, CLOCK_PROMPT_OPEN, CLOCK_PROMPT_DONE } ManualClockPrompt;
#define ALARM_STRIPS 6u
typedef enum {
    SETTINGS_ROOT, SETTINGS_TIMES, SETTINGS_LANGUAGES,
    SETTINGS_ROTATION, SETTINGS_PLAYBACK, SETTINGS_NIGHT
} SettingsMenu;
typedef enum { IMAGE_REFRESH_UNARMED, IMAGE_REFRESH_ARMED, IMAGE_REFRESH_RETRIED } ImageRefreshRetry;

typedef struct {
    UiServices services;
    UiView view;
    UiGrid grid;
    lv_obj_t *page, *interaction_title, *send_button, *rx_layer, *notice;
    KatmedInteractionStatus interaction;
    uint64_t menu_entry, contact_sequence, active_contact;
    uint64_t overlay_key, overlay_generation, overlay_since_ms;
    uint64_t rx_grant, rx_impulse, rx_until, rx_gap_until;
    uint64_t rx_authority, rx_generation;
    bool send_contact, overlay_contact, edge_contact;
    bool lv_contact, lv_blocked;
    uint64_t lv_overlay_generation;
    int16_t lv_start_x, lv_start_y;
    bool interaction_start_contact;
    bool interaction_alarm_paused;
    uint64_t interaction_activation_ms;

    AppState state;
    LocalSettings local;
    ClockSample clock;
    bool have_state;
    bool clock_initialized;
    bool status_from_home;
    bool touch_armed;
    bool touch_down;
    bool reject_contact;
    bool reject_confirm_motion;
    int16_t start_x, start_y;
    int16_t last_x, last_y;
    uint64_t down_ms;
    lv_obj_t *screen, *background, *fallback;
    lv_obj_t *emergency_button;
    lv_obj_t *clock_view, *alarm_bar, *alarm_strips[ALARM_STRIPS], *alarm_text;
    lv_obj_t *settings, *status, *keypad, *feedback, *morse_layer, *reset_dialog;
    lv_obj_t *certificate_button, *certificate_content;
    lv_timer_t *certificate_timer;
    UiCertificateStatus certificate;
    uint64_t certificate_opened_ms;
    unsigned certificate_serial;
    lv_obj_t *pairing_label, *settings_options;
    lv_obj_t *setup_address;
    uint64_t setup_address_second;
    char pairing_code[7];
    lv_obj_t *entry_label, *preview_label;
    lv_obj_t *brightness_slider, *brightness_percent;
    bool brightness_dragging, brightness_pending, brightness_syncing, slider_contact, lv_slider_contact;
    lv_obj_t *style_dialog, *style_title, *style_options[3];
    uint32_t image_target;
    uint64_t image_retry_ms, fallback_image_retry_ms;
    bool image_requested;
    ImageRefreshRetry image_refresh_retry, fallback_refresh_retry;
    Orientation image_orientation;
    int16_t width, height;
    Orientation screen_orientation;
    EditKind edit;
    ClockStyle pending_style;
    char entry[24];
    bool preview_valid;
    SettingsMenu settings_menu;
    lv_obj_t *night_status;
    lv_obj_t *night_toggle;
    bool reset_dialog_pressed, reset_settings_suspended;
    uint8_t reset_stage; /* 0 idle, 1 physical button tile, 2 warning. */
    char reset_token[33];
    size_t reset_token_length;
    ManualClockPrompt manual_clock_prompt;
    bool clock_prompt_from_background;
    bool system_time_save_pending;
    bool shared_pending;
    int8_t shared_result_status; /* 0 unknown, 1 accepted, -1 rejected. */
    ManualTimePreview preview;
    ClockStyle shown_style;
    int64_t shown_clock_tick;
    ClockQuality shown_quality;
    uint64_t status_second;
    uint64_t feedback_until_ms, interaction_loss_until_ms;
    bool interaction_overflow_shown;
    bool confirmed_round;
    AlarmRoundId confirmed_id;
    AlarmRoundId touched_alarm_round;
    bool touched_boot_alarm;
    bool alarm_color_shown;
    AlarmColor shown_alarm_color;
    KatmedMorse morse;
    uint64_t morse_activation_ms;
    bool morse_start_contact;
    bool morse_alarm_paused;
    bool morse_alarm_confirmed;
    bool morse_color_valid;
    bool morse_shown_white;
    int32_t scroll_y[14]; /* Nine tiles and four independent settings submenus. */
    lv_obj_t *clamped_scroll_panel;
    uint8_t status_scroll_slot;
    uint8_t applied_language;
} UiContext;

static UiContext ui = {.view = BACKGROUND, .grid = {1, 1}, .shown_clock_tick = INT64_MIN};
static atomic_uint certificate_request;
/* Main publishes before the ordinary 25 ms UI pass. Allow several passes
 * before hiding a proof, even when Main can no longer call ui_render(). */
#define CERTIFICATE_SAMPLE_MAX_AGE_MS 250u

unsigned ui_certificate_status_request(void)
{
    return atomic_load(&certificate_request);
}

static void ui_trace(KatmedRenderInnerPhase phase, bool begin)
{
    if (ui.services.render_trace)
        ui.services.render_trace(ui.services.context,phase,begin,0);
}
typedef struct {
    lv_display_t *display;
    UiBlinkRenderMetrics snapshot;
    uint32_t pending_changes;
    uint32_t flush_areas;
    uint32_t flushed_pixels;
    uint64_t render_started_us;
    bool rendering;
} BlinkMetricsState;
static bool display_sleeping, wake_quarantine;
static void cancel_brightness_preview(void);
static void sync_brightness_slider(void);
static void close_certificate_status(bool restore_status);
void ui_set_display_awake(bool awake)
{
    if(display_sleeping==!awake)return;
    display_sleeping=!awake;
    if (!awake) {
        wake_quarantine=true;
        if (ui.brightness_dragging) {
            cancel_brightness_preview();
            sync_brightness_slider();
        }
        close_certificate_status(false);
    }
    lv_display_t *display=lv_display_get_default();if(!display)return;
    lv_timer_t *timer=lv_display_get_refr_timer(display);
    if(timer){if(awake)lv_timer_resume(timer);else lv_timer_pause(timer);}
    if(awake && lv_screen_active())lv_obj_invalidate(lv_screen_active());
}
static KatmedDisplaySettings display_values(void)
{
    KatmedDisplaySettings out=katmed_display_defaults();
    if(ui.services.display_settings)ui.services.display_settings(ui.services.context,&out);
    return out;
}
static bool brightness_hit(int16_t x,int16_t y)
{
    if(!ui.brightness_slider || ui.view!=SETTINGS || ui.settings_menu!=SETTINGS_ROOT)return false;
    lv_area_t area;lv_obj_get_coords(ui.brightness_slider,&area);
    return x>=area.x1-16 && x<=area.x2+16 && y>=area.y1-16 && y<=area.y2+16;
}
static void cancel_brightness_preview(void)
{
    if(ui.services.brightness_preview)ui.services.brightness_preview(ui.services.context,0);
    ui.brightness_dragging=false;
}

static void refresh_label_text(lv_obj_t *label, const char *text)
{
    if (!label) return;
    const char *shown = lv_label_get_text(label);
    if (shown && strcmp(shown, text) == 0) return;
#if LV_USE_ARABIC_PERSIAN_CHARS
    if (shown && shown[0] && katmed_i18n_selected() == KATMED_LANG_AR) {
        /* Compare against the same shaped text LVGL stores in its label. */
        char shaped[272];
        if (lv_text_ap_strlen(text) < sizeof(shaped)) {
            lv_text_ap_proc(text, shaped);
            if (strcmp(shown, shaped) == 0) return;
        }
    }
#endif
    lv_label_set_text(label, text);
}

static void sync_brightness_slider(void)
{
    if(!ui.brightness_slider || ui.brightness_dragging || ui.brightness_pending)return;
    const unsigned value=display_values().brightness;
    ui.brightness_syncing=true;
    lv_slider_set_value(ui.brightness_slider,(int32_t)value,LV_ANIM_OFF);
    ui.brightness_syncing=false;
    char percent[sizeof("100%")];
    snprintf(percent,sizeof(percent),"%u%%",value);
    refresh_label_text(ui.brightness_percent, percent);
}
static bool display_time_edit(void){return ui.edit==EDIT_NIGHT_START || ui.edit==EDIT_NIGHT_END;}
static BlinkMetricsState blink_metrics;
/* Presentation debt is independent of coalesced model requests. Keep the
 * next full/empty pair until LVGL actually renders it, without rebasing time. */
static struct {
    uint64_t last_half_cycle;
    uint16_t endpoints[2];
    unsigned pending;
    bool have_phase, selected, rendering, debt_selected;
} alarm_presentation;

static void alarm_endpoint(uint16_t phase)
{
    unsigned n = alarm_presentation.pending;
    if (n < 2 && (!n || alarm_presentation.endpoints[n - 1] != phase))
        alarm_presentation.endpoints[alarm_presentation.pending++] = phase;
}


static uint64_t metrics_now_us(void)
{
#ifdef ESP_PLATFORM
    return (uint64_t)esp_timer_get_time();
#else
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
#endif
}

static void display_metrics_event(lv_event_t *event)
{
    if (lv_event_get_target(event) != blink_metrics.display) return;
    switch (lv_event_get_code(event)) {
    case LV_EVENT_RENDER_START:
        alarm_presentation.rendering = alarm_presentation.debt_selected;
        if (blink_metrics.pending_changes == 0) break;
        blink_metrics.rendering = true;
        blink_metrics.render_started_us = metrics_now_us();
        blink_metrics.flush_areas = 0;
        blink_metrics.flushed_pixels = 0;
        break;
    case LV_EVENT_FLUSH_START:
#if defined(KATMED_C3_ALARM_DIAG) && KATMED_C3_ALARM_DIAG
        {
            const lv_area_t *probe_area = lv_event_get_param(event);
            if (probe_area && probe_area->x1 <= 5 && probe_area->x2 >= 5 &&
                probe_area->y1 <= 90 && probe_area->y2 >= 90) {
                AlarmAnimation probe_animation;
                const bool eligible = !alarm_presentation.selected && ui.have_state && ui.view == ALARM &&
                    ui.state.alarm_active && ui.local.orientation == ORIENTATION_0 &&
                    app_alarm_animation(&ui.state, &ui.clock,
                                        &probe_animation) == APP_OK &&
                    (probe_animation.color == ALARM_COLOR_YELLOW ||
                     probe_animation.color == ALARM_COLOR_RED) &&
                    probe_animation.phase_permyriad >= 3800u &&
                    probe_animation.phase_permyriad <= 4200u;
                const uint16_t expected = eligible ? lv_color_to_u16(lv_color_hex(
                    probe_animation.color == ALARM_COLOR_RED ? 0xd50000 : 0xffc107)) : 0u;
                const lvgl_c3_alarm_probe_frame_t frame = {
                    .boot_domain = ui.clock.domain,
                    .monotonic_ms = ui.clock.monotonic_ms,
                    .utc_ms = ui.clock.utc_valid ? ui.clock.utc_ms : 0,
                    .color = eligible && probe_animation.color == ALARM_COLOR_RED ?
                        LVGL_C3_ALARM_PROBE_RED : LVGL_C3_ALARM_PROBE_YELLOW,
                    .utc_valid = ui.clock.utc_valid,
                };
                lvgl_port_c3_alarm_probe_render_frame(blink_metrics.display,
                    eligible ? &frame : NULL, eligible ? probe_animation.phase_permyriad : 0u,
                    expected);
            }
        }
#endif
        if (blink_metrics.rendering) {
            const lv_area_t *area = lv_event_get_param(event);
            if (area && blink_metrics.flush_areas < UINT32_MAX)
                blink_metrics.flush_areas++;
            if (area) {
                int32_t width = lv_area_get_width(area);
                int32_t height = lv_area_get_height(area);
                if (width > 0 && height > 0) {
                    uint64_t pixels = (uint64_t)width * (uint32_t)height +
                                      blink_metrics.flushed_pixels;
                    blink_metrics.flushed_pixels = pixels > UINT32_MAX ?
                                                   UINT32_MAX : (uint32_t)pixels;
                }
            }
        }
        break;
    case LV_EVENT_RENDER_READY:
        if (blink_metrics.rendering) {
            uint64_t finished_us = metrics_now_us();
            blink_metrics.snapshot.valid = true;
            if (blink_metrics.snapshot.completed_cycles < UINT32_MAX)
                blink_metrics.snapshot.completed_cycles++;
            blink_metrics.snapshot.last_blink_changes = blink_metrics.pending_changes;
            blink_metrics.snapshot.last_flush_areas = blink_metrics.flush_areas;
            blink_metrics.snapshot.last_flushed_pixels = blink_metrics.flushed_pixels;
            blink_metrics.snapshot.last_render_us =
                finished_us >= blink_metrics.render_started_us ?
                finished_us - blink_metrics.render_started_us : 0;
            blink_metrics.pending_changes = 0;
            blink_metrics.rendering = false;
        }
        break;
    case LV_EVENT_REFR_READY:
        if (alarm_presentation.rendering && alarm_presentation.pending) {
            --alarm_presentation.pending;
            alarm_presentation.endpoints[0] = alarm_presentation.endpoints[1];
            alarm_presentation.debt_selected = false;
        }
        alarm_presentation.rendering = false;
        /* A visibility change on an inactive screen need not draw anything. */
        if (!blink_metrics.rendering) blink_metrics.pending_changes = 0;
        break;
    case LV_EVENT_DELETE:
        blink_metrics = (BlinkMetricsState){0};
        break;
    default:
        break;
    }
}

static void watch_display(lv_display_t *display)
{
    if (blink_metrics.display == display) return;
    if (blink_metrics.display)
        lv_display_remove_event_cb_with_user_data(blink_metrics.display,
                                                   display_metrics_event, NULL);
    blink_metrics = (BlinkMetricsState){.display = display};
    memset(&alarm_presentation, 0, sizeof(alarm_presentation));
    lv_display_add_event_cb(display, display_metrics_event, LV_EVENT_ALL, NULL);
}

UiBlinkRenderMetrics ui_blink_render_metrics(void)
{
    return blink_metrics.snapshot;
}
static void interaction_open(lv_event_t *event);
static void interaction_cancel(uint64_t now);
static void update_interaction(uint64_t now);
static void change_page(int horizontal, int vertical, uint64_t now);
static void update_status(void);
static void build_settings(void);
static unsigned notice_kind(void);
static void cancel_edit(lv_event_t *event);
static void sync_settings_options(void);
static void status_button(lv_event_t *event);
static void open_certificate_status(lv_event_t *event);
static void update_certificate_status(uint64_t now);
static void settings_submenu_button(lv_event_t *event);
static void language_select(lv_event_t *event);
static void reset_open(lv_event_t *event);
static void reset_cancel(lv_event_t *event);
static void reset_execute(lv_event_t *event);
static void reset_dialog_press(lv_event_t *event);
static bool reset_abandon(void);
static void build_page(void);
static void return_to_settings(uint64_t now);

static void retire_clock_for_menu(void)
{
    if (!ui.clock_view) return;
    /* Immediate swipe navigation must retain the old render ordering: free
     * the outgoing clock before allocating a full menu in the 34 KiB pool. */
    lv_anim_delete(ui.clock_view, NULL);
    lv_obj_delete(ui.clock_view);
    ui.clock_view = NULL;
    ui.clock_initialized = false;
    ui.shown_clock_tick = INT64_MIN;
}

static void remember_scroll(lv_obj_t *panel, unsigned slot)
{
    if (panel && lv_obj_is_valid(panel) && slot < sizeof(ui.scroll_y)/sizeof(ui.scroll_y[0]))
        ui.scroll_y[slot] = lv_obj_get_scroll_y(panel);
    if (panel == ui.clamped_scroll_panel)
        ui.clamped_scroll_panel = NULL;
}

static void remember_scroll_before_rebuild(lv_obj_t *panel, unsigned slot)
{
    /* Rotation can hide part of the scroll range until the previous geometry returns. */
    if (panel != ui.clamped_scroll_panel || ui.local.orientation == ui.screen_orientation)
        remember_scroll(panel, slot);
}

static void scroll_panel_moved(lv_event_t *event)
{
    lv_obj_t *panel = lv_event_get_target(event);
    lv_indev_t *indev = lv_indev_active();
    if (panel == ui.clamped_scroll_panel && indev && lv_indev_get_scroll_obj(indev) == panel)
        ui.clamped_scroll_panel = NULL;
}

static void restore_scroll(lv_obj_t *panel, unsigned slot)
{
    lv_obj_set_scroll_momentum(panel, false);
    lv_obj_set_scroll_elastic(panel, false);
    lv_obj_set_scroll_dir(panel, LV_DIR_VER);
    lv_obj_update_layout(panel);
    int32_t maximum = lv_obj_get_scroll_bottom(panel) + lv_obj_get_scroll_y(panel);
    if (maximum < 0) maximum = 0;
    int32_t wanted = ui.scroll_y[slot];
    if (wanted < 0) wanted = 0;
    if (wanted > maximum) wanted = maximum;
    lv_obj_scroll_to_y(panel, wanted, LV_ANIM_OFF);
    if (wanted < ui.scroll_y[slot]) {
        ui.clamped_scroll_panel = panel;
        lv_obj_add_event_cb(panel, scroll_panel_moved, LV_EVENT_SCROLL, NULL);
    }
}

static unsigned settings_scroll_slot(void)
{
    return ui.settings_menu ? 8u + (unsigned)ui.settings_menu : 5u;
}

static void destroy_menu(void)
{
    remember_scroll(ui.settings, settings_scroll_slot());
    if (ui.brightness_slider) cancel_brightness_preview();
    ui.brightness_slider=ui.brightness_percent=NULL;
    if (ui.settings) lv_obj_delete(ui.settings);
    ui.settings = NULL;
    ui.settings_options = NULL;
    ui.night_status = NULL;
    ui.night_toggle = NULL;
    ui.pairing_label = NULL;
    ui.setup_address = NULL;
}

static void destroy_settings(void)
{
    close_certificate_status(false);
    remember_scroll(ui.status, ui.status_scroll_slot);
    if (ui.status) lv_obj_delete(ui.status);
    ui.status = NULL;
    ui.certificate_button = NULL;
    ui.status_from_home = false;
    destroy_menu();
}

static bool same_round(AlarmRoundId a, AlarmRoundId b)
{
    return a.ordinal == b.ordinal && a.origin.device == b.origin.device &&
           a.origin.epoch == b.origin.epoch && a.origin.sequence == b.origin.sequence;
}

static void show_feedback(const char *text)
{
    if (!ui.feedback) return;
    lv_label_set_text(ui.feedback, text);
    lv_obj_set_hidden(ui.feedback, false);
    lv_obj_move_foreground(ui.feedback);
    ui.feedback_until_ms = ui.clock.monotonic_ms + 3000u;
}

static const char *result_text(UiSubmitResult result)
{
    switch (result) {
    case UI_SUBMIT_COMMITTED: return T("Gespeichert");
    case UI_SUBMIT_QUEUED: return T("Änderung vorgemerkt");
    case UI_SUBMIT_OBSERVED: return T("Signal erfasst");
    case UI_SUBMIT_DISMISSED: return T("Hinweis geschlossen");
    case UI_SUBMIT_PENDING: return T("Lokal gespeichert; Gruppe ausstehend");
    case UI_SUBMIT_PENDING_SHARED: return T("Koordinator prüft Änderung");
    case UI_SUBMIT_REJECTED: return T("Änderung abgelehnt");
    case UI_SUBMIT_STALE: return T("Vorschau veraltet; erneut prüfen");
    case UI_SUBMIT_UNAVAILABLE: return T("Speichern derzeit nicht verfügbar");
    }
    return T("Speichern fehlgeschlagen");
}

static UiSubmitResult submit(const UiRequest *request)
{
    if (!ui.services.submit) return UI_SUBMIT_UNAVAILABLE;
    UiRequest intent=*request;
    if(intent.kind==UI_REQUEST_CONFIRM || intent.kind==UI_REQUEST_DISMISS_BOOT ||
       intent.kind==UI_REQUEST_SET_MEDICATION_SECONDS || intent.kind==UI_REQUEST_SET_IMAGE_SECONDS ||
       intent.kind==UI_REQUEST_SET_NEXT_LOCAL_TIME || intent.kind==UI_REQUEST_SET_ROTATION_MODE){
        intent.guard_model=true;intent.expected_round=ui.state.round;intent.expected_revision=ui.state.revision;
    }
    return ui.services.submit(ui.services.context, &intent);
}

static UiSubmitResult request_action(const UiRequest *request)
{
    UiSubmitResult result = submit(request);
    /* A locally committed confirmation may still await group adoption. Do not
     * allow another release of the same displayed round to submit it again. */
    if ((request->kind == UI_REQUEST_CONFIRM &&
         (result == UI_SUBMIT_COMMITTED || result == UI_SUBMIT_PENDING)) ||
        (request->kind == UI_REQUEST_DISMISS_BOOT && result == UI_SUBMIT_DISMISSED)) {
        ui.confirmed_round = true;
        ui.confirmed_id = ui.state.round;
        if (ui.morse_alarm_paused) ui.morse_alarm_confirmed = true;
    }
    if ((result == UI_SUBMIT_COMMITTED || result == UI_SUBMIT_DISMISSED) &&
        ui.services.read_model) {
        /* Copy the accepted model; never re-enter rendering from the live
         * button callback or predict state from the request. */
        ui.services.read_model(ui.services.context, &ui.state, &ui.local, &ui.clock);
        if (ui.status) update_status();
    }
    show_feedback(result_text(result));
    if (result == UI_SUBMIT_PENDING_SHARED) {
        ui.shared_pending = true;
        ui.shared_result_status = 0;
    }
    if (result == UI_SUBMIT_QUEUED && request->kind == UI_REQUEST_SET_SYSTEM_TIME && ui.keypad) {
        ui.system_time_save_pending = true;
    } else if ((result == UI_SUBMIT_COMMITTED || result == UI_SUBMIT_QUEUED) && ui.keypad) {
        cancel_edit(NULL);
        if (ui.feedback) lv_obj_move_foreground(ui.feedback);
    }
    if (result == UI_SUBMIT_STALE) ui.preview_valid = false;
    return result;
}

void ui_deferred_result(const UiRequest *request,UiSubmitResult result)
{
    /* Queued is not durable. Apply the original action's completion semantics
     * only when the owner has actually executed that copied intent. */
    if(request->kind==UI_REQUEST_CONFIRM && (result==UI_SUBMIT_COMMITTED || result==UI_SUBMIT_PENDING)){
        ui.confirmed_round=true;ui.confirmed_id=request->guard_model ? request->expected_round : ui.state.round;
        if(ui.morse_alarm_paused && same_round(ui.confirmed_id,ui.state.round))ui.morse_alarm_confirmed=true;
    }
    if(request->kind==UI_REQUEST_DISMISS_BOOT && result==UI_SUBMIT_DISMISSED){
        ui.confirmed_round=true;ui.confirmed_id=request->guard_model ? request->expected_round : ui.state.round;
    }
    if(result==UI_SUBMIT_PENDING_SHARED){ui.shared_pending=true;ui.shared_result_status=0;}
    if(result==UI_SUBMIT_STALE)ui.preview_valid=false;
    if((result==UI_SUBMIT_COMMITTED || result==UI_SUBMIT_DISMISSED) && ui.services.read_model)
        ui.services.read_model(ui.services.context,&ui.state,&ui.local,&ui.clock);
    if (request->kind == UI_REQUEST_SET_SYSTEM_TIME && ui.system_time_save_pending) {
        ui.system_time_save_pending = false;
        if (result == UI_SUBMIT_COMMITTED) cancel_edit(NULL);
    }
    if(request->kind==UI_REQUEST_SET_BRIGHTNESS && ui.brightness_pending){
        ui.brightness_pending=false;
        if(ui.brightness_slider)lv_obj_remove_state(ui.brightness_slider,LV_STATE_DISABLED);
        sync_brightness_slider();
    }
    show_feedback(request->kind==UI_REQUEST_COPY_NIGHT && result==UI_SUBMIT_COMMITTED ?
        T("Lokal gespeichert; Mesh-Bestätigungen prüfen") : result_text(result));
}

void ui_shared_result(bool accepted)
{
    if (!ui.shared_pending) return;
    ui.shared_pending = false;
    ui.shared_result_status = accepted ? 1 : -1;
    if (accepted) {
        if (ui.services.read_model)
            ui.services.read_model(ui.services.context, &ui.state, &ui.local, &ui.clock);
        if (ui.view != ALARM && !ui.state.alarm_active)
            show_feedback(T("Gemeinsame Änderung gespeichert"));
        if (ui.keypad) cancel_edit(NULL);
    } else {
        if (ui.view != ALARM && !ui.state.alarm_active)
            show_feedback(T("Koordinator hat Änderung nicht übernommen"));
    }
    sync_settings_options();
    if (ui.status) update_status();
}

void ui_shared_timeout(void)
{
    if (!ui.shared_pending) return;
    ui.shared_pending = false;
    ui.shared_result_status = -2;
    if (ui.view != ALARM && !ui.state.alarm_active)
        show_feedback(T("Bestätigung ausgeblieben; erneuter Versuch möglich"));
    if (ui.status) update_status();
}

static lv_obj_t *label(lv_obj_t *parent, const char *text, int width)
{
    lv_obj_t *obj = lv_label_create(parent);
    if(parent==ui.settings){
        static lv_style_t heading;
        static bool ready;
        if(!ready){lv_style_init(&heading);ready=true;}
        lv_style_set_width(&heading,width);
        lv_obj_add_style(obj,&heading,0);
    }else lv_obj_set_width(obj, width);
    const bool settings_text=parent==ui.settings ||
        (lv_obj_check_type(parent,&lv_button_class) && lv_obj_get_parent(parent)==ui.settings);
    if(!settings_text){
        lv_obj_set_style_text_font(obj, &katmed_font_14, 0);
        lv_obj_set_style_text_color(obj, lv_color_white(), 0);
    }
    lv_label_set_long_mode(obj, LV_LABEL_LONG_WRAP);
    /* Settings rows receive stable catalog/literal strings, never stack data.
     * Share these strings; Arabic keeps the normal shaping/allocation path,
     * as do mutable status/code labels. */
    if(settings_text && katmed_i18n_selected()!=KATMED_LANG_AR)lv_label_set_text_static(obj,text);
    else lv_label_set_text(obj, text);
    return obj;
}

static lv_obj_t *button(lv_obj_t *parent, const char *text, int w, int h,
                        lv_event_cb_t cb, void *data)
{
    lv_obj_t *obj = lv_button_create(parent);
    const bool settings_row=parent==ui.settings;
    static lv_style_t normal,pressed,disabled,caption_style;
    static bool ready;
    if(settings_row){
        /* These repeated rows share the same appearance. Keeping the generic
         * theme's per-object style lists for every new row exhausts the fixed
         * 34 KiB pool during drawing; share their explicit existing styling. */
        if(!ready){
            lv_style_init(&normal);lv_style_init(&pressed);lv_style_init(&disabled);lv_style_init(&caption_style);
            lv_style_set_bg_color(&normal,lv_color_hex(0x22384a));
            lv_style_set_bg_opa(&normal,LV_OPA_COVER);lv_style_set_radius(&normal,8);
            lv_style_set_border_width(&normal,0);lv_style_set_pad_all(&normal,0);
            lv_style_set_text_font(&normal,&katmed_font_14);
            lv_style_set_text_color(&normal,lv_color_white());
            lv_style_set_text_align(&normal,LV_TEXT_ALIGN_CENTER);
            lv_style_set_align(&caption_style,LV_ALIGN_CENTER);
            lv_style_set_bg_color(&pressed,lv_color_hex(0x1b2e3c));
            lv_style_set_bg_color(&disabled,lv_color_hex(0x172430));
            lv_style_set_text_color(&disabled,lv_color_hex(0x8a969f));ready=true;
        }
        lv_style_set_width(&caption_style,w-8); // all rows of the live page share this width
        lv_obj_remove_style_all(obj);
        lv_obj_add_style(obj,&normal,LV_PART_MAIN);
        lv_obj_add_style(obj,&pressed,LV_STATE_PRESSED);
        lv_obj_add_style(obj,&disabled,LV_STATE_DISABLED);
    }else{
        lv_obj_set_style_bg_color(obj, lv_color_hex(0x22384a), 0);
        lv_obj_set_style_radius(obj, 8, 0);
    }
    lv_obj_set_size(obj, w, h);
    if (cb) lv_obj_add_event_cb(obj, cb, LV_EVENT_CLICKED, data);
    lv_obj_t *caption = label(obj, text, w - 8);
    if(settings_row){
        lv_obj_remove_style_all(caption);
        lv_obj_add_style(caption,&caption_style,0);
    }else{
        lv_obj_set_style_text_align(caption, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_center(caption);
    }
    return obj;
}

static void format_local(char *out, size_t size, UtcInstant instant)
{
    LocalDateTime t;
    if (!instant.valid || app_berlin_local_time(instant.ms, &t) != APP_OK) {
        snprintf(out, size, "%s", T("Zeit nicht verfügbar"));
        return;
    }
    char date[16];
    katmed_i18n_format_date(date, sizeof(date), (unsigned)t.year, t.month, t.day);
    snprintf(out, size, "%s %02u:%02u %s", date, t.hour, t.minute,
             t.daylight_saving ? "CEST" : "CET");
}

static void format_local_parts(char *out, size_t size, const LocalDateTime *local)
{
    char date[16];
    katmed_i18n_format_date(date, sizeof(date), (unsigned)local->year,
                             local->month, local->day);
    snprintf(out, size, "%s %02u:%02u", date, local->hour, local->minute);
}

static void format_hours(char *out, size_t size, uint32_t seconds)
{
    /* Six decimal places round-trip every whole second through app_parse_hours.
     * Integer arithmetic also keeps the firmware independent of float printf. */
    const unsigned long hours = seconds / 3600u;
    const unsigned long fraction =
        ((uint64_t)(seconds % 3600u) * 1000000u + 1800u) / 3600u;
    if (!fraction) snprintf(out, size, "%lu", hours);
    else {
        snprintf(out, size, "%lu.%06lu", hours, fraction);
        size_t length = strlen(out);
        while (length && out[length - 1] == '0') out[--length] = '\0';
    }
}

static bool parse_hhmm(const char *text, unsigned *hour, unsigned *minute)
{
    const size_t length = strlen(text);
    if (length != 4 && (length != 5 || text[2] != ':')) return false;
    for (size_t i = 0; i < length; ++i)
        if (!(length == 5 && i == 2) && (text[i] < '0' || text[i] > '9')) return false;
    const size_t minutes = length == 4 ? 2 : 3;
    *hour = (unsigned)(text[0] - '0') * 10u + (unsigned)(text[1] - '0');
    *minute = (unsigned)(text[minutes] - '0') * 10u + (unsigned)(text[minutes + 1] - '0');
    return *hour < 24 && *minute < 60;
}

static bool system_datetime(char out[17]) {
    if(strlen(ui.entry)!=12) return false;
    for(size_t i=0;i<12;++i)if(ui.entry[i]<'0'||ui.entry[i]>'9')return false;
    snprintf(out,17,"%.4s-%.2s-%.2sT%.2s:%.2s",ui.entry,ui.entry+4,ui.entry+6,ui.entry+8,ui.entry+10);
    return true;
}

static void update_preview(void)
{
    if (!ui.preview_label) return;
    ui.preview_valid = false;
    char text[96];
    if(display_time_edit()){unsigned h,m;const KatmedDisplaySettings d=display_values();
        ui.preview_valid=parse_hhmm(ui.entry,&h,&m) &&
            h*60u+m!=(ui.edit==EDIT_NIGHT_START?d.night_end:d.night_start);
        lv_label_set_text(ui.preview_label,ui.preview_valid?ui.entry:T("HH:MM eingeben"));return;}
    if(ui.edit==EDIT_SYSTEM_TIME) {
        char civil[17];int64_t utc;
        ui.preview_valid=system_datetime(civil) && app_parse_local_datetime(civil,&utc)==APP_OK;
        lv_label_set_text(ui.preview_label,ui.preview_valid?civil:T("Datum und Uhrzeit"));return;
    }
    if (ui.edit == EDIT_NEXT_TIME) {
        unsigned hour, minute;
        if (!parse_hhmm(ui.entry, &hour, &minute)) {
            lv_label_set_text(ui.preview_label, T("HH:MM eingeben"));
            return;
        }
        if (app_preview_local_time(&ui.clock, hour, minute, &ui.preview) != APP_OK) {
            lv_label_set_text(ui.preview_label, T("Uhrzeit nicht verfügbar"));
            return;
        }
        ui.preview_valid = true;
        format_local(text, sizeof(text), ui.preview.effective_utc);
        if (ui.preview.skipped_nonexistent_time) {
            LocalDateTime *regular = &ui.preview.regular_local;
            LocalDateTime *effective = &ui.preview.effective_local;
            char regular_text[32], effective_text[32];
            format_local_parts(regular_text, sizeof(regular_text), regular);
            format_local_parts(effective_text, sizeof(effective_text), effective);
            lv_label_set_text_fmt(ui.preview_label,
                                  T("%02u:%02u heute nicht vorhanden\n"
                                    "Nächster %s\n"
                                    "Alarm %s\n%s%s"),
                                  hour, minute, regular_text, effective_text,
                                  effective->daylight_saving ? "CEST" : "CET",
                                  ui.preview.night_advanced ? T(" (vorgezogen)") : "");
        } else
            lv_label_set_text_fmt(ui.preview_label, T("Wirksam: %s%s"), text,
                                  ui.preview.night_advanced ? T(" (Nachtvorziehung)") : "");
        return;
    }
    uint32_t seconds = 0;
    if (app_parse_hours(ui.entry, &seconds) != APP_OK) {
        lv_label_set_text(ui.preview_label, T("Positive Stundenzahl eingeben"));
        return;
    }
    ui.preview_valid = true;
    if (ui.edit == EDIT_MEDICATION) {
        Deadline deadline;
        if (app_calculate_deadline(&ui.clock, seconds, &deadline) != APP_OK) {
            lv_label_set_text(ui.preview_label, T("Termin nicht berechenbar"));
            ui.preview_valid = false;
            return;
        }
        format_local(text, sizeof(text), deadline.effective_utc);
        lv_label_set_text_fmt(ui.preview_label, T("Wirksam: %s%s"), text,
                              deadline.night_advanced ? T(" (Nachtvorziehung)") : "");
    } else {
        lv_label_set_text_fmt(ui.preview_label, T("Bildwechsel: %lu Sekunden"),
                              (unsigned long)seconds);
    }
}

static void refresh_entry(void)
{
    if (ui.entry_label) lv_label_set_text(ui.entry_label,
                                           ui.entry[0] ? ui.entry : "_");
    update_preview();
}

static void key_press(lv_event_t *event)
{
    if (ui.system_time_save_pending) return;
    lv_obj_t *keys = lv_event_get_target(event);
    uint32_t selected = lv_buttonmatrix_get_selected_button(keys);
    const char *key = lv_buttonmatrix_get_button_text(keys, selected);
    if (!key) return;
    size_t length = strlen(ui.entry);
    if(ui.edit==EDIT_SYSTEM_TIME) {
        if(strcmp(key,"<")==0){if(length)ui.entry[length-1]=0;}
        else if(length<12 && key[0]>='0' && key[0]<='9' && !key[1]){ui.entry[length]=key[0];ui.entry[length+1]=0;}
        refresh_entry();return;
    }
    if (ui.edit == EDIT_NEXT_TIME || display_time_edit()) {
        char digits[5] = {0};
        size_t count = 0;
        for (size_t i = 0; i < length && count < 4; ++i)
            if (ui.entry[i] >= '0' && ui.entry[i] <= '9') digits[count++] = ui.entry[i];
        if (strcmp(key, "<") == 0) {
            if (count) digits[--count] = '\0';
        } else {
            if (key[0] < '0' || key[0] > '9' || key[1] || count == 4) return;
            digits[count++] = key[0];
        }
        if (count <= 2) snprintf(ui.entry, sizeof(ui.entry), "%s", digits);
        else snprintf(ui.entry, sizeof(ui.entry), "%c%c:%s", digits[0], digits[1], digits + 2);
        refresh_entry();
        return;
    }
    if (strcmp(key, "<") == 0) {
        if (length) ui.entry[length - 1] = '\0';
    } else if (length + strlen(key) < sizeof(ui.entry)) {
        if (strcmp(key, ":") == 0) return;
        strcat(ui.entry, key);
    }
    refresh_entry();
}

static void cancel_edit(lv_event_t *event)
{
    (void)event;
    ui.system_time_save_pending = false;
    if (ui.keypad) lv_obj_delete(ui.keypad);
    ui.keypad = NULL;
    ui.entry_label = NULL;
    ui.preview_label = NULL;
    ui.edit = EDIT_NONE;
    if (ui.manual_clock_prompt == CLOCK_PROMPT_OPEN)
        ui.manual_clock_prompt = CLOCK_PROMPT_DONE;
    if (ui.clock_prompt_from_background && ui.view == SETTINGS) {
        ui.view = BACKGROUND;
        ui.grid = (UiGrid){1, 1};
    }
    ui.clock_prompt_from_background = false;
    if (ui.view == SETTINGS) build_settings();
}

static void save_edit(lv_event_t *event)
{
    (void)event;
    if (ui.system_time_save_pending) return;
    if (ui.edit == EDIT_NEXT_TIME) {
        const ManualTimePreview reviewed = ui.preview;
        const bool reviewed_valid = ui.preview_valid;
        update_preview();
        /* A clock change can select a different occurrence while the editor
         * stays open. Show it and wait for an explicit new confirmation. */
        if (ui.preview_valid && (!reviewed_valid ||
            reviewed.regular_utc.ms != ui.preview.regular_utc.ms ||
            reviewed.effective_utc.ms != ui.preview.effective_utc.ms)) {
            show_feedback(result_text(UI_SUBMIT_STALE));
            return;
        }
    }
    if (!ui.preview_valid) {
        show_feedback(T("Eingabe ungültig; bitte prüfen"));
        return;
    }
    UiRequest request = {0};
    if(display_time_edit()){unsigned h,m;if(!parse_hhmm(ui.entry,&h,&m))return;
        request.kind=ui.edit==EDIT_NIGHT_START?UI_REQUEST_SET_NIGHT_START:UI_REQUEST_SET_NIGHT_END;
        request.value.display_value=(uint16_t)(h*60u+m);request_action(&request);return;}
    if(ui.edit==EDIT_SYSTEM_TIME) {
        request.kind=UI_REQUEST_SET_SYSTEM_TIME;
        if(!system_datetime(request.value.local_datetime))return;
        request_action(&request);return;
    }
    if (ui.edit == EDIT_NEXT_TIME) {
        unsigned hour, minute;
        if (!parse_hhmm(ui.entry, &hour, &minute)) return;
        /* The coordinator must reject an expired absolute preview. */
        request.kind = UI_REQUEST_SET_NEXT_LOCAL_TIME;
        request.value.local_time.hour = (uint8_t)hour;
        request.value.local_time.minute = (uint8_t)minute;
        request.value.local_time.preview = ui.preview;
    } else {
        uint32_t seconds;
        if (app_parse_hours(ui.entry, &seconds) != APP_OK) return;
        request.kind = ui.edit == EDIT_MEDICATION ? UI_REQUEST_SET_MEDICATION_SECONDS :
                                                     UI_REQUEST_SET_IMAGE_SECONDS;
        request.value.seconds = seconds;
    }
    request_action(&request);
}

static void brightness_changed(lv_event_t *event)
{
    lv_obj_t *slider=lv_event_get_current_target(event);
    const lv_event_code_t code=lv_event_get_code(event);
    if(code==LV_EVENT_PRESSED){ui.brightness_dragging=true;return;}
    if(code==LV_EVENT_VALUE_CHANGED){
        if(ui.brightness_syncing)return;
        const uint8_t value=(uint8_t)lv_slider_get_value(slider);
        lv_label_set_text_fmt(ui.brightness_percent,"%u%%",(unsigned)value);
        if(ui.services.brightness_preview &&
           !ui.services.brightness_preview(ui.services.context,value)){
            cancel_brightness_preview();sync_brightness_slider();
            show_feedback(result_text(UI_SUBMIT_UNAVAILABLE));
        }
        return;
    }
    if(code==LV_EVENT_PRESS_LOST){cancel_brightness_preview();sync_brightness_slider();return;}
    if(code==LV_EVENT_INDEV_RESET){
        /* The latest touch may expire without a fresh sample reaching Main. */
        if(ui.brightness_dragging)cancel_brightness_preview();
        sync_brightness_slider();
        return;
    }
    if(code!=LV_EVENT_RELEASED || !ui.brightness_dragging)return;
    ui.brightness_dragging=false;
    const uint16_t value=(uint16_t)lv_slider_get_value(slider);
    cancel_brightness_preview();
    if(value==display_values().brightness){sync_brightness_slider();return;}
    const UiRequest request={.kind=UI_REQUEST_SET_BRIGHTNESS,.value.display_value=value};
    const UiSubmitResult result=submit(&request);
    ui.brightness_pending=result==UI_SUBMIT_QUEUED;
    if(ui.brightness_pending)lv_obj_add_state(slider,LV_STATE_DISABLED);
    else sync_brightness_slider();
    show_feedback(result_text(result));
}

static void open_edit(EditKind edit)
{
    if (!ui.screen || ui.keypad) return;
    destroy_settings();
    ui.edit = edit;
    ui.entry[0] = '\0';
    if(display_time_edit()){KatmedDisplaySettings d=display_values();
        unsigned minute=edit==EDIT_NIGHT_START?d.night_start:d.night_end;
        snprintf(ui.entry,sizeof(ui.entry),"%02u:%02u",minute/60u,minute%60u);}
    else if (edit == EDIT_IMAGE || edit == EDIT_MEDICATION)
        format_hours(ui.entry, sizeof(ui.entry), edit == EDIT_MEDICATION ?
                     ui.state.settings.medication_seconds : ui.state.settings.image_seconds);
    else if (edit == EDIT_NEXT_TIME) {
        LocalDateTime current;
        if (ui.state.deadline.regular_utc.valid &&
            app_berlin_local_time(ui.state.deadline.regular_utc.ms, &current) == APP_OK)
            snprintf(ui.entry, sizeof(ui.entry), "%02u:%02u", current.hour, current.minute);
    }
    ui.preview_valid = false;
    bool landscape = ui.width > ui.height;
    ui.keypad = lv_obj_create(ui.screen);
    lv_obj_set_size(ui.keypad, ui.width, ui.height);
    lv_obj_set_pos(ui.keypad, 0, 0);
    lv_obj_set_style_bg_color(ui.keypad, lv_color_hex(0x101c27), 0);
    lv_obj_set_style_bg_opa(ui.keypad, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(ui.keypad, 0, 0);
    lv_obj_set_style_pad_all(ui.keypad, 0, 0);
    lv_obj_set_scrollable(ui.keypad, false);

    bool round = ui.width == 240 && ui.height == 240;
    int keys_w = landscape ? ui.width / 2 : round ? 180 : ui.width - 32;
    int x0 = landscape ? 8 : round ? 30 : 16;
    /* On the narrow portrait panel the bottom action row must stay above
     * the reserved edge-gesture band; move the keys with it. */
    int y0 = landscape ? 8 : round ? 110 : 94;
    int key_h = landscape ? (ui.height - 16) / 4 - 2 :
                round ? 17 : (ui.height - 170) / 4 - 2;
    if (key_h < 17) key_h = 17;
    static const char *key_map[] = {"1", "2", "3", "<", "\n",
                                    "4", "5", "6", ".", "\n",
                                    "7", "8", "9", ",", "\n",
                                    "0", "0", ":", "<", ""};
    static const char *time_map[] = {"1", "2", "3", "<", "\n",
                                     "4", "5", "6", "<", "\n",
                                     "7", "8", "9", "<", "\n",
                                     "0", "0", "0", "<", ""};
    lv_obj_t *keys = lv_buttonmatrix_create(ui.keypad);
    lv_buttonmatrix_set_map(keys, (edit == EDIT_NEXT_TIME || edit==EDIT_SYSTEM_TIME || display_time_edit()) ? time_map : key_map);
    lv_obj_set_size(keys, keys_w, 4 * (key_h + 2));
    lv_obj_set_pos(keys, x0, y0);
    lv_obj_set_style_pad_all(keys, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_row(keys, 2, LV_PART_MAIN);
    lv_obj_set_style_pad_column(keys, 2, LV_PART_MAIN);
    lv_obj_set_style_bg_color(keys, lv_color_hex(0x101c27), LV_PART_MAIN);
    lv_obj_set_style_bg_color(keys, lv_color_hex(0x22384a), LV_PART_ITEMS);
    lv_obj_set_style_text_color(keys, lv_color_white(), LV_PART_ITEMS);
    lv_obj_set_style_text_font(keys, &katmed_font_14, LV_PART_ITEMS);
    lv_obj_add_event_cb(keys, key_press, LV_EVENT_VALUE_CHANGED, NULL);
    int info_x = landscape ? keys_w + 14 : round ? 50 : 20;
    int info_w = landscape ? ui.width - info_x - 8 :
                 round ? 140 : ui.width - 40;
    lv_obj_t *heading = label(ui.keypad, display_time_edit() ? T("Nachtzeit HH:MM") : edit==EDIT_SYSTEM_TIME ? "YYYYMMDDHHMM Berlin" : round ?
          (edit == EDIT_NEXT_TIME ? "HH:MM" : edit == EDIT_MEDICATION ? T("Medikamente") : T("Bilder")) :
          edit == EDIT_NEXT_TIME ? T("Nächste Zeit HH:MM") :
          edit == EDIT_MEDICATION ? T("Medikamente: Stunden") : T("Bilder: Stunden"),
          info_w);
    lv_obj_set_pos(heading, info_x, landscape ? 8 : round ? 36 : 8);
    if (round) lv_obj_set_width(heading, 76);
    ui.entry_label = label(ui.keypad, "_", info_w);
    if (round) {
        lv_obj_set_width(ui.entry_label, 64);
        /* Keep long configured hour values on one readable line, above preview. */
        lv_label_set_long_mode(ui.entry_label, LV_LABEL_LONG_SCROLL_CIRCULAR);
    }
    lv_obj_set_pos(ui.entry_label, round ? info_x + 76 : info_x,
                   landscape ? 38 : round ? 36 : 27);
    ui.preview_label = label(ui.keypad, "", info_w);
    lv_obj_set_style_text_font(ui.preview_label, &katmed_font_10, 0);
    lv_obj_set_pos(ui.preview_label, info_x, landscape ? 62 : round ? 56 : 47);
    if(edit==EDIT_SYSTEM_TIME) {
        lv_obj_set_style_text_font(heading,&katmed_font_12,0);
        lv_obj_set_width(heading,info_w);
        if(round) {
            lv_obj_set_pos(heading,info_x,30);
            lv_obj_set_width(ui.entry_label,info_w);
            lv_obj_set_pos(ui.entry_label,info_x,48);
            lv_obj_set_pos(ui.preview_label,info_x,70);
        }
    }
    int action_y = landscape ? ui.height - 49 : round ? 188 : ui.height - 62;
    int action_w = landscape || round ? (info_w - 4) / 2 : (ui.width - 44) / 2;
    lv_obj_t *save = button(ui.keypad, T("Speichern"), action_w, 30, save_edit, NULL);
    lv_obj_set_pos(save, info_x, action_y);
    lv_obj_t *cancel = button(ui.keypad, T("Abbrechen"), action_w, 30, cancel_edit, NULL);
    lv_obj_set_pos(cancel, info_x + action_w + 4, action_y);
    lv_obj_set_width(lv_obj_get_child(save, 0), action_w - 2);
    lv_obj_set_width(lv_obj_get_child(cancel, 0), action_w - 2);
    lv_obj_set_style_text_font(lv_obj_get_child(save, 0), &katmed_font_12, 0);
    lv_obj_set_style_text_font(lv_obj_get_child(cancel, 0), &katmed_font_12, 0);
    refresh_entry();
}

static void edit_button(lv_event_t *event)
{
    open_edit((EditKind)(intptr_t)lv_event_get_user_data(event));
}

static unsigned orientation_selection(void)
{
    return ui.services.orientation_auto_available &&
           ui.services.orientation_automatic &&
           ui.services.orientation_automatic(ui.services.context) ? 4u :
           (unsigned)ui.local.orientation;
}

/* Project accepted state into the existing submenu, without sending requests. */
static void sync_settings_options(void)
{
    lv_obj_t *matrix = ui.settings_options;
    if (!matrix) return;
    /* btn_id_sel also belongs to LVGL's live press/release tracking. Publishing
     * the accepted model while held must not replace the user's pending hit. */
    if (lv_obj_is_pressed(matrix)) return;
    const unsigned current = ui.settings_menu == SETTINGS_ROTATION ?
        orientation_selection() : (unsigned)ui.state.settings.rotation;
    const unsigned count = ui.settings_menu == SETTINGS_ROTATION ?
        (ui.services.orientation_auto_available ? 5u : 4u) : (unsigned)ROTATION_RANDOM + 1u;
    if (current >= count) return;
    bool matches = lv_buttonmatrix_get_selected_button(matrix) == current;
    for (unsigned i = 0; i < count && matches; ++i)
        matches = lv_buttonmatrix_has_button_ctrl(matrix, i,
                      LV_BUTTONMATRIX_CTRL_CHECKED) == (i == current);
    if (matches) return;
    lv_buttonmatrix_clear_button_ctrl_all(matrix, LV_BUTTONMATRIX_CTRL_CHECKED);
    lv_buttonmatrix_set_selected_button(matrix, current);
    lv_buttonmatrix_set_button_ctrl(matrix, current, LV_BUTTONMATRIX_CTRL_CHECKED);
}

static void option_selected(lv_event_t *event)
{
    lv_obj_t *matrix = lv_event_get_current_target(event);
    /* Native VALUE_CHANGED carries the button chosen for this event. Keep the
     * existing explicit/programmatic selection path when no parameter exists. */
    const uint32_t *button_id = lv_event_get_param(event);
    uint32_t selected = button_id ? *button_id : lv_buttonmatrix_get_selected_button(matrix);
    bool orientation = (intptr_t)lv_event_get_user_data(event) != 0;
    UiRequest request = {0};
    if (orientation) {
        if (selected == 4u && ui.services.orientation_auto_available)
            request.kind = UI_REQUEST_SET_ORIENTATION_AUTOMATIC;
        else {
            if (selected > ORIENTATION_270) return;
            request.kind = UI_REQUEST_SET_ORIENTATION;
            request.value.orientation = (Orientation)selected;
        }
    } else {
        if (selected > ROTATION_RANDOM) return;
        request.kind = UI_REQUEST_SET_ROTATION_MODE;
        request.value.rotation = (RotationMode)selected;
    }
    request_action(&request);
    /* Show the accepted model, including rejection/pending, not a speculative choice. */
    sync_settings_options();
}

static lv_obj_t *option_matrix(lv_obj_t *parent, const char *const map[],
                               int width, int rows, bool orientation)
{
    lv_obj_t *matrix = lv_buttonmatrix_create(parent);
    lv_buttonmatrix_set_map(matrix, map);
    lv_obj_set_size(matrix, width, rows * 32 + (rows - 1) * 5);
    lv_obj_set_style_pad_all(matrix, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_row(matrix, 5, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(matrix, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(matrix, 0, LV_PART_MAIN);
    lv_obj_set_style_bg_color(matrix, lv_color_hex(0x22384a), LV_PART_ITEMS);
    lv_obj_set_style_text_color(matrix, lv_color_white(), LV_PART_ITEMS);
    lv_obj_set_style_text_font(matrix, &katmed_font_14, LV_PART_ITEMS);
    for (int i = 0; i < rows; ++i)
        lv_buttonmatrix_set_button_ctrl(matrix, i,
            LV_BUTTONMATRIX_CTRL_CLICK_TRIG | LV_BUTTONMATRIX_CTRL_NO_REPEAT);
    const unsigned selected=orientation ? orientation_selection() :
                                          (unsigned)ui.state.settings.rotation;
    lv_buttonmatrix_set_one_checked(matrix, true);
    lv_buttonmatrix_set_button_ctrl_all(matrix, LV_BUTTONMATRIX_CTRL_CHECKABLE);
    if (selected < (unsigned)rows) {
        lv_buttonmatrix_set_selected_button(matrix, selected);
        lv_buttonmatrix_set_button_ctrl(matrix, selected, LV_BUTTONMATRIX_CTRL_CHECKED);
    }
    ui.settings_options = matrix;
    lv_obj_add_event_cb(matrix, option_selected, LV_EVENT_VALUE_CHANGED,
                        (void *)(intptr_t)orientation);
    return matrix;
}

static void style_highlight(void)
{
    for (int i = 0; i < 3; ++i) {
        if (!ui.style_options[i]) continue;
        lv_obj_set_style_bg_color(ui.style_options[i],
            i == (int)ui.pending_style ? lv_color_hex(0x286e86) : lv_color_hex(0x22384a), 0);
    }
}

static void style_select(lv_event_t *event)
{
    ui.pending_style = (ClockStyle)(intptr_t)lv_event_get_user_data(event);
    style_highlight();
}

static void style_cancel(lv_event_t *event)
{
    (void)event;
    if (ui.style_dialog) lv_obj_delete(ui.style_dialog);
    ui.style_dialog = NULL;
    ui.style_title = NULL;
    for (int i = 0; i < 3; ++i) ui.style_options[i] = NULL;
    if (ui.view == SETTINGS) build_settings();
}

static void style_save(lv_event_t *event)
{
    (void)event;
    UiRequest request = {.kind = UI_REQUEST_SET_CLOCK_STYLE};
    request.value.clock_style = ui.pending_style;
    UiSubmitResult result = request_action(&request);
    if (result == UI_SUBMIT_COMMITTED || result == UI_SUBMIT_QUEUED) style_cancel(NULL);
    else if (ui.style_title) lv_label_set_text(ui.style_title, result_text(result));
}

static void style_open(lv_event_t *event)
{
    (void)event;
    if (!ui.screen || ui.style_dialog) return;
    destroy_settings();
    ui.pending_style = ui.local.clock_style;
    if (ui.pending_style > ANALOG) ui.pending_style = DIGITAL_LARGE;
    bool round = ui.width == 240 && ui.height == 240;
    int width = round ? 170 : ui.width - 20;
    if (width > 240) width = 240;
    int height = round ? 170 : ui.height - 20;
    if (height > 200) height = 200;
    ui.style_dialog = lv_obj_create(ui.screen);
    lv_obj_set_size(ui.style_dialog, width, height);
    lv_obj_center(ui.style_dialog);
    lv_obj_set_style_bg_color(ui.style_dialog, lv_color_hex(0x101c27), 0);
    lv_obj_set_style_bg_opa(ui.style_dialog, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(ui.style_dialog, 0, 0);
    lv_obj_set_style_pad_all(ui.style_dialog, 0, 0);
    lv_obj_set_scrollable(ui.style_dialog, false);
    ui.style_title = label(ui.style_dialog, T("Uhrdesign wählen"), width - 12);
    lv_obj_set_pos(ui.style_title, 6, 4);
    const char *names[3] = {T("Digital groß"), T("Digital mit Datum"), T("Analog")};
    int option_h = height < 170 ? 25 : 30;
    int first_y = height < 170 ? 30 : 36;
    for (int i = 0; i < 3; ++i) {
        ui.style_options[i] = button(ui.style_dialog, names[i], width - 12,
                                     option_h, style_select, (void *)(intptr_t)i);
        lv_obj_set_pos(ui.style_options[i], 6, first_y + i * (option_h + 3));
    }
    style_highlight();
    int action_w = (width - 18) / 2;
    lv_obj_t *save = button(ui.style_dialog, T("Speichern"), action_w, 29,
                            style_save, NULL);
    lv_obj_t *cancel = button(ui.style_dialog, T("Abbrechen"), action_w, 29,
                              style_cancel, NULL);
    lv_obj_set_pos(save, 6, height - 35);
    lv_obj_set_pos(cancel, 12 + action_w, height - 35);
    lv_obj_set_width(lv_obj_get_child(save, 0), action_w - 2);
    lv_obj_set_width(lv_obj_get_child(cancel, 0), action_w - 2);
    lv_obj_set_style_text_font(lv_obj_get_child(save, 0), &katmed_font_12, 0);
    lv_obj_set_style_text_font(lv_obj_get_child(cancel, 0), &katmed_font_12, 0);
}

static void morse_open(lv_event_t *event)
{
    (void)event;
    if (!ui.screen || ui.view != SETTINGS) return;
#ifdef ESP_PLATFORM
    ui.morse_activation_ms = (uint64_t)esp_timer_get_time() / 1000u;
#else
    ui.morse_activation_ms = ui.clock.monotonic_ms;
#endif
    katmed_morse_start(&ui.morse, ui.morse_activation_ms);
    if (!ui.morse.active) return;
    ui.morse_start_contact = ui.touch_down;
    ui.view = MORSE;
    if (ui.settings) lv_obj_set_hidden(ui.settings, true);
    if (ui.morse_layer) {
        lv_obj_set_style_bg_color(ui.morse_layer, lv_color_white(), 0);
        ui.morse_shown_white = true;
        ui.morse_color_valid = true;
        lv_obj_set_hidden(ui.morse_layer, false);
        lv_obj_move_foreground(ui.morse_layer);
    }
}

static void status_button(lv_event_t *event)
{
    (void)event;
    retire_clock_for_menu();
    if (ui.feedback) lv_obj_set_hidden(ui.feedback, true);
    ui.grid.row = 2;
    ui.view = UI_VIEW_STATUS;
    destroy_menu();
    ui.status = lv_obj_create(ui.screen);
    ui.status_scroll_slot = ui.grid.row * 3 + ui.grid.column;
    lv_obj_set_size(ui.status, ui.width, ui.height);
    lv_obj_set_pos(ui.status, 0, 0);
    lv_obj_set_style_bg_color(ui.status, lv_color_hex(0x12212c), 0);
    lv_obj_set_style_bg_opa(ui.status, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(ui.status, 0, 0);
    lv_obj_set_style_pad_all(ui.status, ui.width == 240 ? 50 :
                            ui.height < 200 ? 6 : 10, 0);
    lv_obj_set_flex_flow(ui.status, LV_FLEX_FLOW_COLUMN);
    if (ui.height < 200) lv_obj_set_style_pad_row(ui.status, 2, 0);
    int row_w = ui.width - (ui.width == 240 ? 100 : 18) - 4;
    lv_obj_t *title = label(ui.status, T("Status"), row_w);
    if (ui.height < 200)
        lv_obj_set_style_text_font(title, &katmed_font_12, 0);
    if (ui.services.certificate_status) {
        ui.certificate_button = button(ui.status, T("Zertifikatsfingerabdruck"), row_w, 40,
                                       open_certificate_status, NULL);
        lv_obj_set_style_text_font(lv_obj_get_child(ui.certificate_button, 0), &katmed_font_12, 0);
    }
    update_status();
    restore_scroll(ui.status, ui.status_scroll_slot);
}

static void close_certificate_status(bool restore_status)
{
    if (!ui.certificate_content) return;
    atomic_store(&certificate_request, 0);
    if (ui.certificate_timer) lv_timer_delete(ui.certificate_timer);
    ui.certificate_timer = NULL;
    ui.certificate = (UiCertificateStatus){0};
    ui.certificate_content = NULL;
    ui.certificate_button = NULL;
    if (ui.status && lv_obj_is_valid(ui.status)) lv_obj_delete(ui.status);
    ui.status = NULL;
    ++ui.overlay_generation;
    if (ui.touch_down) ui.reject_contact = true;
    if (restore_status && ui.view == UI_VIEW_STATUS) status_button(NULL);
}

static lv_obj_t *certificate_label(const char *text, bool literal)
{
    const int width = lv_obj_get_width(ui.certificate_content) - 4;
    lv_obj_t *item = label(ui.certificate_content, text, width);
    lv_obj_set_style_text_font(item, &katmed_font_12, 0);
    if (literal) lv_obj_set_style_base_dir(item, LV_BASE_DIR_LTR, 0);
    return item;
}

static void certificate_status_timer(lv_timer_t *timer)
{
    (void)timer;
    update_certificate_status(ui.clock.monotonic_ms);
}

static void open_certificate_status(lv_event_t *event)
{
    (void)event;
    if (!ui.status || ui.view != UI_VIEW_STATUS || ui.certificate_content ||
        !ui.services.certificate_status || ui.state.alarm_active ||
        display_sleeping || ui.reset_stage || ui.certificate_serial == UINT_MAX)
        return;
    remember_scroll(ui.status, ui.status_scroll_slot);
    lv_obj_clean(ui.status);
    ui.certificate_button = NULL;
    lv_obj_set_layout(ui.status, LV_LAYOUT_NONE);
    lv_obj_set_scrollable(ui.status, false);
    lv_obj_set_style_pad_all(ui.status, 0, 0);
    ui.certificate_content = lv_obj_create(ui.status);
    const bool round = ui.width == 240 && ui.height == 240;
    /* The entire scroll viewport, including its corners, fits the circle. */
    const int x = round ? 48 : 10;
    const int y = round ? 40 : 10;
    lv_obj_t *content = ui.certificate_content;
    lv_obj_remove_style_all(content);
    lv_obj_set_pos(content, x, y);
    lv_obj_set_size(content, ui.width - 2 * x, ui.height - 2 * y);
    lv_obj_set_style_pad_all(content, 2, 0);
    lv_obj_set_style_pad_row(content, 3, 0);
    lv_obj_set_flex_flow(content, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(content, LV_DIR_VER);
    lv_obj_set_scroll_elastic(content, false);
    lv_obj_set_scroll_momentum(content, false);
    lv_obj_update_layout(content);
    certificate_label(T("Zertifikatsfingerabdruck"), false);
    certificate_label(T("nicht verfügbar"), false);
    ui.certificate_timer = lv_timer_create(certificate_status_timer, 50, NULL);
    if (!ui.certificate_timer) {
        close_certificate_status(true);
        return;
    }
    ui.certificate_opened_ms = ui.clock.monotonic_ms;
    atomic_store(&certificate_request, ++ui.certificate_serial);
}

static void render_certificate_status(const UiCertificateStatus *status)
{
    lv_obj_clean(ui.certificate_content);
    certificate_label(T("Zertifikatsfingerabdruck"), false);
    certificate_label(T("SHA-256"), true);
    static const char hex[] = {
        '0', '1', '2', '3', '4', '5', '6', '7', '8', '9', 'A', 'B', 'C', 'D', 'E', 'F'
    };
    char fingerprint[72];
    size_t length = 0;
    for (size_t i = 0; i < sizeof(status->sha256); ++i) {
        if (i && i % 4 == 0) fingerprint[length++] = '\n';
        fingerprint[length++] = hex[status->sha256[i] >> 4];
        fingerprint[length++] = hex[status->sha256[i] & 15u];
    }
    fingerprint[length] = '\0';
    certificate_label(fingerprint, true);
    certificate_label(T("Geräte-ID"), false);
    char id[17];
    snprintf(id, sizeof(id), "%012" PRIX64, status->device);
    certificate_label(id, true);
    certificate_label(status->interface == UI_CERTIFICATE_AP ? T("IPv4 (WLAN AP)") :
                                                            T("IPv4 (WLAN STA)"), true);
    certificate_label(status->ipv4, true);
    certificate_label(T("DNS-SAN"), true);
    certificate_label(status->dns_san, true);
    certificate_label(T("HTTP-Origin"), true);
    certificate_label(*status->origin ? status->origin : T("nicht verfügbar"), !!*status->origin);
}

static void update_certificate_status(uint64_t now)
{
    if (!ui.certificate_content) return;
    if (!ui.services.certificate_status || ui.reset_stage ||
        now < ui.certificate_opened_ms || now - ui.certificate_opened_ms >= 90000u) {
        close_certificate_status(true);
        return;
    }
    UiCertificateStatus current = {0};
    ui.services.certificate_status(ui.services.context, &current);
    if (current.request != ui_certificate_status_request()) {
        if (ui.certificate.request) close_certificate_status(true);
        return;
    }
    if (lv_tick_elaps(current.sampled_tick) >= CERTIFICATE_SAMPLE_MAX_AGE_MS) {
        if (ui.certificate.generation) close_certificate_status(true);
        return;
    }
    if (!ui.certificate.request) {
        ui.certificate = current;
        if (current.generation) render_certificate_status(&current);
    } else if (ui.certificate.generation != current.generation ||
               ui.certificate.origin_revision != current.origin_revision ||
               ui.certificate.device != current.device ||
               ui.certificate.interface != current.interface ||
               memcmp(ui.certificate.sha256, current.sha256, sizeof(current.sha256)) ||
               strcmp(ui.certificate.ipv4, current.ipv4) ||
               strcmp(ui.certificate.dns_san, current.dns_san) ||
               strcmp(ui.certificate.origin, current.origin)) {
        close_certificate_status(true);
    }
}

static void open_setup(lv_event_t *event) {
    (void)event;UiRequest request={.kind=UI_REQUEST_OPEN_SETUP};request_action(&request);
}
static void exit_setup(lv_event_t *event) {
    (void)event;UiRequest request={.kind=UI_REQUEST_EXIT_SETUP};request_action(&request);
}
static void toggle_night(lv_event_t *event)
{
    (void)event;KatmedDisplaySettings d=display_values();
    UiRequest request={.kind=UI_REQUEST_SET_NIGHT_ENABLED};request.value.display_value=!d.night_enabled;
    if(request_action(&request)==UI_SUBMIT_COMMITTED){destroy_settings();build_settings();}
}
static void copy_night(lv_event_t *event)
{
    (void)event;const UiRequest request={.kind=UI_REQUEST_COPY_NIGHT};
    if(request_action(&request)==UI_SUBMIT_COMMITTED)
        show_feedback(T("Lokal gespeichert; Mesh-Bestätigungen prüfen"));
}
static void update_night_status(void)
{
    if(!ui.night_status)return;
    if(ui.night_toggle){const KatmedDisplaySettings d=display_values();
        const char *text=d.night_enabled?T("Nachtmodus ausschalten"):T("Nachtmodus einschalten");
        lv_obj_t *label=lv_obj_get_child(ui.night_toggle,0);
        refresh_label_text(label, text);
    }
    KatmedNightCopyStatus status={0};
    if(ui.services.night_copy_status)ui.services.night_copy_status(ui.services.context,&status);
    char text[180];
    if(!status.local_saved)snprintf(text,sizeof(text),"%s",T("Noch keine globale Nachtkopie"));
    else if(!status.membership_known)snprintf(text,sizeof(text),"%s",T("Mesh-Ergebnis noch unbekannt"));
    else snprintf(text,sizeof(text),status.finished ?
        T("Mesh: %u/%u bestätigt, %u abgelehnt, %u ohne Bestätigung") :
        T("Mesh: %u/%u bestätigt, %u abgelehnt, %u offen"),
        status.acknowledged,status.expected,status.rejected,
        status.expected-status.acknowledged-status.rejected);
    refresh_label_text(ui.night_status, text);
}

static const lv_font_t *reset_caption_font(bool small)
{
    const lv_font_t *font = small ? &katmed_font_12 : &katmed_font_14;
#if !KATMED_APPSTORE_MAINTENANCE
    if (katmed_i18n_selected() != KATMED_LANG_AR) return font;
    static lv_font_t arabic_small, arabic_normal;
    lv_font_t *arabic = small ? &arabic_small : &arabic_normal;
    if (!arabic->line_height) {
        /* Arabic fallback glyphs require extra descender space in wrapped
         * reset labels. Grow the line below the existing glyph origin. */
        const int descender_space = small ? 2 : 3;
        *arabic = *font;
        arabic->line_height += descender_space;
        arabic->base_line += descender_space;
    }
    font = arabic;
#endif
    return font;
}

static void show_setup_address(const UiNetworkStatus *setup)
{
    const bool hidden = !setup->setup_open || !setup->ap_ip[0];
    char address[32] = {0};
    if (!hidden)
        snprintf(address, sizeof(address), "https://%s/", setup->ap_ip);
    refresh_label_text(ui.setup_address, address);
    if (lv_obj_is_hidden(ui.setup_address) != hidden)
        lv_obj_set_hidden(ui.setup_address, hidden);
}

static void build_settings(void)
{
    if (ui.reset_settings_suspended || notice_kind() == 3) return;
    retire_clock_for_menu();
    if (ui.settings) {
        lv_obj_set_hidden(ui.settings, false);
        const uint64_t second = ui.clock.monotonic_ms / 1000u;
        if (ui.setup_address && ui.setup_address_second != second && ui.services.network_status) {
            UiNetworkStatus setup = {0};
            ui.services.network_status(ui.services.context, &setup);
            show_setup_address(&setup);
            ui.setup_address_second = second;
        }
        return;
    }
    ui.settings = lv_obj_create(ui.screen);
    lv_obj_set_scroll_momentum(ui.settings, false);
    lv_obj_set_size(ui.settings, ui.width, ui.height);
    lv_obj_set_pos(ui.settings, 0, 0);
    lv_obj_set_style_bg_color(ui.settings, lv_color_hex(0x12212c), 0);
    lv_obj_set_style_bg_opa(ui.settings, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(ui.settings, 0, 0);
    lv_obj_set_style_border_width(ui.settings, 0, 0);
    lv_obj_set_style_pad_left(ui.settings, ui.width == 240 ? 50 : 9, 0);
    lv_obj_set_style_pad_right(ui.settings, ui.width == 240 ? 50 : 9, 0);
    lv_obj_set_style_pad_top(ui.settings, ui.width == 240 ? 38 : 8, 0);
    /* The final reset row needs room to scroll clear of the touch edge band. */
    lv_obj_set_style_pad_bottom(ui.settings, ui.width == 240 ? 38 :
                                ui.height < 200 ? 28 : 44, 0);
    lv_obj_set_flex_flow(ui.settings, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(ui.settings, 5, 0);
    lv_obj_set_style_text_font(ui.settings,&katmed_font_14,0);
    lv_obj_set_style_text_color(ui.settings,lv_color_white(),0);
    int row_w = ui.width - (ui.width == 240 ? 100 : 18) - 4;
    if (ui.settings_menu != SETTINGS_ROOT) {
        if (ui.settings_menu == SETTINGS_TIMES) {
            label(ui.settings, T("Zeiten"), row_w);
            button(ui.settings, T("Medikamente: Stunden"), row_w, 34, edit_button,
                   (void *)(intptr_t)EDIT_MEDICATION);
            button(ui.settings, T("Bilder: Stunden"), row_w, 34, edit_button,
                   (void *)(intptr_t)EDIT_IMAGE);
            button(ui.settings, T("Nächste Fälligkeit HH:MM"), row_w, 40, edit_button,
                   (void *)(intptr_t)EDIT_NEXT_TIME);
        } else if (ui.settings_menu == SETTINGS_LANGUAGES) {
            label(ui.settings, T("Sprachen"), row_w);
            static const struct { uint8_t id; const char *name; } languages[] = {
                {KATMED_LANG_EN, "English"}, {KATMED_LANG_DE, "Deutsch"},
                {KATMED_LANG_FR, "Français"}, {KATMED_LANG_NL, "Nederlands"},
                {KATMED_LANG_UK, "Українська"}, {KATMED_LANG_AR, "العربية"},
                {KATMED_LANG_ZH_HANS, "简体中文"}, {KATMED_LANG_ES, "Español"},
                {KATMED_LANG_JA, "日本語"}, {KATMED_LANG_BAR, "Ostfränkisch"},
                {KATMED_LANG_EO, "Esperanto"}, {KATMED_LANG_TLH_LATN, "tlhIngan Hol"},
            };
            for (size_t i = 0; i < sizeof(languages)/sizeof(languages[0]); ++i) {
                lv_obj_t *choice=button(ui.settings,languages[i].name,row_w,34,
                                        language_select,(void *)(intptr_t)languages[i].id);
                /* This literal remains Arabic even when another UI locale is
                 * selected, so it must take LVGL's normal shaping path too. */
                if(languages[i].id==KATMED_LANG_AR)
                    lv_label_set_text(lv_obj_get_child(choice,0),languages[i].name);
                if (languages[i].id==katmed_i18n_selected())
                    lv_obj_set_style_bg_color(choice,lv_color_hex(0x13708b),0);
            }
        } else if (ui.settings_menu == SETTINGS_ROTATION) {
            label(ui.settings, T("Rotation"), row_w);
            static const char *angle_map[] = {"0°", "\n", "90°", "\n",
                                              "180°", "\n", "270°", ""};
            static const char *auto_map[]={"0°","\n","90°","\n","180°","\n","270°","\n","",""};
            auto_map[8]=T("Automatisch");
            option_matrix(ui.settings, ui.services.orientation_auto_available ? auto_map : angle_map,
                          row_w, ui.services.orientation_auto_available ? 5 : 4, true);
        } else if (ui.settings_menu == SETTINGS_NIGHT) {
            label(ui.settings,T("Nachtmodus"),row_w);
            const KatmedDisplaySettings d=display_values();
            ui.night_toggle=button(ui.settings,d.night_enabled?T("Nachtmodus ausschalten"):T("Nachtmodus einschalten"),row_w,42,toggle_night,NULL);
            button(ui.settings,T("Nachtbeginn HH:MM"),row_w,40,edit_button,(void*)(intptr_t)EDIT_NIGHT_START);
            button(ui.settings,T("Nachtende HH:MM"),row_w,40,edit_button,(void*)(intptr_t)EDIT_NIGHT_END);
            button(ui.settings,T("Setze Nachtmodus global auf allen Geräten im Mesh"),row_w,90,copy_night,NULL);
            ui.night_status=label(ui.settings,"",row_w);update_night_status();
        } else if (ui.settings_menu == SETTINGS_PLAYBACK) {
            label(ui.settings, T("Diashow / Abspielreienfolge"), row_w);
            static const char *rotation_map[] = {"", "\n", "", "\n", "", ""};
            rotation_map[0]=T("Aus");rotation_map[2]=T("Nach Namen");rotation_map[4]=T("Zufall");
            option_matrix(ui.settings, rotation_map, row_w, 3, false);
        }
        restore_scroll(ui.settings, settings_scroll_slot());
        if (ui.feedback && !lv_obj_is_hidden(ui.feedback))
            lv_obj_move_foreground(ui.feedback);
        return;
    }
    label(ui.settings, T("Einstellungen"), row_w);
    ui.pairing_label = label(ui.settings, "", row_w);
    if (ui.pairing_code[0])
        lv_label_set_text_fmt(ui.pairing_label, T("Web-Code: %s"), ui.pairing_code);
    else lv_obj_set_hidden(ui.pairing_label, true);
    button(ui.settings, T("Seltsam"), row_w, 34, morse_open, NULL);
    button(ui.settings, T("Morsecode"), row_w, 34, interaction_open, NULL);
    label(ui.settings, T("Intervalle"), row_w);
    button(ui.settings, T("Zeiten"), row_w, 34, settings_submenu_button,
           (void *)(intptr_t)SETTINGS_TIMES);
    label(ui.settings, T("Sprachen"), row_w);
    button(ui.settings, T("Sprachen"), row_w, 34, settings_submenu_button,
           (void *)(intptr_t)SETTINGS_LANGUAGES);
    label(ui.settings, T("Rotation"), row_w);
    button(ui.settings, T("Rotation"), row_w, 34, settings_submenu_button,
           (void *)(intptr_t)SETTINGS_ROTATION);
    label(ui.settings, T("Diashow / Abspielreienfolge"), row_w);
    button(ui.settings, T("Diashow / Abspielreienfolge"), row_w, 48, settings_submenu_button,
           (void *)(intptr_t)SETTINGS_PLAYBACK);
    label(ui.settings, T("Uhrdesign"), row_w);
    button(ui.settings, T("Uhrdesign"), row_w, 34, style_open, NULL);
    label(ui.settings, T("Bilder"), row_w);
    lv_obj_t *import = button(ui.settings, T("Lade Bilder von URL/Github\nSpäter verfügbar"),
                              row_w, 48, NULL, NULL);
    lv_obj_add_state(import, LV_STATE_DISABLED);
    label(ui.settings,T("Einrichtung"),row_w);
    button(ui.settings,T("Datum und Uhrzeit"),row_w,40,edit_button,(void *)(intptr_t)EDIT_SYSTEM_TIME);
    UiNetworkStatus setup={0};
    if(ui.services.network_status)ui.services.network_status(ui.services.context,&setup);
    if(!setup.setup_open)
        button(ui.settings,T("Einrichtung öffnen"),row_w,40,open_setup,NULL);
    if(setup.setup_open) {
        label(ui.settings,setup.configured ?
            T("Einrichtung aktiv: Mesh pausiert. Speichern oder Einrichtung verlassen startet den Normalbetrieb neu.") :
            T("Ersteinrichtung aktiv: Gruppe im Web einrichten oder offline verlassen. Ohne sichere Gruppe bleibt Mesh aus."),row_w);
        lv_obj_t *access=label(ui.settings,"",row_w);
        lv_label_set_text_fmt(access,"%s\n%s",setup.setup_ssid,setup.setup_password);
        ui.setup_address = label(ui.settings, "", row_w);
        ui.setup_address_second = ui.clock.monotonic_ms / 1000u;
        show_setup_address(&setup);
        button(ui.settings,T("Einrichtung verlassen"),row_w,40,exit_setup,NULL);
        label(ui.settings,T("Einrichtung verlassen und ein normaler Neustart löschen keine Daten."),row_w);
    } else if (setup.offline_setup_exited)
        label(ui.settings,T("Einrichtung offline verlassen: Setup-AP aus. Mesh benötigt eine sichere Gruppe."),row_w);
    label(ui.settings,T("Helligkeit"),row_w);
    ui.brightness_percent=label(ui.settings,"",row_w);
    ui.brightness_slider=lv_slider_create(ui.settings);
    lv_obj_set_width(ui.brightness_slider,row_w);
    lv_obj_set_height(ui.brightness_slider,24);
    lv_obj_set_scrollable(ui.brightness_slider,false);
    lv_obj_set_gesture_bubble(ui.brightness_slider,false);
    lv_slider_set_range(ui.brightness_slider,1,100);
    const uint8_t brightness=display_values().brightness;
    lv_slider_set_value(ui.brightness_slider,brightness,LV_ANIM_OFF);
    lv_label_set_text_fmt(ui.brightness_percent,"%u%%",(unsigned)brightness);
    lv_obj_add_event_cb(ui.brightness_slider,brightness_changed,LV_EVENT_ALL,NULL);
    if(ui.brightness_pending)lv_obj_add_state(ui.brightness_slider,LV_STATE_DISABLED);
    label(ui.settings,T("Nachtmodus"),row_w);
    button(ui.settings,T("Nachtmodus einstellen"),row_w,40,settings_submenu_button,(void*)(intptr_t)SETTINGS_NIGHT);
    label(ui.settings, T("Reset"), row_w);
#if KATMED_APPSTORE_MAINTENANCE
    button(ui.settings, T("Werkseinstellungen zurücksetzen"), row_w, 42,
           reset_open, NULL);
#else
    lv_obj_t *reset = button(ui.settings, T("Werkseinstellungen zurücksetzen"),
                             row_w, LV_SIZE_CONTENT, reset_open, NULL);
    lv_obj_set_style_min_height(reset, 42, 0);
    if (katmed_i18n_selected() == KATMED_LANG_AR)
        lv_obj_set_style_text_font(lv_obj_get_child(reset, 0), reset_caption_font(false), 0);
#endif
    restore_scroll(ui.settings, settings_scroll_slot());
    if (ui.feedback && !lv_obj_is_hidden(ui.feedback))
        lv_obj_move_foreground(ui.feedback);
}

static void settings_submenu_button(lv_event_t *event)
{
    const SettingsMenu next=(SettingsMenu)(intptr_t)lv_event_get_user_data(event);
    if (next < SETTINGS_TIMES || next > SETTINGS_NIGHT) return;
    destroy_menu();
    ui.settings_menu=next;
    build_settings();
}

static void language_select(lv_event_t *event)
{
    const uint8_t language=(uint8_t)(intptr_t)lv_event_get_user_data(event);
    const UiRequest request={.kind=UI_REQUEST_SET_LANGUAGE,.value.language=language};
    const UiSubmitResult result=ui.services.submit
        ? ui.services.submit(ui.services.context,&request) : UI_SUBMIT_UNAVAILABLE;
    show_feedback(T(result_text(result)));
}

static void reset_dialog_press(lv_event_t *event)
{
    if (lv_event_get_code(event) == LV_EVENT_PRESSED)
        ui.reset_dialog_pressed = true;
}

static void reset_dialog_close(void)
{
    if (ui.reset_dialog) lv_obj_delete(ui.reset_dialog);
    ui.reset_dialog = NULL;
    ui.reset_dialog_pressed = false;
    ui.reset_settings_suspended = false;
    ui.reset_stage = 0;
    volatile char *token = ui.reset_token;
    for (size_t i = 0; i < sizeof(ui.reset_token); ++i) token[i] = '\0';
    ui.reset_token_length = 0;
}

static bool reset_abandon(void)
{
    if (!ui.reset_stage) return true;
    if (ui.services.reset_cancel &&
        !ui.services.reset_cancel(ui.services.context)) return false;
    reset_dialog_close();
    /* A finger held on the modal must release before it can act elsewhere. */
    ui.touch_armed = false;
    if (ui.touch_down) ui.reject_contact = true;
    ui.lv_blocked = true;
    return true;
}

bool ui_prepare_display_rebuild(void)
{
    return reset_abandon();
}

static void reset_cancel(lv_event_t *event)
{
    (void)event;
    if (!ui.reset_dialog_pressed) return;
    if (!reset_abandon()) {
        show_feedback(T("Abbruch konnte nicht gespeichert werden"));
        return;
    }
}

static void reset_execute(lv_event_t *event)
{
    (void)event;
    if (!ui.reset_dialog_pressed || ui.reset_stage != 2) return;
    const int result = ui.services.reset_confirm
        ? ui.services.reset_confirm(ui.services.context, ui.reset_token,
                                    ui.reset_token_length) : 2;
    if (result != 0 && result != 1) {
        ui.reset_dialog_pressed = false;
        show_feedback(T("Reset nicht verfügbar"));
        return;
    }
    reset_dialog_close();
    show_feedback(result == 0 ? T("Reset vorgemerkt") :
                               T("Bestätigung abgelaufen; bitte neu starten"));
}

static void reset_open(lv_event_t *event)
{
#if KATMED_APPSTORE_MAINTENANCE
    const bool alarm_blocks = ui.state.alarm_active && ui.state.start_reason != START_BOOT;
#else
    const bool alarm_blocks = ui.state.alarm_active;
#endif
    if (!ui.screen || alarm_blocks || ui.reset_dialog || !ui.services.reset_arm ||
        !ui.services.reset_cancel) {
        show_feedback(T("Reset nicht verfügbar"));
        return;
    }
#if !KATMED_APPSTORE_MAINTENANCE
    /* The opaque preparation tile replaces Settings in the LVGL pool.
     * Keep its scroll position so the ordinary render can restore it. */
    if (ui.settings) {
        ui.reset_settings_suspended = true;
        destroy_menu();
    }
#endif
    ui.reset_dialog = lv_obj_create(ui.screen);
    lv_obj_set_size(ui.reset_dialog, ui.width, ui.height);
    lv_obj_center(ui.reset_dialog);
    lv_obj_set_style_bg_color(ui.reset_dialog, lv_color_hex(0x172b38), 0);
    lv_obj_set_style_bg_opa(ui.reset_dialog, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(ui.reset_dialog, 12, 0);
    lv_obj_set_scrollable(ui.reset_dialog, false);
    lv_obj_set_flex_flow(ui.reset_dialog, LV_FLEX_FLOW_COLUMN);
#if KATMED_APPSTORE_MAINTENANCE
    label(ui.reset_dialog, T("C6 App-Testdaten-Wartung vorbereiten"), ui.width - 32);
    label(ui.reset_dialog, T("Nur App-Testdaten: vier katmed-Schlüssel und zwei Mesh-Namensdateien. Andere Daten bleiben erhalten. RESET drücken, während diese Kachel offen ist."), ui.width - 32);
#else
    lv_obj_t *title = label(ui.reset_dialog, T("Factory Reset vorbereiten"), ui.width - 32);
    lv_obj_set_style_text_font(title, reset_caption_font(false), 0);
    lv_obj_t *instruction_view = lv_obj_create(ui.reset_dialog);
    lv_obj_set_width(instruction_view, ui.width - 32);
    lv_obj_set_height(instruction_view, 1);
    lv_obj_set_flex_grow(instruction_view, 1);
    lv_obj_set_style_bg_opa(instruction_view, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(instruction_view, 0, 0);
    lv_obj_set_style_pad_all(instruction_view, 0, 0);
    lv_obj_set_scrollable(instruction_view, true);
    lv_obj_set_scroll_dir(instruction_view, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(instruction_view, LV_SCROLLBAR_MODE_ACTIVE);
    lv_obj_t *instruction = label(instruction_view,
          T("Um den Factory Reset durchzuführen, bitte die RESET-Taste links oben auf der Rückseite des Displays drücken, während diese Kachel offen ist."),
          ui.width - 32);
    lv_obj_set_style_text_font(instruction, reset_caption_font(false), 0);
#endif
    lv_obj_t *cancel = button(ui.reset_dialog, T("Abbrechen"), ui.width - 36,
                              42, reset_cancel, NULL);
#if !KATMED_APPSTORE_MAINTENANCE
    lv_obj_set_style_text_font(lv_obj_get_child(cancel, 0), reset_caption_font(false), 0);
#endif
    lv_obj_add_event_cb(cancel, reset_dialog_press, LV_EVENT_PRESSED, NULL);
    lv_obj_move_foreground(ui.reset_dialog);
    if (!ui.services.reset_arm(ui.services.context, event == NULL)) {
        reset_dialog_close();
        show_feedback(T("Resetvorbereitung nicht verfügbar"));
        return;
    }
    ui.reset_stage = 1;
}

bool ui_reset_offer_from_web(void)
{
#if KATMED_APPSTORE_MAINTENANCE
    return false;
#else
    if (ui.reset_dialog) return false;
    reset_open(NULL);
    return ui.reset_stage == 1;
#endif
}

void ui_reset_close_remote(void)
{
    if (ui.reset_dialog) reset_dialog_close();
}

void ui_reset_show_warning(void)
{
    if (!ui.screen || ui.reset_dialog || !ui.services.reset_prepare ||
        !ui.services.reset_confirm) return;
    size_t token_length = 0;
    if (!ui.services.reset_prepare(ui.services.context, ui.reset_token,
                                   sizeof(ui.reset_token), &token_length) ||
        token_length == 0 || token_length >= sizeof(ui.reset_token)) {
        reset_dialog_close();
        show_feedback(T("Resetbestätigung konnte nicht vorbereitet werden"));
        return;
    }
    ui.reset_token_length = token_length;
    ui.reset_stage = 2;
    ui.reset_dialog = lv_obj_create(ui.screen);
    lv_obj_set_size(ui.reset_dialog, ui.width - 16, ui.height - 24);
    lv_obj_center(ui.reset_dialog);
    lv_obj_set_style_bg_color(ui.reset_dialog, lv_color_hex(0x5b1a00), 0);
    lv_obj_set_style_bg_opa(ui.reset_dialog, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(ui.reset_dialog, lv_color_hex(0xff3d00), 0);
    lv_obj_set_style_border_width(ui.reset_dialog, 4, 0);
    lv_obj_set_style_radius(ui.reset_dialog, 8, 0);
    lv_obj_set_style_pad_all(ui.reset_dialog, 8, 0);
    lv_obj_set_scrollable(ui.reset_dialog, false);
    lv_obj_set_flex_flow(ui.reset_dialog, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(ui.reset_dialog, 5, 0);
    lv_obj_t *warning_view = lv_obj_create(ui.reset_dialog);
    lv_obj_set_width(warning_view, ui.width - 40);
    lv_obj_set_height(warning_view, 1);
    lv_obj_set_flex_grow(warning_view, 1);
    lv_obj_set_style_bg_opa(warning_view, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(warning_view, 0, 0);
    lv_obj_set_style_pad_all(warning_view, 0, 0);
    lv_obj_set_scrollable(warning_view, true);
    lv_obj_set_scroll_dir(warning_view, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(warning_view, LV_SCROLLBAR_MODE_ACTIVE);
    lv_obj_set_scroll_elastic(warning_view, false);
    lv_obj_set_scroll_momentum(warning_view, false);
    lv_obj_t *warning = label(warning_view,
#if KATMED_APPSTORE_MAINTENANCE
        T("WARNUNG: Nach Ihrer Bestätigung werden ausschließlich App-Testdaten gelöscht: katmed/state, mesh_history, names_ctl, names_view und zwei Mesh-Namensdateien. Bilder, Webzugang, Zertifikate und Gerätesicherheit bleiben erhalten. Ohne Bestätigung wird nichts gelöscht."),
#else
        T("WARNUNG: Löscht WLAN, Laufzeittexte, Mesh, Alarm/Verlauf, Webzugang, Zertifikate/ACME, Uploads und Cache. Firmware und Standardbilder bleiben. In einem privaten Build bleiben einkompilierte private Vorgaben erhalten."),
#endif
        ui.width - 40);
    lv_obj_set_style_text_color(warning, lv_color_white(), 0);
    lv_obj_set_style_text_font(warning, &katmed_font_14, 0);
    /* Keep both pixel dimensions on an exact 7:10 grid. */
    const int action_width = ((ui.width - 40) / 10) * 10;
    /* Leave enough warning text visible for a real swipe on the short
     * landscape panel while keeping the buttons' 7:10 size ratio. */
    const int action_height = ui.height < 200 ? 40 : 60;
    const int yes_width = action_width * 7 / 10;
    const int yes_height = action_height * 7 / 10;
    lv_obj_t *yes = button(ui.reset_dialog, T("Ja, zurücksetzen"),
                           action_width, action_height, reset_execute, NULL);
    lv_obj_t *no = button(ui.reset_dialog, T("Nein"),
                          action_width, action_height, reset_cancel, NULL);
    lv_obj_set_size(yes, yes_width, yes_height);
    lv_obj_t *yes_text = lv_obj_get_child(yes, 0);
    lv_obj_set_width(yes_text, yes_width - 8);
    lv_obj_set_style_text_font(yes_text, reset_caption_font(true), 0);
    lv_obj_center(yes_text);
    lv_obj_set_style_bg_color(yes, lv_color_hex(0xff3d00), LV_PART_MAIN);
    lv_obj_set_style_text_color(yes, lv_color_white(), LV_PART_MAIN);
    lv_obj_add_state(no, LV_STATE_FOCUSED);
    lv_obj_add_event_cb(yes, reset_dialog_press, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(no, reset_dialog_press, LV_EVENT_PRESSED, NULL);
    lv_obj_move_foreground(ui.reset_dialog);
}

#if KATMED_APPSTORE_MAINTENANCE
void ui_appmaint_show_status(unsigned status)
{
    static lv_obj_t *panel;
    if (!ui.screen || status > 2) return;
    if (panel) lv_obj_delete(panel);
    panel = lv_obj_create(ui.screen);
    lv_obj_set_size(panel, ui.width, ui.height);
    lv_obj_center(panel);
    lv_obj_set_style_bg_color(panel, lv_color_hex(0x172b38), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(panel, 12, 0);
    lv_obj_set_flex_flow(panel, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scrollable(panel, false);
    label(panel, T("C6 AppStore-Wartung"), ui.width - 32);
    if (status == 0) {
        label(panel, T("Lokale Vorbereitung möglich. Erst RESET, Warnung und ausdrückliche Bestätigung können die begrenzte Löschung starten."), ui.width - 32);
        lv_obj_t *start = button(panel, T("Wartung vorbereiten"), ui.width - 36,
                                  48, reset_open, NULL);
        (void)start;
    } else if (status == 1) {
        label(panel, T("Wartung angehalten. Keine weitere Löschung und kein normaler Start. Prüfbericht erforderlich."), ui.width - 32);
    } else {
        label(panel, T("Wartung abgeschlossen. Gerät angehalten; kein automatischer Neustart."), ui.width - 32);
    }
    lv_obj_move_foreground(panel);
}
#endif

/* Stable status rows avoid deleting/reallocating every label each second. */
static void status_label(uint32_t *next, const char *text, int width)
{
    lv_obj_t *item = lv_obj_get_child(ui.status, (int32_t)(*next)++);
    if (item) {
        refresh_label_text(item, text);
        return;
    }
    item = label(ui.status, text, width);
    if (ui.height < 200) lv_obj_set_style_text_font(item, &katmed_font_12, 0);
}

static void update_status(void)
{
    if (!ui.status || ui.certificate_content) return;
    uint32_t next = ui.certificate_button ? 2 : 1;
    int text_w = ui.width - (ui.width == 240 ? 100 : 20);
    char date[64], line[128];
    if (ui.pairing_code[0]) {
        snprintf(line, sizeof(line), T("Web-Code: %s"), ui.pairing_code);
        status_label(&next, line, text_w);
    }
    ClockSample last = ui.state.last_confirmation;
    bool has_last = ui.state.has_last_confirmation;
    if (!has_last && ui.services.last_confirmation)
        has_last = ui.services.last_confirmation(ui.services.context, &last);
    if (has_last && last.utc_valid)
        format_local(date, sizeof(date), (UtcInstant){true, last.utc_ms});
    else if (has_last) snprintf(date, sizeof(date), "%s", T("bestätigt, Uhrzeit unbekannt"));
    else snprintf(date, sizeof(date), "%s", T("nicht bekannt"));
    snprintf(line, sizeof(line), T("Letzte Gabe: %s"), date);
    status_label(&next, line, text_w);
    char hours[32];
    format_hours(hours, sizeof(hours), ui.state.settings.image_seconds);
    snprintf(line, sizeof(line), T("Bilderabstand: %s Stunden"), hours);
    status_label(&next, line, text_w);
    format_local(date, sizeof(date), ui.state.deadline.effective_utc);
    snprintf(line, sizeof(line), T("Nächster Alarm: %s"), date);
    status_label(&next, line, text_w);
    status_label(&next, ui.clock.quality == CLOCK_SYNCHRONIZED ? T("Uhr: synchronisiert") :
          ui.clock.quality == CLOCK_HOLDOVER ? T("Uhr: Zeit nicht synchronisiert") :
                                               T("Uhrzeit nicht verfügbar"), text_w);
    UiNetworkStatus network = {0};
    if (ui.services.network_status)
        ui.services.network_status(ui.services.context, &network);
    status_label(&next, !ui.services.network_status ? T("WLAN: unbekannt") :
                 !network.configured ? T("WLAN: nicht konfiguriert") :
                 network.connected ? T("WLAN: verbunden") : T("WLAN: getrennt"), text_w);
    snprintf(line, sizeof(line), T("Gerätename: %s%s"),
             network.device_name[0] ? network.device_name : "KatmedESP",
             network.device_name_uncertain ? T(" (Zuweisung unbestätigt)") : "");
    status_label(&next, line, text_w);
    if (!ui.services.network_status) snprintf(line, sizeof(line), "%s", T("Mesh-Funkkanal: unbekannt"));
    else if (!network.mesh_active) snprintf(line, sizeof(line), "%s", T("Mesh-Funkkanal: inaktiv"));
    else if (network.mesh_channel >= 1 && network.mesh_channel <= 14)
        snprintf(line, sizeof(line), T("Mesh-Funkkanal: %u"), network.mesh_channel);
    else snprintf(line, sizeof(line), "%s", T("Mesh-Funkkanal: unbekannt"));
    status_label(&next, line, text_w);
    const char *mesh_reason = (network.mesh_quality & 2u) ? T("Speicherfehler") :
        (network.mesh_quality & 1u) ? T("Speicher voll") :
        (network.mesh_quality & 8u) ? T("unvollständig") : T("Abgleich");
    if (!network.mesh_active) snprintf(line, sizeof(line), "%s", T("Mesh aktuell (inkl. Gerät): inaktiv"));
    else if (!network.mesh_current_valid) snprintf(line, sizeof(line), "%s", T("Mesh aktuell (inkl. Gerät): unbekannt"));
    else if (network.mesh_quality & (4u | 8u))
        snprintf(line, sizeof(line), T("Mesh aktuell (inkl. Gerät): mindestens %u (%s)"),
                 network.mesh_current_count, (network.mesh_quality & 8u) ? T("unvollständig") : T("Wiederaufbau"));
    else snprintf(line, sizeof(line), T("Mesh aktuell (inkl. Gerät): %u"), network.mesh_current_count);
    status_label(&next, line, text_w);
    if (!network.mesh_active) snprintf(line, sizeof(line), "%s", T("Mesh bisher erfasst (ab Einführung): inaktiv"));
    else if (!network.mesh_history_complete)
        snprintf(line, sizeof(line), T("Mesh bisher erfasst (ab Einführung): mindestens %u (%s)"),
                 network.mesh_history_count, mesh_reason);
    else snprintf(line, sizeof(line), T("Mesh bisher erfasst (ab Einführung): %u"), network.mesh_history_count);
    status_label(&next, line, text_w);
    snprintf(line, sizeof(line), "IP: %s", network.configured && network.connected && network.station_ip[0]
             ? network.station_ip : T("nicht verfügbar"));
    status_label(&next, line, text_w);
    snprintf(line, sizeof(line), "Gateway: %s", network.configured && network.connected && network.gateway[0]
             ? network.gateway : T("nicht verfügbar"));
    status_label(&next, line, text_w);
    snprintf(line, sizeof(line), "DNS-IP: %s", network.configured && network.connected && network.dns_ip[0]
             ? network.dns_ip : T("unbekannt"));
    status_label(&next, line, text_w);
    snprintf(line, sizeof(line), T("Zeitserver-IP (letzter lokaler Sync): %s"),
             network.configured && network.connected && network.sync_server_ip[0]
             ? network.sync_server_ip : T("unbekannt"));
    status_label(&next, line, text_w);
    if (network.ap_ip[0]) {
        snprintf(line, sizeof(line), "AP-IP: %s", network.ap_ip);
        status_label(&next, line, text_w);
    }
    const uint8_t pending = ui.services.pending_count
        ? ui.services.pending_count(ui.services.context) : 0;
    if (ui.state.confirmation_pending_sync || pending != 0) {
        status_label(&next, T("Bestätigung noch nicht synchronisiert"), text_w);
    }
    if (ui.shared_pending) {
        status_label(&next, T("Gemeinsame Änderung wird geprüft"), text_w);
    }
    if (ui.shared_result_status != 0) {
        status_label(&next, ui.shared_result_status > 0 ?
                     T("Letzte gemeinsame Änderung übernommen") :
                     ui.shared_result_status == -2 ?
                     T("Letzte gemeinsame Änderung unbestätigt") :
                     T("Letzte gemeinsame Änderung abgelehnt"), text_w);
    }
    if (ui.services.storage_ready && !ui.services.storage_ready(ui.services.context)) {
        status_label(&next, T("Speicher: nicht verfügbar"), text_w);
    }
    const bool divergent = ui.state.divergent ||
        (ui.services.durable_divergence && ui.services.durable_divergence(ui.services.context));
    if (divergent) {
        status_label(&next, T("Gruppenzustand weicht ab"), text_w);
    }
    const uint8_t conflicts = ui.services.conflict_count
        ? ui.services.conflict_count(ui.services.context) : 0;
    for (uint8_t i=0;i<conflicts;++i) {
        UiConflict conflict;
        if (!ui.services.conflict_at ||
            !ui.services.conflict_at(ui.services.context,i,&conflict)) continue;
        snprintf(line,sizeof(line),T("Nicht übernommen: Runde %llu/%llu, Ereignis %llu/%llu"),
                 (unsigned long long)conflict.round.origin.device,
                 (unsigned long long)conflict.round.ordinal,
                 (unsigned long long)conflict.id.device,
                 (unsigned long long)conflict.id.sequence);
        status_label(&next,line,text_w);
        if (conflict.occurred_at.utc_valid) {
            format_local(date,sizeof(date),(UtcInstant){true,conflict.occurred_at.utc_ms});
            snprintf(line,sizeof(line),T("Ereigniszeit: %s (%s)"),date,
                     conflict.occurred_at.quality==CLOCK_SYNCHRONIZED
                         ? T("synchronisiert") : T("nicht synchronisiert"));
        } else {
            snprintf(line,sizeof(line),T("Ereigniszeit: UTC unbekannt; Domäne %llu, ms %llu"),
                     (unsigned long long)conflict.occurred_at.domain,
                     (unsigned long long)conflict.occurred_at.monotonic_ms);
        }
        status_label(&next,line,text_w);
    }
    while (lv_obj_get_child_count(ui.status) > next)
        lv_obj_delete(lv_obj_get_child(ui.status, next));
}

void ui_clear_pairing_code(void)
{
    if (!ui.pairing_code[0]) return;
    volatile char *code = ui.pairing_code;
    for (size_t i = 0; i < sizeof(ui.pairing_code); ++i) code[i] = '\0';
    if (ui.pairing_label) {
        lv_label_set_text(ui.pairing_label, "");
        lv_obj_set_hidden(ui.pairing_label, true);
    }
    if (ui.status) update_status();
}

void ui_set_pairing_code(const char code[7])
{
    if (!code || code[6] != '\0') {
        ui_clear_pairing_code();
        return;
    }
    for (unsigned i = 0; i < 6; ++i) {
        if (code[i] < '0' || code[i] > '9') {
            ui_clear_pairing_code();
            return;
        }
    }
    if (memcmp(ui.pairing_code, code, 7) == 0) return;
    memcpy(ui.pairing_code, code, 7);
    if (ui.pairing_label) {
        lv_label_set_text_fmt(ui.pairing_label, T("Web-Code: %s"), ui.pairing_code);
        lv_obj_set_hidden(ui.pairing_label, false);
    }
    if (ui.status) update_status();
}

static void build_screen(int16_t width, int16_t height)
{
    close_certificate_status(false);
    remember_scroll_before_rebuild(ui.settings, settings_scroll_slot());
    remember_scroll_before_rebuild(ui.status, ui.status_scroll_slot);
    ui.clamped_scroll_panel = NULL;
    ui.page = ui.interaction_title = ui.send_button = NULL;
    ui.rx_layer = ui.notice = NULL;
    ui.overlay_key = 0;
    ++ui.overlay_generation;
    ui.rx_until = 0;
    ui.screen = lv_screen_active();
    lv_obj_set_style_base_dir(ui.screen,
                              katmed_i18n_selected() == KATMED_LANG_AR ? LV_BASE_DIR_RTL : LV_BASE_DIR_LTR,
                              0);
    ui.width = width;
    ui.height = height;
    ui.screen_orientation = ui.local.orientation;
    ui.background = NULL;
    ui.fallback = NULL;
    ui.clock_view = NULL;
    ui.alarm_bar = NULL;
    for (unsigned i = 0; i < ALARM_STRIPS; ++i) ui.alarm_strips[i] = NULL;
    ui.alarm_color_shown = false;
    ui.alarm_text = NULL;
    ui.settings = NULL;
    ui.settings_options = NULL;
    ui.reset_settings_suspended = false;
    ui.pairing_label = NULL;
    ui.setup_address = NULL;
    ui.status = NULL;
    ui.certificate_button = NULL;
    if(ui.brightness_slider)cancel_brightness_preview();
    ui.brightness_slider=ui.brightness_percent=NULL;
    ui.slider_contact=ui.lv_slider_contact=false;
    ui.keypad = NULL;
    ui.system_time_save_pending = false;
    ui.feedback = NULL;
    ui.morse_layer = NULL;
    ui.morse_color_valid = false;
    ui.entry_label = NULL;
    ui.preview_label = NULL;
    ui.style_dialog = NULL;
    ui.style_title = NULL;
    for (int i = 0; i < 3; ++i) ui.style_options[i] = NULL;
    ui.edit = EDIT_NONE;
    ui.preview_valid = false;
    ui.shown_clock_tick = INT64_MIN;
    lv_obj_clean(ui.screen);
    lv_obj_set_style_bg_color(ui.screen, lv_color_hex(0x343b42), 0);
    lv_obj_set_style_pad_all(ui.screen, 0, 0);
    ui.background = lv_image_create(ui.screen);
    lv_obj_set_pos(ui.background, 0, 0);
    ui.fallback = label(ui.screen, T("Bild nicht verfügbar"), width);
    lv_obj_set_size(ui.fallback, width, height);
    lv_obj_set_style_bg_color(ui.fallback, lv_color_hex(0x555e66), 0);
    lv_obj_set_style_bg_opa(ui.fallback, LV_OPA_COVER, 0);
    lv_obj_set_style_text_align(ui.fallback, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(ui.fallback);
    ui.image_requested = false;
    ui.image_retry_ms = 0;
    ui.alarm_bar = lv_obj_create(ui.screen);
    int alarm_y = height == 240 ? 30 : height == 320 ? 40 : 22;
    int alarm_end = height == 240 ? 210 : height == 320 ? 280 : 151;
    lv_obj_set_pos(ui.alarm_bar, 0, alarm_y);
    lv_obj_set_size(ui.alarm_bar, width, alarm_end - alarm_y);
    lv_obj_set_style_bg_color(ui.alarm_bar, lv_color_hex(0x1565c0), 0);
    lv_obj_set_style_bg_opa(ui.alarm_bar, 217, 0);
    lv_obj_set_style_border_width(ui.alarm_bar, 0, 0);
    lv_obj_set_style_radius(ui.alarm_bar, 0, 0);
    lv_obj_set_style_pad_all(ui.alarm_bar, 0, 0);
    lv_obj_set_hidden(ui.alarm_bar, true);
    for (unsigned i = 0; i < ALARM_STRIPS; ++i) {
        const int top = alarm_y + (alarm_end - alarm_y) * (int)i / (int)ALARM_STRIPS;
        const int bottom = alarm_y + (alarm_end - alarm_y) * (int)(i + 1u) / (int)ALARM_STRIPS;
        lv_obj_t *strip = lv_obj_create(ui.screen);
        ui.alarm_strips[i] = strip;
        lv_obj_set_pos(strip, 0, top);
        lv_obj_set_size(strip, width, bottom - top);
        lv_obj_set_style_bg_color(strip, lv_color_hex(0x1565c0), 0);
        lv_obj_set_style_bg_opa(strip, 217, 0);
        lv_obj_set_style_border_width(strip, 0, 0);
        lv_obj_set_style_radius(strip, 0, 0);
        lv_obj_set_style_pad_all(strip, 0, 0);
        lv_obj_set_hidden(strip, true);
    }
    ui.alarm_text = label(ui.screen, KATMED_DEFAULT_ALARM_TEXT, width == 240 ? 170 : width - 24);
    lv_obj_set_style_bg_color(ui.alarm_text, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(ui.alarm_text, LV_OPA_70, 0);
    lv_obj_set_style_text_align(ui.alarm_text, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_pad_all(ui.alarm_text, 5, 0);
    lv_obj_center(ui.alarm_text);
    lv_obj_set_hidden(ui.alarm_text, true);
    ui.feedback = label(ui.screen, "", width == 240 ? 170 : width - 16);
    lv_obj_set_style_bg_color(ui.feedback, lv_color_hex(0x1c2630), 0);
    lv_obj_set_style_bg_opa(ui.feedback, LV_OPA_90, 0);
    lv_obj_set_style_text_align(ui.feedback, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(ui.feedback, LV_ALIGN_BOTTOM_MID, 0, width == 240 ? -20 : -4);
    lv_obj_set_hidden(ui.feedback, true);
    ui.morse_layer = lv_obj_create(ui.screen);
    lv_obj_set_pos(ui.morse_layer, 0, 0);
    lv_obj_set_size(ui.morse_layer, width, height);
    lv_obj_set_style_bg_color(ui.morse_layer, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(ui.morse_layer, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(ui.morse_layer, 0, 0);
    lv_obj_set_style_radius(ui.morse_layer, 0, 0);
    lv_obj_set_style_pad_all(ui.morse_layer, 0, 0);
    lv_obj_set_scrollable(ui.morse_layer, false);
    lv_obj_set_clickable(ui.morse_layer, false);
    lv_obj_set_hidden(ui.morse_layer, true);
}

static void clock_move(void *obj, int32_t x)
{
    lv_obj_set_x((lv_obj_t *)obj, x);
}

static void animate_clock(bool opening)
{
    /* A reversal starts where the previous animation left the clock. */
    const int32_t start_x = ui.clock_view ? lv_obj_get_x(ui.clock_view) : -ui.width;
    if (opening && !ui.clock_view && ui.screen) {
        ui.clock_view = clock_view_create(ui.screen);
        ui.clock_initialized = false;
        ui.shown_clock_tick = INT64_MIN;
    }
    if (!ui.clock_view) return;
    lv_anim_delete(ui.clock_view, clock_move);
    if (opening) lv_obj_set_hidden(ui.clock_view, false);
    lv_anim_t anim;
    lv_anim_init(&anim);
    lv_anim_set_var(&anim, ui.clock_view);
    lv_anim_set_exec_cb(&anim, clock_move);
    lv_anim_set_values(&anim, start_x, opening ? 0 : -ui.width);
    lv_anim_set_duration(&anim, 200);
    lv_anim_start(&anim);
}

void ui_set_services(const UiServices *services)
{
    ui.services = services ? *services : (UiServices){0};
}

static bool interaction_input(KatmedInteractionInputKind kind, uint64_t target,
                              uint64_t impulse, uint64_t grant, uint64_t now)
{
    KatmedInteractionInput input = {.kind = kind, .menu_entry = ui.menu_entry,
        .contact_id = ui.active_contact, .target_id = target,
        .impulse_id = impulse, .grant_id = grant};
    return ui.services.interaction_input &&
        ui.services.interaction_input(ui.services.context, &input, now);
}

static int edge_size(void)
{
    int edge = ui.height / 10;
    return edge < 16 ? 16 : edge > 32 ? 32 : edge;
}

static bool at_edge(int y) { return y < edge_size() || y >= ui.height - edge_size(); }

static void interaction_cancel(uint64_t now)
{
    if (ui.send_contact)
        interaction_input(KATMED_INTERACTION_CANCEL, 0, 0, ui.interaction.grant_id, now);
    ui.send_contact = false;
    if (ui.page && ui.view == UI_VIEW_INTERACTION)
        lv_obj_set_style_bg_color(ui.page, lv_color_hex(0x101c27), 0);
}

static void delete_page(void)
{
    ui.emergency_button=NULL;
    if (ui.page) lv_obj_delete(ui.page);
    ui.page = ui.interaction_title = ui.send_button = NULL;
}

static void change_page(int horizontal, int vertical, uint64_t now)
{
    if (!reset_abandon()) return;
    if (ui.view == UI_VIEW_INTERACTION) {
        interaction_cancel(now);
        interaction_input(KATMED_INTERACTION_LEAVE, 0, 0, 0, now);
    }
    if (ui.keypad) cancel_edit(NULL);
    if (ui.style_dialog) style_cancel(NULL);
    destroy_settings();
    delete_page();
    ui_grid_move(&ui.grid, horizontal, vertical);
    UiView next = ui_grid_view(ui.grid);
    if (ui.view == CLOCK && next != CLOCK) animate_clock(false);
    ui.view = next;
    if (next == CLOCK) animate_clock(true);
    if (next == UI_VIEW_STATUS) status_button(NULL);
    else if (next == SETTINGS) build_settings();
    else build_page();
}

static void return_to_settings(uint64_t now)
{
    if (ui.view == UI_VIEW_INTERACTION) {
        interaction_cancel(now);
        interaction_input(KATMED_INTERACTION_LEAVE, 0, 0, 0, now);
        delete_page();
        if (ui.notice) lv_obj_delete(ui.notice);
        ui.notice = NULL;
        ++ui.overlay_generation;
    }
    if (ui.view == MORSE) {
        katmed_morse_stop(&ui.morse);
        if (ui.morse_layer) lv_obj_set_hidden(ui.morse_layer, true);
    }
    if (ui.clock_prompt_from_background) {
        cancel_edit(NULL);
        return;
    }
    if (ui.keypad) cancel_edit(NULL);
    if (ui.style_dialog) style_cancel(NULL);
    ui.grid = (UiGrid){1, 2};
    ui.view = SETTINGS;
    build_settings();
}

static void interaction_open(lv_event_t *event)
{
    (void)event;
    if (ui.view != SETTINGS) return;
    ++ui.menu_entry;
    if (!ui.menu_entry) ++ui.menu_entry;
    ui.active_contact = 0;
    ui.interaction_start_contact = true;
#ifdef ESP_PLATFORM
    ui.interaction_activation_ms = (uint64_t)esp_timer_get_time()/1000u;
#else
    ui.interaction_activation_ms = ui.clock.monotonic_ms;
#endif
    interaction_input(KATMED_INTERACTION_ENTER, 0, 0, 0, ui.interaction_activation_ms);
    destroy_settings();
    ui.view = UI_VIEW_INTERACTION;
}

static lv_obj_t *flat_layer(void)
{
    lv_obj_t *obj = lv_obj_create(ui.screen);
    lv_obj_set_pos(obj, 0, 0);
    lv_obj_set_size(obj, ui.width, ui.height);
    lv_obj_set_style_pad_all(obj, 0, 0);
    lv_obj_set_style_border_width(obj, 0, 0);
    lv_obj_set_style_radius(obj, 0, 0);
    lv_obj_set_scrollable(obj, false);
    lv_obj_set_clickable(obj, false);
    return obj;
}

static void build_page(void)
{
    if (ui.page) return;
    if (ui.view != UI_VIEW_PLACEHOLDER && ui.view != UI_VIEW_INTERACTION) return;
    ui.page = flat_layer();
    lv_obj_set_style_bg_opa(ui.page, ui.view == UI_VIEW_PLACEHOLDER ? LV_OPA_TRANSP : LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(ui.page, lv_color_hex(0x101c27), 0);
    bool round = ui.width == 240 && ui.height == 240;
    if (ui.view == UI_VIEW_PLACEHOLDER) {
        int w = round ? 150 : ui.width - 40;
        if (w > 180) w = 180;
        int h = ui.height < 200 ? 58 : 78;
        lv_obj_t *alarm = button(ui.page, "Alarm", w, h, NULL, NULL);
        ui.emergency_button=alarm;
        lv_obj_set_pos(alarm, (ui.width-w)/2, (ui.height-h)/2-12);
        lv_obj_set_style_bg_color(alarm, lv_color_hex(0xd01818), 0);
        lv_obj_set_style_radius(alarm, 30, 0);
        lv_obj_t *text = label(ui.page, T("Nur im Notfall. Drücken kostet!"), round ? 160 : ui.width-24);
        lv_obj_set_style_text_font(text, &katmed_font_12, 0);
        lv_obj_set_style_text_align(text, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_bg_color(text, lv_color_black(), 0);
        lv_obj_set_style_bg_opa(text, LV_OPA_70, 0);
        lv_obj_set_style_pad_all(text, 4, 0);
        lv_obj_set_style_radius(text, 8, 0);
        lv_obj_align(text, LV_ALIGN_CENTER, 0, h/2+14);
        return;
    }
    int upper = ui.height == 240 ? 136 : ui.height == 320 ? 180 : 94;
    ui.interaction_title = label(ui.page, T("Verbindung wird geprüft"), round ? 170 : ui.width-24);
    lv_obj_set_style_text_align(ui.interaction_title, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(ui.interaction_title, round ? 35 : 12, round ? 46 : 24);
    int available = ui.height-edge_size()-upper-4;
    int diameter = available < ui.width-24 ? available : ui.width-24;
    if (diameter > 96) diameter = 96;
    ui.send_button = button(ui.page, T("Senden"), diameter, diameter, NULL, NULL);
    lv_obj_set_pos(ui.send_button, (ui.width-diameter)/2, upper+2);
    lv_obj_set_style_radius(ui.send_button, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_text_font(lv_obj_get_child(ui.send_button, 0), &katmed_font_12, 0);
}

static bool send_hit(int x, int y)
{
    if (!ui.send_button || at_edge(y)) return false;
    int diameter = lv_obj_get_width(ui.send_button);
    int dx = x-lv_obj_get_x(ui.send_button)-diameter/2;
    int dy = y-lv_obj_get_y(ui.send_button)-diameter/2;
    return dx*dx+dy*dy <= diameter*diameter/4;
}

static unsigned notice_kind(void)
{
    if (ui.state.alarm_active || ui.reset_stage) return 0;
    if (ui.view == UI_VIEW_INTERACTION && ui.interaction.finish_prompt) return 1;
    if (ui.view == UI_VIEW_INTERACTION && ui.interaction.sender_finished) return 2;
    return ui.interaction.greeting_visible &&
        ui.clock.monotonic_ms < ui.interaction.greeting_until_ms ? 3 : 0;
}

static uint64_t notice_id(unsigned kind)
{
    return kind == 1 ? ui.interaction.prompt_id : kind == 2 ?
           ui.interaction.completion_id : kind == 3 ? ui.interaction.greeting_id : 0;
}

static void welcome_mask_delete(lv_event_t *event)
{
    free(lv_event_get_user_data(event));
}

static void update_interaction(uint64_t now)
{
    if (ui.interaction.overflow && !ui.interaction_overflow_shown && !ui.state.alarm_active) {
        show_feedback(T("Impulse: Speicher voll"));
        ui.interaction_loss_until_ms = ui.feedback_until_ms;
    }
    ui.interaction_overflow_shown = ui.interaction.overflow && !ui.state.alarm_active;
    if (ui.interaction_title) {
        const char *text = !ui.interaction.connected ? T("Mesh nicht verbunden") :
            !ui.interaction.synchronized ? T("Mesh wird abgeglichen") :
            ui.interaction.overflow ? T("Impulse: Speicher voll") :
            ui.interaction.owns_token ? T("Du sendest") :
            ui.interaction.mode == KATMED_INTERACTION_REQUESTING ? T("Anfrage läuft") :
            ui.interaction.sender_finished ? T("Absender ist fertig") :
            ui.interaction.can_request ? T("Bereit zum Senden") : T("Anderes Gerät sendet");
        refresh_label_text(ui.interaction_title, text);
    }
    if (ui.rx_authority != ui.interaction.authority_id ||
        ui.rx_generation != ui.interaction.authority_generation ||
        ((ui.rx_until || ui.rx_gap_until) && ui.rx_grant != ui.interaction.grant_id)) {
        ui.rx_until = ui.rx_gap_until = 0;
        ui.rx_authority = ui.interaction.authority_id;
        ui.rx_generation = ui.interaction.authority_generation;
    }
    if (ui.rx_until && now >= ui.rx_until) {
        ui.rx_until = 0;
        ui.rx_gap_until = now+50; /* retain a visible separation between completed impulses */
    }
    if (ui.send_button) {
        if (ui.interaction.owns_token || ui.interaction.can_request)
            lv_obj_remove_state(ui.send_button, LV_STATE_DISABLED);
        else lv_obj_add_state(ui.send_button, LV_STATE_DISABLED);
    }
    unsigned kind = notice_kind();
    uint64_t key = notice_id(kind);
    static unsigned previous_kind;
    if (key != ui.overlay_key || kind != previous_kind || (kind && !ui.notice)) {
        if (ui.touch_down) {
            interaction_cancel(now);
            ui.reject_contact = true;
        }
        ++ui.overlay_generation;
        ui.overlay_since_ms = now;
        ui.overlay_key = key;
        previous_kind = kind;
        if (ui.notice) lv_obj_delete(ui.notice);
        ui.notice = NULL;
        if (kind) {
            ui.notice = flat_layer();
            lv_obj_set_style_bg_color(ui.notice, lv_color_hex(0x12212c), 0);
            lv_obj_set_style_bg_opa(ui.notice, LV_OPA_COVER, 0);
            bool round = ui.width == 240;
            int w = round ? 170 : ui.width-20;
            if (kind == 3) {
                const char *word = "Telacore";
                const int title_y = round ? 40 : ui.height < 200 ? 18 : 44;
                lv_obj_t *text = label(ui.notice, T("Neues Gerät im Mesh"), w);
                lv_obj_set_style_text_align(text, LV_TEXT_ALIGN_CENTER, 0);
                lv_obj_t *welcome = label(ui.notice, T("Herzlich willkommen"), w);
                lv_obj_set_style_text_font(welcome, &katmed_font_12, 0);
                lv_obj_set_style_text_align(welcome, LV_TEXT_ALIGN_CENTER, 0);
                lv_obj_update_layout(ui.notice);
                const int text_h = lv_obj_get_height(text);
                int title_w = ui.width - 20;
                if (round) {
                    /* The title's upper edge is the narrowest C3 chord. */
                    const int radius = ui.width / 2 - 3;
                    const int dy = ui.height / 2 - title_y;
                    int half = 0;
                    while ((half + 1) * (half + 1) + dy * dy <= radius * radius)
                        ++half;
                    title_w = 2 * half;
                }
                enum { MASK_W = 104, MASK_H = 32 };
                int content_bottom = ui.height - 12;
                if (round) {
                    const int radius = ui.width / 2 - 3;
                    int dy = 0;
                    while ((dy + 1) * (dy + 1) + (w / 2) * (w / 2) <= radius * radius)
                        ++dy;
                    content_bottom = ui.height / 2 + dy;
                }
                int title_h = content_bottom - title_y -
                    text_h - lv_obj_get_height(welcome) - 16;
                int scale = LV_MIN(title_w * 256 / MASK_W, title_h * 256 / MASK_H);
                lv_obj_t *canvas = NULL;
                const size_t mask_bytes = LV_CANVAS_BUF_SIZE(MASK_W, MASK_H, 8,
                                                             LV_DRAW_BUF_STRIDE_ALIGN);
                void *mask = scale > 256 ? malloc(mask_bytes) : NULL;
                if (mask) {
                    canvas = lv_canvas_create(ui.notice);
                    if (canvas && lv_obj_add_event_cb(canvas, welcome_mask_delete,
                                                      LV_EVENT_DELETE, mask)) {
                        lv_canvas_set_buffer(canvas, mask, MASK_W, MASK_H, LV_COLOR_FORMAT_A8);
                        if (lv_canvas_get_image(canvas)) {
                            memset(mask, 0, mask_bytes);
                            lv_layer_t layer;
                            lv_canvas_init_layer(canvas, &layer);
                            lv_draw_label_dsc_t draw;
                            lv_draw_label_dsc_init(&draw);
                            draw.text = word;
                            draw.font = &katmed_font_26;
                            draw.color = lv_color_white();
                            draw.text_static = 1;
                            const lv_area_t area = {2, 0, MASK_W - 1, MASK_H - 1};
                            lv_draw_label(&layer, &draw, &area);
                            lv_canvas_finish_layer(canvas, &layer);
                            bool drawn = false;
                            const lv_image_dsc_t *image = lv_canvas_get_image(canvas);
                            for (int y = 0; y < MASK_H && !drawn; ++y)
                                for (int x = 0; x < MASK_W && !drawn; ++x)
                                    drawn = image->data[y * image->header.stride + x] != 0;
                            if (drawn) {
                                lv_obj_set_style_image_recolor(canvas, lv_color_white(), 0);
                                lv_obj_set_style_image_recolor_opa(canvas, LV_OPA_COVER, 0);
                                lv_image_set_pivot(canvas, MASK_W / 2, 0);
                                lv_image_set_scale(canvas, (uint32_t)scale);
                                lv_obj_set_pos(canvas, (ui.width - MASK_W) / 2, title_y);
                            } else {
                                lv_obj_delete(canvas);
                                canvas = NULL;
                            }
                        } else {
                            lv_obj_delete(canvas);
                            canvas = NULL;
                        }
                    } else {
                        if (canvas) lv_obj_delete(canvas);
                        free(mask);
                        canvas = NULL;
                    }
                }
                if (!canvas) {
                    lv_obj_t *title = label(ui.notice, word, title_w);
                    lv_label_set_long_mode(title, LV_LABEL_LONG_CLIP);
                    lv_obj_set_style_text_font(title, &katmed_font_26, 0);
                    lv_obj_set_style_text_align(title, LV_TEXT_ALIGN_CENTER, 0);
                    lv_obj_set_pos(title, (ui.width - title_w) / 2, title_y);
                    scale = 256;
                }
                const int text_y = title_y + (MASK_H * scale + 255) / 256 + 8;
                lv_obj_set_pos(text, (ui.width-w)/2, text_y);
                lv_obj_set_pos(welcome, (ui.width-w)/2,
                               text_y + text_h + 8);
            } else {
                lv_obj_t *title = label(ui.notice, kind == 1 ? T("Fertig?") :
                                       T("Absender ist fertig"), w);
                lv_obj_set_style_text_align(title, LV_TEXT_ALIGN_CENTER, 0);
                lv_obj_set_style_text_font(title, &katmed_font_14, 0);
                lv_obj_set_pos(title, (ui.width-w)/2, ui.height/2-55);
                lv_obj_t *yes = button(ui.notice, kind == 1 ? T("Ja") : "OK", 62, 32, NULL, NULL);
                lv_obj_set_pos(yes, ui.width/2-(kind == 1 ? 68 : 31), ui.height/2+15);
                if (kind == 1) {
                    lv_obj_t *more = button(ui.notice, T("Weiter"), 62, 32, NULL, NULL);
                    lv_obj_set_pos(more, ui.width/2+6, ui.height/2+15);
                }
            }
        }
    }
    if (ui.page && ui.view == UI_VIEW_INTERACTION) {
        bool sending = ui.send_contact && ui.touch_down && ui.interaction.owns_token &&
            ui.interaction.key_down && ui.interaction.connected && ui.interaction.synchronized &&
            ui.interaction.menu_entry == ui.menu_entry && !ui.state.alarm_active && !kind;
        const lv_color_t color = lv_color_hex(sending ? 0x87cefa : 0x101c27);
        if (!lv_color_eq(lv_obj_get_style_bg_color(ui.page, LV_PART_MAIN), color))
            lv_obj_set_style_bg_color(ui.page, color, LV_PART_MAIN);
    }
    const bool receiving_authority = ui.interaction.connected && ui.interaction.synchronized;
    const bool may_receive = receiving_authority && !ui.state.alarm_active &&
        !ui.interaction.owns_token;
    const bool live_white = may_receive && ui.interaction.receive_white &&
        now < ui.interaction.receive_until_ms;
    if (live_white) {
        /* A newer live pulse supersedes an older replay and its trailing gap. */
        ui.rx_until = ui.rx_gap_until = 0;
    }
    bool white = live_white || (may_receive && now < ui.rx_until);
    if (receiving_authority && !white && now >= ui.rx_gap_until && ui.interaction.impulse_count) {
        KatmedInteractionImpulse impulse = ui.interaction.impulses[0];
        if (interaction_input(KATMED_INTERACTION_CONSUME_IMPULSE, 0,
                              impulse.impulse_id, impulse.grant_id, now) &&
            !ui.state.alarm_active && now < impulse.valid_until_ms) {
            ui.rx_grant = impulse.grant_id;
            ui.rx_impulse = impulse.impulse_id;
            uint32_t duration = impulse.duration_ms < 50 ? 50 : impulse.duration_ms;
            ui.rx_until = now+duration;
            if (ui.rx_until > impulse.valid_until_ms) ui.rx_until = impulse.valid_until_ms;
            white = true;
        }
    }
    if (ui.state.alarm_active || !receiving_authority) {
        white = false;
        ui.rx_until = 0;
    }
    const bool show_rx = white && ui.view != MORSE && !ui.reset_stage;
    if (show_rx && !ui.rx_layer) {
        ui.rx_layer = flat_layer();
        lv_obj_set_style_bg_color(ui.rx_layer, lv_color_white(), 0);
        lv_obj_set_style_bg_opa(ui.rx_layer, LV_OPA_COVER, 0);
    }
    if (show_rx) {
        lv_obj_set_height(ui.rx_layer, ui.view == UI_VIEW_INTERACTION ?
            (ui.height == 240 ? 136 : ui.height == 320 ? 180 : 94) : ui.height);
    }
    if (ui.rx_layer) lv_obj_set_hidden(ui.rx_layer, !show_rx);
    /* Position layers from front to back so a steady overlap stays in place. */
    int32_t front = (int32_t)lv_obj_get_child_count(ui.screen) - 1;
    if (!ui.state.alarm_active && ui.feedback && now < ui.interaction_loss_until_ms)
        lv_obj_move_to_index(ui.feedback, front--);
    if (ui.notice) lv_obj_move_to_index(ui.notice, front--);
    if (show_rx) lv_obj_move_to_index(ui.rx_layer, front);
}

bool ui_lvgl_touch_allowed(bool down, int16_t x, int16_t y, bool valid, uint64_t now)
{
    (void)now;
    if(wake_quarantine || display_sleeping){
        if(valid && !down && !display_sleeping){wake_quarantine=false;ui.lv_contact=false;ui.lv_blocked=false;return false;}
        ui.lv_blocked=true;return false;
    }
    if (!valid) { ui.lv_blocked = true; return false; }
    if (!down) {
        bool allowed = !ui.lv_blocked && ui.lv_overlay_generation == ui.overlay_generation;
        ui.lv_contact = false;
        ui.lv_slider_contact=false;
        ui.lv_blocked = false;
        return allowed;
    }
    if (!ui.lv_contact) {
        ui.lv_contact = true;
        ui.lv_start_x = x; ui.lv_start_y = y;
        ui.lv_slider_contact=brightness_hit(x,y);
        ui.lv_overlay_generation = ui.overlay_generation;
#if KATMED_APPSTORE_MAINTENANCE
        const bool maintenance_notice = ui.state.alarm_active &&
            ui.state.start_reason == START_BOOT;
#endif
        ui.lv_blocked = !ui.reset_stage &&
            (
#if KATMED_APPSTORE_MAINTENANCE
             (ui.state.alarm_active && !maintenance_notice) ||
#else
             ui.state.alarm_active ||
#endif
             notice_kind() ||
             ui.view == MORSE || ui.view == UI_VIEW_INTERACTION || at_edge(y) ||
#if KATMED_APPSTORE_MAINTENANCE
             (ui.view != SETTINGS && ui.view != UI_VIEW_STATUS && !maintenance_notice));
#else
             (ui.view != SETTINGS && ui.view != UI_VIEW_STATUS));
#endif
    }
    if (ui.lv_overlay_generation != ui.overlay_generation ||
        (!ui.lv_slider_contact && abs(x-ui.lv_start_x) >= 40 && abs(x-ui.lv_start_x) >= 2*abs(y-ui.lv_start_y)))
        ui.lv_blocked = true;
    return !ui.lv_blocked;
}

UiView ui_current_view(void)
{
    return ui.view;
}

static void finish_morse_start_contact(void)
{
    ui.morse_start_contact = false;
    ui.touch_down = false;
    ui.reject_contact = false;
    ui.touch_armed = true;
}

void ui_touch_sample(bool touched, int16_t x, int16_t y,
                     bool valid, uint64_t monotonic_ms)
{
    if (ui.reset_stage) return;
    unsigned modal = notice_kind();
    if (modal) {
        if (!valid) { ui.reject_contact = true; ui.overlay_contact = false; return; }
        if (touched) {
            if (!ui.touch_down) {
                ui.touch_down = true;
                ui.overlay_contact = ui.touch_armed && monotonic_ms > ui.overlay_since_ms;
                ui.start_x = x; ui.start_y = y; ui.down_ms = monotonic_ms;
            }
            ui.last_x = x; ui.last_y = y;
            if (abs(x-ui.start_x) >= 20 || abs(y-ui.start_y) >= 20)
                ui.reject_contact = true;
        } else {
            if (ui.view == UI_VIEW_INTERACTION && ui.touch_down && ui.overlay_contact &&
                monotonic_ms >= ui.down_ms+30 && monotonic_ms <= ui.down_ms+1000 &&
                ui.last_x-ui.start_x >= 40 &&
                ui.last_x-ui.start_x >= 2*abs(ui.last_y-ui.start_y)) {
                ui.touch_down = ui.overlay_contact = ui.reject_contact = false;
                ui.touch_armed = true;
                return_to_settings(monotonic_ms);
                return;
            }
            bool tap = ui.touch_down && ui.overlay_contact && !ui.reject_contact &&
                monotonic_ms >= ui.down_ms+30 && monotonic_ms <= ui.down_ms+600;
            if (tap) {
                KatmedInteractionInputKind kind = KATMED_INTERACTION_DISMISS_GREETING;
                bool hit = modal == 3;
                if (modal != 3 && ui.last_y >= ui.height/2+15 &&
                    ui.last_y < ui.height/2+47) {
                    if (modal == 2) {
                        hit = abs(ui.last_x-ui.width/2) <= 31;
                        kind = KATMED_INTERACTION_ACK_FINISHED;
                    } else if (ui.last_x >= ui.width/2-68 && ui.last_x < ui.width/2-6) {
                        hit = true; kind = KATMED_INTERACTION_FINISH;
                    } else if (ui.last_x >= ui.width/2+6 && ui.last_x < ui.width/2+68) {
                        hit = true; kind = KATMED_INTERACTION_CONTINUE;
                    }
                }
                if (hit) interaction_input(kind, notice_id(modal), 0,
                                           ui.interaction.grant_id, monotonic_ms);
            }
            ui.touch_down = ui.overlay_contact = ui.reject_contact = false;
            ui.touch_armed = true;
        }
        return;
    }
    if (ui.view == UI_VIEW_INTERACTION && valid &&
        monotonic_ms <= ui.interaction_activation_ms) {
        if (!touched && ui.interaction_start_contact) {
            ui.interaction_start_contact = false;
            ui.touch_down = false;
            ui.touch_armed = true;
        }
        return;
    }
    if (ui.view == UI_VIEW_INTERACTION && ui.interaction_start_contact) {
        if (valid && !touched) {
            ui.interaction_start_contact = false;
            ui.touch_down = false;
            ui.touch_armed = true;
        }
        return;
    }
    if (ui.send_contact) {
        if (!valid || (touched && !send_hit(x, y))) {
            interaction_cancel(monotonic_ms);
            ui.reject_contact = true;
        } else if (!touched) {
            interaction_input(KATMED_INTERACTION_UP, 0, 0,
                              ui.interaction.grant_id, monotonic_ms);
            ui.send_contact = false;
            ui.touch_down = false;
            ui.touch_armed = true;
            if (ui.page && ui.view == UI_VIEW_INTERACTION)
                lv_obj_set_style_bg_color(ui.page, lv_color_hex(0x101c27), 0);
            return;
        } else return;
    }
    if (ui.view == MORSE && valid) {
        /* The board sampler can deliver an older queued sample after LVGL's
         * click-on-release callback has already started this mode. */
        if (monotonic_ms <= ui.morse_activation_ms) {
            if (!touched && ui.morse_start_contact)
                finish_morse_start_contact();
            return;
        }
        if (ui.morse_start_contact) {
            if (!touched) finish_morse_start_contact();
            return;
        }
        if (touched && !ui.touch_down) {
            ui.touch_down = true;
            ui.reject_contact = false;
            ui.start_x = ui.last_x = x;
            ui.start_y = ui.last_y = y;
            ui.down_ms = monotonic_ms;
            return;
        }
        if (touched) { ui.last_x=x; ui.last_y=y; return; }
        if (!touched) {
            if (ui.touch_down) {
                const int dx=ui.last_x-ui.start_x, dy=ui.last_y-ui.start_y;
                const uint64_t duration=monotonic_ms-ui.down_ms;
                const bool valid_contact=!ui.reject_contact;
                ui.touch_down=false;
                ui.reject_contact=false;
                if (valid_contact && duration>=30 && duration<=1000 && dx>=40 && dx>=2*abs(dy))
                    return_to_settings(monotonic_ms);
                else if (valid_contact && duration>=30 && duration<=600 && abs(dx)<20 && abs(dy)<20) {
                    katmed_morse_stop(&ui.morse);
                    ui.view=BACKGROUND;ui.grid=(UiGrid){1,1};
                    if (ui.morse_layer) lv_obj_set_hidden(ui.morse_layer, true);
                }
            }
            ui.touch_armed = true;
            return;
        }
        return;
    }
    if (!valid) {
        if(ui.brightness_slider)cancel_brightness_preview();
        if (ui.touch_down) ui.reject_contact = true;
        else ui.touch_armed = false;
        return;
    }
    if (!touched) {
        if (!ui.touch_down) {
            ui.touch_armed = true;
            return;
        }
        ui.touch_down = false;
        if(ui.slider_contact){ui.slider_contact=false;ui.touch_armed=true;return;}
        if (ui.reject_contact) {
            ui.reject_contact = false;
            ui.reject_confirm_motion = false;
            ui.touch_armed = true;
            return;
        }
        if (monotonic_ms < ui.down_ms) return;
        uint64_t duration = monotonic_ms - ui.down_ms;
        int dx = (int)ui.last_x - ui.start_x;
        int dy = (int)ui.last_y - ui.start_y;
        if (duration < 30 || duration > 1000) return;
        if(ui.view==UI_VIEW_PLACEHOLDER && ui.emergency_button && duration<=600 && abs(dx)<20 && abs(dy)<20) {
            lv_area_t area;lv_obj_get_coords(ui.emergency_button,&area);
            if(ui.start_x>=area.x1 && ui.start_x<=area.x2 && ui.start_y>=area.y1 && ui.start_y<=area.y2 &&
                ui.last_x>=area.x1 && ui.last_x<=area.x2 && ui.last_y>=area.y1 && ui.last_y<=area.y2) {
                UiRequest emergency={.kind=UI_REQUEST_EMERGENCY};request_action(&emergency);return;
            }
        }
        if (ui.view == ALARM) {
            /* A deferred completion can refresh the owner model between the
             * two touch samples, before the next projection sees the change. */
            if (ui.state.alarm_active && same_round(ui.touched_alarm_round, ui.state.round) &&
                ui.touched_boot_alarm == (ui.state.start_reason == START_BOOT) &&
                !ui.confirmed_round && !ui.reject_confirm_motion &&
                duration <= 600 && abs(dx) < 20 && abs(dy) < 20) {
                UiRequest request = {.kind = ui.state.start_reason == START_BOOT
                    ? UI_REQUEST_DISMISS_BOOT : UI_REQUEST_CONFIRM};
                request_action(&request);
            }
            ui.reject_confirm_motion = false;
            return;
        }
        if (ui.certificate_content) {
            if (!ui.edge_contact && dx >= 40 && dx >= 2 * abs(dy))
                close_certificate_status(true);
            return;
        }
        if (ui.view == SETTINGS && ui.settings_menu != SETTINGS_ROOT && dx >= 40 &&
            dx >= 2 * abs(dy)) {
            /* A detail editor returns to its owning submenu first. */
            if (ui.keypad) { cancel_edit(NULL); return; }
            destroy_menu();
            ui.settings_menu = SETTINGS_ROOT;
            build_settings();
            return;
        }
        bool scrollable = ui.view == SETTINGS || ui.view == UI_VIEW_STATUS || ui.keypad || ui.style_dialog;
        if (dx>=40 && dx>=2*abs(dy) && (ui.keypad || ui.style_dialog || ui.view==UI_VIEW_INTERACTION)) {
            return_to_settings(monotonic_ms);
            return;
        }
        if ((!scrollable || ui.edge_contact) && abs(dy) >= 40 && abs(dy) >= 2*abs(dx)) {
            change_page(0, dy > 0 ? -1 : 1, monotonic_ms);
            return;
        }
        if (ui.edge_contact || ui.keypad || ui.style_dialog || ui.view == UI_VIEW_INTERACTION) return;
        if (abs(dx) >= 40 && abs(dx) >= 2 * abs(dy)) {
            change_page(dx < 0 ? 1 : -1, 0, monotonic_ms);
        }
        return;
    }
    if (!ui.touch_armed) {
        ui.reject_contact = true;
        ui.touch_down = true;
        return;
    }
    if (!ui.touch_down) {
        ui.touch_down = true;
        ui.reject_confirm_motion = false;
        ui.start_x = x;
        ui.start_y = y;
        ui.down_ms = monotonic_ms;
        ui.touched_alarm_round = (ui.view == ALARM && ui.state.alarm_active)
            ? ui.state.round : (AlarmRoundId){0};
        ui.touched_boot_alarm = ui.state.start_reason == START_BOOT;
        ui.edge_contact = at_edge(y);
        ui.slider_contact=brightness_hit(x,y);
        if (ui.view == UI_VIEW_INTERACTION && !ui.edge_contact && send_hit(x, y) &&
            (ui.interaction.can_request || ui.interaction.owns_token)) {
            ui.active_contact = ++ui.contact_sequence;
            ui.send_contact = interaction_input(KATMED_INTERACTION_DOWN, 0, 0,
                                                 ui.interaction.grant_id, monotonic_ms);
        }
    }
    if (abs((int)x - ui.start_x) >= 20 ||
        abs((int)y - ui.start_y) >= 20)
        ui.reject_confirm_motion = true;
    ui.last_x = x;
    ui.last_y = y;
}

static lv_color_t alarm_color(AlarmColor color)
{
    switch (color) {
    case ALARM_COLOR_YELLOW: return lv_color_hex(0xffc107);
    case ALARM_COLOR_RED: return lv_color_hex(0xd50000);
    case ALARM_COLOR_BLUE:
    default: return lv_color_hex(0x1565c0);
    }
}

static void set_bar_visible(lv_obj_t *bar, bool visible)
{
    if (!bar || lv_obj_is_hidden(bar) != visible) return;
    if (blink_metrics.pending_changes < UINT32_MAX) ++blink_metrics.pending_changes;
    lv_obj_set_hidden(bar, !visible);
}

static void update_alarm_bar(const AppState *state, const ClockSample *clock)
{
    AlarmAnimation animation;
    const bool timed = state->alarm_active &&
        app_alarm_animation(state, clock, &animation) == APP_OK;
    const AlarmColor color = timed ? animation.color : ALARM_COLOR_BLUE;
    const bool color_changed = !ui.alarm_color_shown || ui.shown_alarm_color != color;
    if (color_changed) {
        lv_color_t actual = alarm_color(color);
        lv_obj_set_style_bg_color(ui.alarm_bar, actual, 0);
        for (unsigned i = 0; i < ALARM_STRIPS; ++i)
            lv_obj_set_style_bg_color(ui.alarm_strips[i], actual, 0);
        ui.shown_alarm_color = color;
        ui.alarm_color_shown = true;
    }
    /* A foreign or unavailable clock never invents a new round phase. The
     * static blue fallback keeps the alarm and its text visibly present. */
    set_bar_visible(ui.alarm_bar, state->alarm_active && !timed);
    const int top = lv_obj_get_y(ui.alarm_bar);
    const int height = lv_obj_get_height(ui.alarm_bar);
    const bool c3_panel = lv_obj_get_width(ui.screen) == 240 &&
                          lv_obj_get_height(ui.screen) == 240;
    if (!timed || !c3_panel || color_changed)
        memset(&alarm_presentation, 0, sizeof(alarm_presentation));
    if (timed && c3_panel) {
        const uint64_t half_cycle = animation.cycle * 2u + (animation.phase_permyriad >= 5000u);
        const uint64_t previous = alarm_presentation.last_half_cycle;
        if (alarm_presentation.have_phase && half_cycle > previous) {
            const bool was_emptying = (previous & 1u) != 0;
            alarm_endpoint(was_emptying ? 0u : 5000u);
            /* A slow refresh may miss a complete cycle. Keep the first
             * full and empty boundaries in order, even after a long gap. */
            if (half_cycle - previous >= 2u)
                alarm_endpoint(was_emptying ? 5000u : 0u);
        }
        alarm_presentation.last_half_cycle = half_cycle;
        alarm_presentation.have_phase = true;
        if (alarm_presentation.pending) animation.phase_permyriad = alarm_presentation.endpoints[0];
        alarm_presentation.selected = alarm_presentation.pending != 0;
        alarm_presentation.debt_selected = alarm_presentation.selected;
    }
    unsigned fill = 0, erased = 0;
    if (timed) {
        if (animation.phase_permyriad < 5000u)
            fill = ((unsigned)animation.phase_permyriad * (unsigned)height + 4999u) / 5000u;
        else {
            fill = (unsigned)height;
            erased = ((unsigned)animation.phase_permyriad - 5000u) * (unsigned)height / 5000u;
        }
    }
    /* Keep the six bounded render objects, but move the leading/trailing
     * edge in pixels rather than jumping a whole 30-pixel C3 strip. */
    for (unsigned i = 0; i < ALARM_STRIPS; ++i) {
        unsigned start = (unsigned)height * i / ALARM_STRIPS;
        unsigned end = (unsigned)height * (i + 1u) / ALARM_STRIPS;
        if (start < erased) start = erased;
        if (end > fill) end = fill;
        bool visible = timed && end > start;
        lv_obj_t *strip = ui.alarm_strips[i];
        /* Layout coordinates can still describe the previous render. Compare
         * the requested styles so coalesced updates cannot retain a shrink. */
        if (visible && (lv_obj_get_style_y(strip, 0) != top + (int)start ||
                        lv_obj_get_style_height(strip, 0) != (int)(end - start))) {
            if (blink_metrics.pending_changes < UINT32_MAX) ++blink_metrics.pending_changes;
            lv_obj_set_pos(strip, 0, top + (int)start);
            lv_obj_set_height(strip, (int)(end - start));
        }
        set_bar_visible(strip, visible);
        /* The C3's 16-line partial SPI path can leave an interior band stale
         * after a missed panel transfer. Edge motion alone invalidates only
         * the moving strip, so repaint each visible part on the next tick.
         * Keep the six objects, phase, margins and other displays unchanged. */
        if (c3_panel && visible) lv_obj_invalidate(strip);
    }
    lv_obj_set_hidden(ui.alarm_text, !state->alarm_active);
}

static bool image_storage_unavailable(KatmedImageStatus status)
{
    return status == KATMED_IMAGE_UNAVAILABLE || status == KATMED_IMAGE_BUSY;
}

static void update_background_image(const AppState *state, const LocalSettings *local,
                                    const ClockSample *clock)
{
    const uint32_t image_id = ui.services.display_image
        ? ui.services.display_image(ui.services.context, state->image_id)
        : state->image_id;
    const bool new_target = !ui.image_requested || ui.image_target != image_id ||
                            ui.image_orientation != local->orientation;
    const bool local_image = (image_id & KATMED_DISPLAY_LOCAL_IMAGE) != 0;
    if (new_target) ui.image_refresh_retry = IMAGE_REFRESH_UNARMED;
    else if (lv_obj_is_hidden(ui.background)) {
        /* A decoder refresh can hide whichever source was presented last. */
        if (ui.fallback_refresh_retry == IMAGE_REFRESH_ARMED) {
            ui.fallback_refresh_retry = IMAGE_REFRESH_RETRIED;
            ui.fallback_image_retry_ms = clock->monotonic_ms + 1000;
        } else if (ui.image_refresh_retry == IMAGE_REFRESH_ARMED) {
            ui.image_refresh_retry = IMAGE_REFRESH_RETRIED;
            ui.image_retry_ms = clock->monotonic_ms + 1000;
        }
    }
    /* Without factory images, retry the same upload even when rotation is off. */
    const bool retry_local = !state->alarm_active &&
                             (state->settings.rotation != ROTATION_OFF || state->image_count == 0);
    const bool retry_due = ui.image_retry_ms && clock->monotonic_ms >= ui.image_retry_ms &&
                           (!local_image || retry_local);
    bool show_standard_fallback = ui.fallback_image_retry_ms &&
                                 clock->monotonic_ms >= ui.fallback_image_retry_ms;
    if (new_target || retry_due) {
        ui.image_retry_ms = 0;
        ui.fallback_image_retry_ms = 0;
        ui.fallback_refresh_retry = IMAGE_REFRESH_UNARMED;
        KatmedImageStatus status = katmed_images_present(ui.background, ui.fallback, image_id,
                                                         local->orientation);
        if (status == KATMED_IMAGE_OK && ui.image_refresh_retry == IMAGE_REFRESH_UNARMED)
            ui.image_refresh_retry = IMAGE_REFRESH_ARMED;
        show_standard_fallback = status != KATMED_IMAGE_OK && local_image;
        /* Explicit storage outages can recover. Ambiguous local I/O errors
         * get one retry per selection because the upload could be corrupt. */
        if (image_storage_unavailable(status) ||
            (local_image && new_target && status == KATMED_IMAGE_IO_ERROR))
            ui.image_retry_ms = clock->monotonic_ms + 1000;
        ui.image_target = image_id;
        ui.image_requested = true;
        ui.image_orientation = local->orientation;
    }
    if (show_standard_fallback) {
        KatmedImageStatus status = katmed_images_present(ui.background, ui.fallback, state->image_id,
                                                         local->orientation);
        if (status == KATMED_IMAGE_OK && ui.fallback_refresh_retry == IMAGE_REFRESH_UNARMED)
            ui.fallback_refresh_retry = IMAGE_REFRESH_ARMED;
        ui.fallback_image_retry_ms = image_storage_unavailable(status)
            ? clock->monotonic_ms + 1000 : 0;
    }
}

void ui_render(const AppState *state, const LocalSettings *local,
               UiView view, const ClockSample *clock)
{
    if(display_sleeping)return;
    if (!state || !local || !clock) return;
    lv_display_t *display = lv_display_get_default();
    const int16_t width = display ? (int16_t)lv_display_get_horizontal_resolution(display) : 0;
    const int16_t height = display ? (int16_t)lv_display_get_vertical_resolution(display) : 0;
    const bool language_rebuild = ui.applied_language != katmed_i18n_selected();
    const bool rebuild = display && (!ui.screen || ui.screen != lv_screen_active() ||
                         width != ui.width || height != ui.height ||
                         local->orientation != ui.screen_orientation || language_rebuild);
    if (rebuild && !ui_prepare_display_rebuild()) return;
    bool alarm_started = state->alarm_active && ui.view != ALARM;
    if (alarm_started) close_certificate_status(false);
    /* A due reminder can replace the boot notice within the ALARM view. */
    if (ui.reset_stage && state->alarm_active &&
        (alarm_started || state->start_reason != START_BOOT) && !reset_abandon()) return;
    bool round_changed = ui.have_state && ui.state.alarm_active && state->alarm_active &&
                         !same_round(ui.state.round, state->round);
    /* Mesh can apply a confirmation before this render. Compare the accepted
     * model with the active round that actually interrupted local Morse. */
    const bool remote_morse_confirmed = ui.morse_alarm_paused && ui.view == ALARM && ui.have_state &&
        ui.state.alarm_active && ui.state.start_reason != START_BOOT &&
        !state->alarm_active && state->has_last_confirmation &&
        same_round(ui.state.round, state->last_confirmed_round);
    if (round_changed || alarm_started || !state->alarm_active)
        memset(&alarm_presentation, 0, sizeof(alarm_presentation));
    if (round_changed && ui.touch_down) ui.reject_contact = true;
    if (round_changed) ui.morse_alarm_confirmed = false;
    if (remote_morse_confirmed) ui.morse_alarm_confirmed = true;
    if ((round_changed || alarm_started) && ui.feedback)
        lv_obj_set_hidden(ui.feedback, true);
    ui.state = *state;
    ui.local = *local;
    ui.clock = *clock;
    ui.have_state = true;
    if (!state->alarm_active || !same_round(state->round, ui.confirmed_id))
        ui.confirmed_round = false;
    if (state->alarm_active) {
        if (alarm_started && ui.view == MORSE) {
            katmed_morse_pause(&ui.morse, clock->monotonic_ms);
            ui.morse_alarm_paused = ui.morse.active && ui.morse.paused;
            ui.morse_alarm_confirmed = false;
        }
        if (alarm_started) {
            ui.interaction_alarm_paused = ui.view == UI_VIEW_INTERACTION;
            interaction_cancel(clock->monotonic_ms);
            ++ui.overlay_generation;
        }
        ui.view = ALARM;
        if (alarm_started) {
            if (ui.touch_down) ui.reject_contact = true;
            if (ui.clock_view) {
                lv_anim_delete(ui.clock_view, clock_move);
                lv_obj_set_hidden(ui.clock_view, true);
            }
            if (ui.keypad) {
                if (ui.manual_clock_prompt == CLOCK_PROMPT_OPEN)
                    ui.manual_clock_prompt = CLOCK_PROMPT_PENDING;
                cancel_edit(NULL);
            }
            if (ui.style_dialog) style_cancel(NULL);
        }
    } else if (ui.view == ALARM) {
        if (ui.morse_alarm_paused && ui.morse_alarm_confirmed) {
            katmed_morse_resume(&ui.morse, clock->monotonic_ms);
            ui.view = ui.morse.active ? MORSE : BACKGROUND;
            if (ui.view == MORSE && ui.morse_layer)
                lv_obj_move_foreground(ui.morse_layer);
        } else {
            if (ui.morse_alarm_paused) katmed_morse_stop(&ui.morse);
            ui.view = BACKGROUND;
            ui.grid = (UiGrid){1, 1};
        }
        if (ui.interaction_alarm_paused) {
            ui.grid = (UiGrid){1, 2};
            ui.view = UI_VIEW_INTERACTION;
            ui.interaction_start_contact = true;
        }
        ui.interaction_alarm_paused = false;
        ui.morse_alarm_paused = false;
        ui.morse_alarm_confirmed = false;
    } else if (view != ui.view && view != ALARM) {
        /* Main may explicitly select a view; touch navigation is read through
         * ui_current_view() before the next call. */
        ui.view = view;
        if (view == BACKGROUND || view == CLOCK || view == SETTINGS)
            ui.grid = (UiGrid){1, view == CLOCK ? 0 : view == SETTINGS ? 2 : 1};
        else if (view == UI_VIEW_STATUS) ui.grid.row = 2;
        else if (view == UI_VIEW_PLACEHOLDER) ui.grid.row = 0;
    }

    if (!display) return;
    watch_display(display);
    bool editing_before_rebuild = rebuild && (ui.keypad || ui.style_dialog);
    if (rebuild) {
        interaction_cancel(clock->monotonic_ms);
        if (ui.touch_down) ui.reject_contact = true;
        if (ui.manual_clock_prompt == CLOCK_PROMPT_OPEN)
            ui.manual_clock_prompt = CLOCK_PROMPT_PENDING;
        if (ui.clock_prompt_from_background) cancel_edit(NULL);
        if (language_rebuild) ui_trace(KATMED_RENDER_INNER_LANGUAGE_REBUILD,true);
        build_screen(width, height);
        if (language_rebuild) ui_trace(KATMED_RENDER_INNER_LANGUAGE_REBUILD,false);
        ui.applied_language=katmed_i18n_selected();
        if (editing_before_rebuild) show_feedback(T("Eingabe nach Drehung verworfen"));
    }
    if (ui.services.interaction_status)
        ui.services.interaction_status(ui.services.context, &ui.interaction, clock->monotonic_ms);
    else memset(&ui.interaction, 0, sizeof(ui.interaction));
    const bool welcome_over_settings = ui.view == SETTINGS && notice_kind() == 3;
    if (ui.view == SETTINGS) {
        /* The opaque welcome and the settings list share the LVGL pool.
         * Release the covered list or the expired overlay before building its replacement. */
        if (welcome_over_settings) {
            if (ui.settings) destroy_menu();
        } else if (ui.notice) {
            lv_obj_delete(ui.notice);
            ui.notice = NULL;
        }
    }
    if (ui.view != SETTINGS && ui.view != UI_VIEW_STATUS) {
        if (ui.keypad) cancel_edit(NULL);
        if (ui.style_dialog) style_cancel(NULL);
        destroy_settings();
    }
    if (ui.page && ui.view != UI_VIEW_PLACEHOLDER && ui.view != UI_VIEW_INTERACTION) delete_page();
    build_page();
    if (ui.view == UI_VIEW_STATUS && !ui.status) status_button(NULL);
    if (ui.view == CLOCK && !ui.clock_view) {
        ui.clock_view = clock_view_create(ui.screen);
        ui.clock_initialized = false;
        ui.shown_clock_tick = INT64_MIN;
        if (ui.clock_view) lv_obj_set_x(ui.clock_view, 0);
    } else if (ui.clock_view &&
               (ui.view == ALARM || ui.view == SETTINGS || ui.view == UI_VIEW_PLACEHOLDER ||
                ui.view == UI_VIEW_STATUS || ui.view == UI_VIEW_INTERACTION ||
                (ui.view == BACKGROUND && lv_obj_get_x(ui.clock_view) <= -width))) {
        lv_anim_delete(ui.clock_view, clock_move);
        lv_obj_delete(ui.clock_view);
        ui.clock_view = NULL;
        ui.shown_clock_tick = INT64_MIN;
    }
    sync_brightness_slider();
    if (ui.view == SETTINGS && !ui.keypad && !ui.style_dialog && !ui.status)
        build_settings();
    sync_settings_options();
    update_night_status();
    if(ui.manual_clock_prompt == CLOCK_PROMPT_PENDING && !state->alarm_active && !ui.keypad &&
       ui.services.manual_clock_required && ui.services.manual_clock_required(ui.services.context)) {
        ui.manual_clock_prompt = CLOCK_PROMPT_OPEN;
        /* The editor uses Settings input routing while covering the main view. */
        ui.clock_prompt_from_background = ui.view == BACKGROUND;
        ui.view = SETTINGS;
        ui.grid = (UiGrid){1, 2};
        open_edit(EDIT_SYSTEM_TIME);
    }
    const bool background_covered =
        (ui.view == SETTINGS && (ui.settings || ui.keypad || ui.reset_dialog || welcome_over_settings)) ||
        (ui.view == UI_VIEW_STATUS && ui.status) ||
        (ui.view == UI_VIEW_INTERACTION && ui.page) ||
        (ui.view == MORSE && ui.morse_layer && ui.morse.active);
    if (!background_covered) update_background_image(state, local, clock);
    if (ui.clock_view) {
        /* Analog seconds need a real UTC second update; digital labels remain minute based. */
        int64_t clock_tick = clock->utc_valid ? clock->utc_ms /
                         (local->clock_style == ANALOG ? 1000 : 60000) : INT64_MIN;
        if (!ui.clock_initialized || ui.shown_clock_tick != clock_tick || ui.shown_quality != clock->quality ||
            ui.shown_style != local->clock_style) {
            ui.clock_initialized = clock_view_update(ui.clock_view, local->clock_style, clock);
            ui.shown_clock_tick = clock_tick;
            ui.shown_quality = clock->quality;
            ui.shown_style = local->clock_style;
        }
        if (ui.view != CLOCK && ui.view != ALARM &&
            lv_obj_get_x(ui.clock_view) <= -width)
            lv_obj_set_hidden(ui.clock_view, true);
    }
    if (ui.status &&
        !lv_obj_is_hidden(ui.status) &&
        ui.status_second != clock->monotonic_ms / 1000u) {
        update_status();
        ui.status_second = clock->monotonic_ms / 1000u;
    }
    update_certificate_status(clock->monotonic_ms);
    if (ui.alarm_bar) update_alarm_bar(state, clock);
    if (ui.feedback && clock->monotonic_ms >= ui.feedback_until_ms)
        lv_obj_set_hidden(ui.feedback, true);
    if (ui.morse_layer) {
        if (ui.view == MORSE && ui.morse.active) {
            bool white = katmed_morse_update(&ui.morse, clock->monotonic_ms);
            if (!ui.morse_color_valid || ui.morse_shown_white != white) {
                lv_obj_set_style_bg_color(ui.morse_layer,
                                          white ? lv_color_white() : lv_color_black(), 0);
                ui.morse_color_valid = true;
                ui.morse_shown_white = white;
            }
            if (lv_obj_is_hidden(ui.morse_layer))
                lv_obj_set_hidden(ui.morse_layer, false);
        } else {
            if (!lv_obj_is_hidden(ui.morse_layer))
                lv_obj_set_hidden(ui.morse_layer, true);
        }
    }
    update_interaction(clock->monotonic_ms);
}
