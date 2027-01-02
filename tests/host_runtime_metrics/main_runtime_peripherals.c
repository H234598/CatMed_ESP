#include <assert.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "board_boot_gate.h"
#include "esp_app_desc.h"
#include "esp_system.h"
#include "katmed_acme.h"
#include "katmed_board.h"
#include "katmed_images.h"
#include "katmed_image_store.h"
#include "katmed_mesh.h"
#include "katmed_mesh_names.h"
#include "katmed_names_idf.h"
#include "katmed_reset_idf.h"
#include "katmed_source_export.h"
#include "katmed_time_idf.h"
#include "katmed_ui.h"
#include "usb_console.h"
#include "katmed_web.h"

static unsigned board_starts, touch_starts, image_mounts, reset_reads, names_binds;
static unsigned web_starts, web_polls, pairing_polls;
static unsigned applied_pairing_poll;
static BoardTouchFilter touch_filter;
static BoardBootGate boot_gate;
static UiServices installed;
static unsigned renders;
static uint64_t last_render_ms;

static _Noreturn void unexpected(const char *provider)
{
    fprintf(stderr, "fresh boot runtime called an inactive boundary: %s\n", provider);
    abort();
}

void __real_ui_set_services(const UiServices *services);
void __wrap_ui_set_services(const UiServices *services)
{
    assert(services && services->context && services->submit);
    installed = *services;
    __real_ui_set_services(services);
}

const UiServices *main_runtime_services(void) { return &installed; }
unsigned main_runtime_renders(void) { return renders; }

UiView ui_current_view(void) { return BACKGROUND; }
void ui_render(const AppState *state, const LocalSettings *local,
               UiView view, const ClockSample *clock)
{
    assert(state && local && clock && view == BACKGROUND);
    assert(clock->quality == CLOCK_UNAVAILABLE && !clock->utc_valid);
    assert(clock->monotonic_ms >= last_render_ms);
    last_render_ms = clock->monotonic_ms;
    ++renders;
}
void ui_touch_sample(bool down, int16_t x, int16_t y, bool valid, uint64_t ms)
{
    (void)x; (void)y; (void)valid; (void)ms;
    assert(!down);
}

BoardResult board_init(lv_display_t **display)
{
    assert(display && ++board_starts == 1);
    /* The render observer never dereferences this display handle. */
    *display = (lv_display_t *)(uintptr_t)1;
    return BOARD_OK;
}
void board_deinit(void) { unexpected(__func__); }
BoardResult board_read_touch(BoardTouch *touch)
{
    assert(touch && touch_starts == 1);
    *touch = (BoardTouch){0};
    return BOARD_OK;
}
void board_set_touch_filter(BoardTouchFilter filter)
{
    assert(filter == ui_lvgl_touch_allowed && board_starts == 1);
    touch_filter = filter;
}
BoardResult board_touch_sampler_start(void)
{
    assert(touch_filter && ++touch_starts == 1);
    return BOARD_OK;
}
BoardResult board_boot_button_init(void)
{
    assert(touch_starts == 1);
    boot_gate = (BoardBootGate){0};
    return BOARD_OK;
}
bool board_boot_button_released(uint64_t ms)
{
    return board_boot_gate_poll(&boot_gate, false, ms);
}
bool board_boot_button_high(void) { unexpected(__func__); }
void esp_restart(void) { unexpected(__func__); }

const esp_app_desc_t *esp_app_get_description(void)
{
    static const esp_app_desc_t desc = {.version = "host-test"};
    return &desc;
}
int esp_app_get_elf_sha256(char *out, size_t size)
{
    assert(out && size);
    out[0] = '\0';
    return 0;
}

bool katmed_usb_console_start(void)
{
    assert(touch_starts == 1);
    return true;
}
bool katmed_usb_console_receive(KatmedUsbLine *line)
{
    assert(line);
    return false;
}
void katmed_usb_console_reply(const char *reply)
{
    (void)reply;
    unexpected(__func__);
}

void katmed_images_register_lvgl_fs(void) { assert(board_starts == 1); }
KatmedImageStatus katmed_images_mount_partition(void)
{
    assert(board_starts == 1 && ++image_mounts == 1);
    return KATMED_IMAGE_UNAVAILABLE;
}
KatmedImageStatus katmed_image_store_mount(void)
{
    assert(image_mounts == 1);
    return KATMED_IMAGE_UNAVAILABLE;
}
bool katmed_image_store_quiescent(void) { unexpected(__func__); }

