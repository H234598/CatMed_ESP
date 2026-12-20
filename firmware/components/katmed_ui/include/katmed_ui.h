#ifndef KATMED_UI_H
#define KATMED_UI_H
#include "katmed_types.h"
#include "katmed_display.h"
#include "katmed_interaction.h"
#include "katmed_language.h"
#include "katmed_render_trace.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Local presentation states deliberately do not extend the shared core enum. */
#define UI_VIEW_PLACEHOLDER ((UiView)5)
#define UI_VIEW_STATUS ((UiView)6)
#define UI_VIEW_INTERACTION ((UiView)7)
#define KATMED_UI_DEVICE_NAME_MAX 24u
typedef struct { uint8_t row, column; } UiGrid;
UiView ui_grid_view(UiGrid grid);
void ui_grid_move(UiGrid *grid, int horizontal, int vertical);
/* UI state is local and transient, never part of shared snapshots. */
typedef enum {
    UI_REQUEST_CONFIRM,
    UI_REQUEST_DISMISS_BOOT,
    UI_REQUEST_SET_MEDICATION_SECONDS,
    UI_REQUEST_SET_IMAGE_SECONDS,
    UI_REQUEST_SET_NEXT_LOCAL_TIME,
    UI_REQUEST_SET_ROTATION_MODE,
    UI_REQUEST_SET_ORIENTATION,
    UI_REQUEST_SET_CLOCK_STYLE,
    UI_REQUEST_SET_LANGUAGE, UI_REQUEST_SET_SYSTEM_TIME, UI_REQUEST_OPEN_SETUP, UI_REQUEST_EXIT_SETUP, UI_REQUEST_EMERGENCY, UI_REQUEST_SET_ORIENTATION_AUTOMATIC, UI_REQUEST_SET_BRIGHTNESS, UI_REQUEST_SET_NIGHT_ENABLED, UI_REQUEST_SET_NIGHT_START, UI_REQUEST_SET_NIGHT_END, UI_REQUEST_COPY_NIGHT
} UiRequestKind;
typedef struct {
    UiRequestKind kind;
    bool guard_model; /* Physical domain intent refers to the displayed model. */
    AlarmRoundId expected_round;
    StateRevision expected_revision;
    union {
        uint32_t seconds;
        uint16_t display_value;
        struct {
            uint8_t hour;
            uint8_t minute;
            ManualTimePreview preview; /* Exact absolute occurrence confirmed. */
        } local_time;
        RotationMode rotation;
        Orientation orientation;
        ClockStyle clock_style;
        uint8_t language;
        char local_datetime[17];
    } value;
} UiRequest;
typedef enum {
    UI_SUBMIT_COMMITTED, /* Durable; shared changes also coordinator accepted. */
    UI_SUBMIT_PENDING,
    UI_SUBMIT_PENDING_SHARED, /* Awaiting authenticated coordinator result. */
    UI_SUBMIT_REJECTED,
    UI_SUBMIT_UNAVAILABLE,
    UI_SUBMIT_STALE,
    UI_SUBMIT_DISMISSED, /* Transient boot notice closed; no durable mutation. */
    UI_SUBMIT_QUEUED, /* App-loop intent accepted, not a durable result. */
    UI_SUBMIT_OBSERVED /* RAM-only emergency signal consumed; no Store/transport claim. */
} UiSubmitResult;
typedef struct {
    EventId id;
    AlarmRoundId round;
    ClockSample occurred_at;
} UiConflict;
/* Fresh interface data only; strings are empty when an address is unavailable. */
typedef struct {
    bool configured;
    bool setup_open;
    bool offline_setup_exited; /* Explicit unconfigured Exit: AP off; no group trust claimed. */
    char setup_ssid[33], setup_password[17]; /* Display only, never HTTP or logs. */
    bool connected;
    char device_name[KATMED_UI_DEVICE_NAME_MAX];
    bool device_name_assigned;
    bool device_name_uncertain;
    bool mesh_active;
    uint8_t mesh_channel; /* 0: active radio channel unknown. */
    uint16_t mesh_current_count, mesh_history_count;
    uint8_t mesh_quality;
    bool mesh_current_valid, mesh_history_complete;
    char station_ip[16];
    char gateway[16];
    char dns_ip[16];
    char sync_server_ip[16]; /* Last local SNTP sync, not current reachability. */
    char ap_ip[16];
} UiNetworkStatus;
typedef enum {
    UI_CERTIFICATE_NO_INTERFACE, UI_CERTIFICATE_STA, UI_CERTIFICATE_AP
} UiCertificateInterface;

/* Local display data, valid only for the requesting contact's status page. */
#define KATMED_UI_CERTIFICATE_NAME_CAPACITY 254
typedef struct {
    unsigned request;
    uint32_t sampled_tick;
    uint64_t generation;
    uint64_t origin_revision;
    uint64_t device;
    UiCertificateInterface interface;
    uint8_t sha256[32];
    char ipv4[16];
    char dns_san[KATMED_UI_CERTIFICATE_NAME_CAPACITY];
    char origin[KATMED_UI_CERTIFICATE_NAME_CAPACITY + 8]; /* Includes https://. */
} UiCertificateStatus;

typedef struct {
    void *context;
    bool (*interaction_input)(void *context, const KatmedInteractionInput *input, uint64_t now_ms);
    void (*interaction_status)(void *context, KatmedInteractionStatus *out, uint64_t now_ms);
    UiSubmitResult (*submit)(void *context, const UiRequest *request);
    /* Read the actual committed runtime model without rendering/reloading Store.
     * Called only after durable success, under the caller's existing UI lock. */
    bool (*read_model)(void *context, AppState *state, LocalSettings *local, ClockSample *clock);
    void (*network_status)(void *context, UiNetworkStatus *status);
    bool (*manual_clock_required)(void *context);
    void (*certificate_status)(void *context, UiCertificateStatus *status);
    bool (*connected)(void *context); /* Optional; absent means unknown/offline. */
    bool (*last_confirmation)(void *context, ClockSample *historical);
    uint8_t (*pending_count)(void *context);
    bool (*storage_ready)(void *context);
    bool (*durable_divergence)(void *context);
    uint8_t (*conflict_count)(void *context);
    bool (*conflict_at)(void *context, size_t index, UiConflict *conflict);
    /* Arm only while the physical-RESET instruction tile is displayed.
     * Confirmation is generated only after the next boot and stays local. */
    bool (*reset_arm)(void *context, bool from_web);
    bool (*reset_cancel)(void *context);
    bool (*reset_prepare)(void *context, char *token, size_t capacity,
                          size_t *length);
    int (*reset_confirm)(void *context, const char *token, size_t length);
    bool orientation_auto_available;
    bool (*orientation_automatic)(void *context);
    void (*display_settings)(void *context, KatmedDisplaySettings *out);
    /* Coalesced local preview intent only; 0 cancels, 1..100 previews. No Store/PWM here. */
    bool (*brightness_preview)(void *context, uint8_t percent);
    void (*night_copy_status)(void *context, KatmedNightCopyStatus *out);
    /* Display scene only. The model and its shared catalogue stay unchanged. */
    uint32_t (*display_image)(void *context, uint32_t standard);
    /* Optional fixed-number observer; never receives UI strings or IDs. */
    KatmedRenderTraceObserver render_trace;
} UiServices;

/* Main samples public certificate status only for a locally opened page. */
unsigned ui_certificate_status_request(void);

/* A display render cycle caused by a change of the alarm bar's visibility.
 * The cycle may also contain other invalidated UI areas. Duration covers
 * LVGL's RENDER_START through RENDER_READY, including synchronous flush
 * callbacks, but not an asynchronous physical panel transfer. */
typedef struct {
    bool valid;
    uint32_t completed_cycles;
    uint32_t last_blink_changes;
    uint32_t last_flush_areas;
    uint32_t last_flushed_pixels;
    uint64_t last_render_us;
} UiBlinkRenderMetrics;

UiBlinkRenderMetrics ui_blink_render_metrics(void);

/* Only the physical Settings/Status views show this one-time setup code.
 * Main calls these functions under its existing LVGL lock, never from HTTP. */
void ui_set_pairing_code(const char code[7]);
void ui_clear_pairing_code(void);

/* The caller serializes touch samples and renders. An invalid sample (for
 * example an I/O error) cannot release or confirm a gesture. */
/* Called by the board before LVGL evaluates pointer buttons or scrolling. */
bool ui_lvgl_touch_allowed(bool down, int16_t x, int16_t y, bool valid, uint64_t now_ms);
void ui_set_services(const UiServices *services);
/* Caller holds existing LVGL lock; pauses only display refresh, never touch or Mesh. */
void ui_set_display_awake(bool awake);
/* Called under the LVGL lock after the pending shared request's authenticated
 * coordinator result is known. Only accepted may show shared-save success. */
void ui_shared_result(bool accepted);
void ui_deferred_result(const UiRequest *request,UiSubmitResult result);
void ui_shared_timeout(void);
void ui_touch_sample(bool touched, int16_t x, int16_t y,
                     bool valid, uint64_t monotonic_ms);
bool ui_reset_offer_from_web(void);
#if KATMED_APPSTORE_MAINTENANCE
/* Local private maintenance status; 0 ready, 1 hold, 2 completed. */
void ui_appmaint_show_status(unsigned status);
#endif
void ui_reset_show_warning(void);
void ui_reset_close_remote(void);
/* With the LVGL lock held, abandon the reset before changing display geometry. */
bool ui_prepare_display_rebuild(void);
UiView ui_current_view(void);
UiView ui_next_view(UiView current, UiGesture gesture, bool alarm_active);
void ui_render(const AppState *state, const LocalSettings *local,
               UiView view, const ClockSample *clock);
#ifdef __cplusplus
}
#endif
#endif