static bool load_empty_reset_journal(void *context, KatmedResetJournal *journal)
{
    assert(!context && journal && ++reset_reads == 1);
    *journal = (KatmedResetJournal){0};
    return true;
}
KatmedResetJournalBackend katmed_reset_idf_backend(void)
{
    return (KatmedResetJournalBackend){.load = load_empty_reset_journal};
}
void store_idf_close_backend(StoreIdfNvs *nvs)
{
    (void)nvs;
    unexpected(__func__);
}
NamesBackend names_idf_backend(NamesIdf *names, StoreIdfNvs *nvs)
{
    assert(names && nvs && nvs->opened);
    *names = (NamesIdf){.nvs = nvs, .fd = {-1, -1}};
    return (NamesBackend){0};
}
StoreResult names_idf_group_state(void *context)
{
    NamesIdf *names = context;
    assert(image_mounts == 1 && names && names->nvs && names->nvs->opened);
    /* This fixture's katmed_image_store_mount reports unavailable. */
    return STORE_IO;
}
void names_idf_close(NamesIdf *names)
{
    (void)names;
    unexpected(__func__);
}
NamesResult katmed_mesh_names_backend(NamesBackend backend, uint64_t device,
                                     const uint8_t group[16])
{
    (void)backend;
    assert(device && group && ++names_binds == 1);
    for (unsigned i = 0; i < 16; ++i) assert(group[i] == 0);
    return NAMES_BUSY;
}

esp_err_t katmed_web_start(const KatmedWebServices *services)
{
    assert(services && services->context && services->wifi.configured);
    assert(services->prepare_listener_stop && ++web_starts == 1);
    return ESP_OK;
}
void katmed_web_poll(uint64_t ms)
{
    assert(web_starts == 1 && ms == (uint64_t)(++web_polls) * 25u);
}
bool katmed_web_pairing_code(char out[7])
{
    assert(out && web_starts == 1 && ++pairing_polls == web_polls);
    if(pairing_polls==2){
        memcpy(out,"314159",7);
        return true;
    }
    return false;
}
void __real_ui_set_pairing_code(const char code[7]);
void __real_ui_clear_pairing_code(void);
void __wrap_ui_set_pairing_code(const char code[7])
{
    assert(pairing_polls==2 && !strcmp(code,"314159"));
    assert(++applied_pairing_poll==pairing_polls);
    __real_ui_set_pairing_code(code);
}
void __wrap_ui_clear_pairing_code(void)
{
    assert(pairing_polls!=2 && ++applied_pairing_poll==pairing_polls);
    __real_ui_clear_pairing_code();
}
bool katmed_web_bootstrap_snapshot(KatmedWebBootstrapSnapshot *out)
{
    (void)out;
    unexpected(__func__);
}
bool katmed_web_bootstrap_snapshot_matches(uint64_t generation, uint64_t origin_revision)
{
    (void)generation; (void)origin_revision;
    unexpected(__func__);
}
bool katmed_web_stop(void) { unexpected(__func__); }
bool katmed_acme_prepare_listener_stop(void) { unexpected(__func__); }
bool katmed_acme_quiescent(void) { unexpected(__func__); }

bool __wrap_katmed_source_snapshot_boot(const KatmedSourceExportSink *sink,
                                       bool (*writers_idle)(void))
{
    (void)sink; (void)writers_idle;
    unexpected(__func__);
}

void katmed_mesh_poll(const ClockSample *now)
{
    (void)now;
    unexpected(__func__);
}
bool katmed_mesh_root_has_ip(void) { unexpected(__func__); }
uint32_t katmed_mesh_root_ip_generation(void) { unexpected(__func__); }
void katmed_mesh_stop(void) { unexpected(__func__); }
bool katmed_mesh_interaction_input(const KatmedInteractionInput *input, uint64_t ms)
{
    (void)input; (void)ms;
    unexpected(__func__);
}
void katmed_mesh_interaction_status(KatmedInteractionStatus *out, uint64_t ms)
{
    (void)out; (void)ms;
    unexpected(__func__);
}
esp_err_t katmed_time_idf_set_root(KatmedTime *time, bool is_root, uint32_t ip_generation,
                                  const uint8_t *server, size_t length)
{
    (void)time; (void)is_root; (void)ip_generation; (void)server; (void)length;
    unexpected(__func__);
}
bool katmed_time_idf_poll(KatmedTime *time, ClockSample *new_sync, uint32_t *server_ipv4)
{
    (void)time; (void)new_sync; (void)server_ipv4;
    unexpected(__func__);
}
void katmed_time_idf_commit_sync_source(uint32_t server_ipv4)
{
    (void)server_ipv4;
    unexpected(__func__);
}

void main_runtime_check_boundaries(unsigned iterations)
{
    assert(board_starts == 1 && touch_starts == 1 && reset_reads == 1 && names_binds == 1);
    assert(image_mounts == 1 && web_starts == 1 && web_polls == iterations &&
           pairing_polls == iterations && applied_pairing_poll == iterations);
}
