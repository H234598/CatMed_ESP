#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE 1
#endif
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <pthread.h>
#include <stdatomic.h>
#include <time.h>

#include <sys/time.h>
static unsigned fake_wall_sets;
static unsigned fail_wall_set_on;
static struct timeval fake_wall={.tv_sec=1600000000};
static bool probe_setup_marker;
static void assert_provisional_marker(void);
static int fake_gettimeofday(struct timeval *value, void *zone) {
    (void)zone;*value=fake_wall;return 0;
}
static int fake_settimeofday(const struct timeval *value, const struct timezone *zone) {
    (void)zone;++fake_wall_sets;
    if (probe_setup_marker) assert_provisional_marker();
    if (fake_wall_sets==fail_wall_set_on) return -1;
    fake_wall=*value;return 0;
}
#define gettimeofday fake_gettimeofday
#define settimeofday fake_settimeofday
#define KATMED_TEST_WIFI_CONFIG 1
#define KATMED_FULL_STACK 1
#define KATMED_WITH_CORE 1
#ifndef KATMED_TEST_MAIN_SOURCE
#define KATMED_TEST_MAIN_SOURCE "../../firmware/main/main.c"
#endif
#include KATMED_TEST_MAIN_SOURCE
static void assert_provisional_marker(void) {assert(manual_clock_marker==0);}
#ifdef KATMED_TEST_PRE_COHERENCE
/* Baseline Main has no published snapshot. This no-op only lets the NEW
 * fixture invoke its old real readers; it supplies no policy or data. */
static void publish_ui_owner(Runtime *rt){(void)rt;}
#endif

static unsigned setup_config_calls;
static bool fail_setup_config;
int katmed_test_wifi_config(int iface, wifi_config_t *config)
{
    assert(iface==WIFI_IF_AP);
    assert(config->ap.ssid_len==strlen("Katmed_ESP_SETUP"));
    assert(memcmp(config->ap.ssid,"Katmed_ESP_SETUP",config->ap.ssid_len)==0);
    assert(config->ap.authmode==WIFI_AUTH_WPA2_PSK);
    assert(config->ap.max_connection==1 && config->ap.channel==1);
    assert(strlen((const char *)config->ap.password)==16);
    ++setup_config_calls;
    return fail_setup_config ? ESP_ERR_INVALID_STATE : ESP_OK;
}

static uint8_t committed[KATMED_STORE_BLOB_MAX];
static size_t committed_length;
static unsigned writes;
static bool fail_commit;
static unsigned fail_commit_on_write;
static unsigned commit_then_unknown_on_write;
static bool probe_display_write;
static bool language_owner_probe;
static bool probe_physical_clock;
static bool probe_physical_intent;
static UiRequest interleaved_intent;
static pthread_t language_owner_thread;
static unsigned display_write_probes;
static int64_t fake_microseconds;
static Orientation board_orientation;
static Orientation failed_orientation;
static unsigned orientation_failures;
static Orientation sensed_orientation;
static bool sensed_valid;
static bool fake_mesh_connected;
static bool fake_mesh_peer_recent;
static bool fake_mesh_coordinator;
static KatmedMeshResult fake_mesh_result = MESH_UNAVAILABLE;
static unsigned fake_mesh_start_calls, fake_mesh_history_calls, fake_web_policy_calls;
static bool fake_web_enabled;
static unsigned fake_shared_calls;
static unsigned fake_mesh_notifications;
static unsigned fake_reconnect_calls;
bool katmed_mesh_schedule_reconnect(void){++fake_reconnect_calls;return true;}
static AppEvent fake_shared_event;
static uint32_t fake_random_counter=UINT32_C(0x12345678);
static bool reset_marker, fail_reset_marker_cancel;
static unsigned reset_marker_cancel_calls;
static uint8_t applied_brightness;
static unsigned brightness_calls;
static bool fail_brightness;
BoardResult board_set_brightness(uint8_t value){
    assert(value>=1 && value<=100);++brightness_calls;
    if(fail_brightness)return BOARD_IO_ERROR;
    applied_brightness=value;return BOARD_OK;
}
static bool backlight_enabled;
static bool fail_backlight;
static unsigned backlight_calls;
BoardResult board_set_backlight(bool awake){
    if(fail_backlight)return BOARD_IO_ERROR;
    backlight_enabled=awake;
    ++backlight_calls;
    return BOARD_OK;
}
static bool fail_ui_lock, block_reset_lock_during_display, display_holds_reset_lock;
static unsigned reset_display_closes;
static unsigned display_short_lock_attempts;
bool lvgl_port_lock(uint32_t timeout)
{
    if(timeout==10)++display_short_lock_attempts;
    if (fail_ui_lock) return false;
    if (block_reset_lock_during_display) {
        assert(xSemaphoreTake(reset_mutex,0)==pdTRUE);
        display_holds_reset_lock=true;
    }
    return true;
}
void lvgl_port_unlock(void)
{
    if (display_holds_reset_lock) {
        assert(xSemaphoreGive(reset_mutex)==pdTRUE);
        display_holds_reset_lock=false;
    }
}
__attribute__((weak)) bool ui_reset_offer_from_web(void){return false;}
__attribute__((weak)) void ui_reset_close_remote(void){++reset_display_closes;}
/* Standalone Main bridge only: native UI integration links its strong implementation. */
static bool veto_display_rebuild;
__attribute__((weak)) bool ui_prepare_display_rebuild(void){return !veto_display_rebuild;}
static bool ui_display_awake;
__attribute__((weak)) void ui_set_display_awake(bool awake){ui_display_awake=awake;}
#ifndef KATMED_TEST_REAL_PAIRING_UI
__attribute__((weak)) void ui_set_pairing_code(const char code[7]){(void)code;}
__attribute__((weak)) void ui_clear_pairing_code(void){}
#endif
static unsigned deferred_calls,final_shared_calls,ui_completion_order;
__attribute__((weak)) void ui_deferred_result(const UiRequest *request,UiSubmitResult result){
    assert(request->kind==UI_REQUEST_SET_ROTATION_MODE && result==UI_SUBMIT_PENDING_SHARED);
    assert(ui_completion_order==0);ui_completion_order=1;++deferred_calls;
}
__attribute__((weak)) void ui_shared_result(bool accepted){assert(!accepted && ui_completion_order==1);ui_completion_order=2;++final_shared_calls;}
__attribute__((weak)) void ui_shared_timeout(void){assert(ui_completion_order==1);ui_completion_order=2;++final_shared_calls;}
static unsigned ui_touch_presses;
__attribute__((weak)) void ui_touch_sample(bool down,int16_t x,int16_t y,bool valid,uint64_t now){
    (void)x;(void)y;(void)now;
    if(down && valid)++ui_touch_presses;
}
__attribute__((weak)) UiView ui_current_view(void){return CLOCK;}
static bool ui_rendered_alarm;
__attribute__((weak)) void ui_render(const AppState *state,const LocalSettings *local,UiView view,const ClockSample *clock)
{
    (void)local;
    (void)view;
    (void)clock;
    if (ui_display_awake) ui_rendered_alarm = state->alarm_active;
}


static bool boot_mac_error,boot_mac_zero,boot_zero_epoch;
static unsigned boot_legacy_calls;
static const uint8_t boot_factory_mac[6]={0x02,0x13,0x24,0x35,0x46,0x57};
int esp_efuse_mac_get_default(uint8_t *mac)
{
    ++boot_legacy_calls;if(boot_mac_error)return -1;
#if CONFIG_IDF_TARGET_ESP32C6
    /* Existing SDK C6 contract: extension insertion writes eight bytes. */
    const uint8_t eui[8]={0x02,0x13,0x24,0xff,0xfe,0x35,0x46,0x57};
    struct {uint8_t six[6],sentinel[2];} contract={{0},{0xa5,0x5a}};
    memcpy(&contract,eui,sizeof(eui));
    assert(contract.sentinel[0]!=0xa5 && contract.sentinel[1]!=0x5a);
    /* Expose the SDK's eight-byte result/six-byte sentinel violation without
     * invoking undefined host writes into the actual producer's mac[6]. */
    memcpy(mac,contract.six,6);
#else
    memcpy(mac,boot_factory_mac,sizeof(boot_factory_mac));
#endif
    return ESP_OK;
}
int esp_read_mac(uint8_t *mac,esp_mac_type_t type)
{
    assert(type==ESP_MAC_EFUSE_FACTORY);if(boot_mac_error)return -1;
    if(boot_mac_zero)memset(mac,0,6);else memcpy(mac,boot_factory_mac,6);
    return ESP_OK;
}
uint32_t esp_random(void) { return boot_zero_epoch ? 0 : ++fake_random_counter; }
void esp_fill_random(void *out,size_t length)
{
    unsigned char *bytes=out;
    for (size_t i=0;i<length;i++) bytes[i]=(unsigned char)(i+1);
}
bool katmed_reset_idf_prepare(void) { reset_marker=true; return true; }
bool katmed_reset_idf_cancel_preparation(void)
{
    ++reset_marker_cancel_calls;
    if (fail_reset_marker_cancel) return false;
    reset_marker=false;
    return true;
}
bool katmed_reset_idf_take_preparation(bool *prepared)
{
    *prepared=reset_marker;
    reset_marker=false;
    return true;
}

static StoreResult test_read(void *context, uint8_t *out, size_t *length)
{
    (void)context;
    if (!committed_length) return STORE_NOT_FOUND;
    if (*length < committed_length) return STORE_CORRUPT;
    memcpy(out, committed, committed_length);
    *length = committed_length;
    return STORE_OK;
}
#ifdef KATMED_TEST_EMERGENCY_UI
extern void host_emergency_press(void);
static bool emergency_processing_probe;
#endif
static StoreResult test_write(void *context, const uint8_t *data, size_t length)
{
    (void)context;
    if (probe_setup_marker) assert_provisional_marker();
    if(probe_display_write){
        KatmedDisplaySettings snapshot;KatmedNightCopyStatus night;
        display_settings(&runtime,&snapshot);night_copy_status(&runtime,&night);
        assert(snapshot.brightness==100 && !night.local_saved);
        UiRequest other={.kind=UI_REQUEST_COPY_NIGHT};
        assert(submit_ui_dispatch(&runtime,&other)==UI_SUBMIT_UNAVAILABLE);
        ++display_write_probes;
    }
#ifdef KATMED_TEST_EMERGENCY_UI
    if(emergency_processing_probe){
        emergency_processing_probe=false;assert(display_mailbox.state==2);
        for(unsigned i=0;i<3;++i)host_emergency_press();
        const UiRequest busy={.kind=UI_REQUEST_SET_CLOCK_STYLE,.value.clock_style=ANALOG};
        assert(submit_ui_dispatch(&runtime,&busy)==UI_SUBMIT_UNAVAILABLE);
        assert(display_mailbox.state==2 && runtime.emergency_button_sequence==0);
    }
#endif
    ++writes;
    if (fail_commit || writes==fail_commit_on_write) return STORE_COMMIT_UNKNOWN;
    memcpy(committed, data, length);
    committed_length = length;
    if (writes==commit_then_unknown_on_write) return STORE_COMMIT_UNKNOWN;
    if(probe_physical_intent){
        probe_physical_intent=false;
        assert(submit_ui_dispatch(&runtime,&interleaved_intent)==UI_SUBMIT_QUEUED);
    }
    if(probe_physical_clock){
        probe_physical_clock=false;
        const UiRequest clock={.kind=UI_REQUEST_SET_CLOCK_STYLE,.value.clock_style=ANALOG};
        UiSubmitResult result=submit_ui_dispatch(&runtime,&clock);
        assert(result==UI_SUBMIT_COMMITTED || result==UI_SUBMIT_QUEUED);
    }
    if(language_owner_probe){
        assert(pthread_equal(pthread_self(),language_owner_thread));
        language_owner_probe=false;
        const UiRequest display={.kind=UI_REQUEST_SET_BRIGHTNESS,.value.display_value=37};
        assert(submit_ui_dispatch(&runtime,&display)==UI_SUBMIT_QUEUED);
    }
    return STORE_OK;
}
int64_t esp_timer_get_time(void) { return fake_microseconds; }
BoardResult board_set_orientation(Orientation o)
{
    if (orientation_failures && o==failed_orientation) {
        --orientation_failures;
        return BOARD_IO_ERROR;
    }
    board_orientation=o;
    return BOARD_OK;
}
bool board_auto_orientation(Orientation *o) {*o=sensed_orientation;return sensed_valid;}
KatmedMeshResult katmed_mesh_copy_night(uint64_t now) {(void)now;return MESH_UNAVAILABLE;}
void katmed_mesh_night_status(KatmedNightCopyStatus *out) {*out=(KatmedNightCopyStatus){0};}
bool katmed_mesh_connected(void) { return fake_mesh_connected; }
static unsigned mesh_peer_status_reads;
bool katmed_mesh_peer_recent(void)
{
    ++mesh_peer_status_reads;
    return fake_mesh_peer_recent;
}
bool katmed_mesh_is_coordinator(void) { return fake_mesh_coordinator; }
StoreBackend store_idf_history_backend(StoreIdfNvs *nvs) {
    (void)nvs;return (StoreBackend){0};
}
static uint8_t offline_blob[KATMED_STORE_OFFLINE_BLOB_SIZE];
static size_t offline_length;
static unsigned offline_writes;
static bool offline_read_failed;
static bool offline_commit_unknown;
static StoreResult offline_read(void *context, uint8_t *out, size_t *length)
{
    (void)context;
    if (offline_read_failed) return STORE_IO;
    if (!offline_length) return STORE_NOT_FOUND;
    if (*length<offline_length) return STORE_CORRUPT;
    memcpy(out,offline_blob,offline_length);
    *length=offline_length;
    return STORE_OK;
}
static StoreResult offline_write(void *context, const uint8_t *data, size_t length)
{
    (void)context;
    assert(length==sizeof(offline_blob));
    ++offline_writes;
    memcpy(offline_blob,data,length);
    offline_length=length;
    return offline_commit_unknown ? STORE_COMMIT_UNKNOWN : STORE_OK;
}
StoreBackend store_idf_offline_backend(StoreIdfNvs *nvs)
{
    (void)nvs;
    return (StoreBackend){NULL,offline_read,offline_write};
}
void katmed_mesh_history_backend(StoreBackend backend) {
    (void)backend;++fake_mesh_history_calls;
}
/* Synthetic capability views for Main's linked startup sampler, not device
 * measurements. Free totals remain at least the largest block. */
size_t heap_caps_get_free_size(uint32_t caps) {
    assert(caps==(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT) ||
           caps==(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT|MALLOC_CAP_DMA));
    return (caps&MALLOC_CAP_DMA)?65536u:131072u;
}
size_t heap_caps_get_largest_free_block(uint32_t caps) {
    assert(caps==(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT) ||
           caps==(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT|MALLOC_CAP_DMA));
    return 32768u;
}
KatmedMeshResult katmed_mesh_start(const StoreProvision *provision,
                                   const KatmedMeshServices *services) {
    ++fake_mesh_start_calls;
    assert(provision && services && services->store && services->state);
    assert(services->startup_heap_sample != NULL);
    assert(provision->configured && provision->network_mode!=STORE_NETWORK_OFFLINE);
    assert(memcmp(provision->group,services->store->record.provision.group,16)==0 &&
           memcmp(provision->secret,services->store->record.provision.secret,32)==0);
    return fake_mesh_result;
}
void katmed_web_set_enabled(bool enabled) {
    ++fake_web_policy_calls;fake_web_enabled=enabled;
}
void katmed_mesh_device_name(char *out,size_t capacity,bool *assigned,bool *uncertain) {
    (void)out;(void)capacity;*assigned=false;*uncertain=false;
}
bool katmed_mesh_radio_channel(uint8_t *channel) {*channel=0;return false;}
void katmed_mesh_counts(KatmedMeshCounts *out) {*out=(KatmedMeshCounts){0};}
uint32_t katmed_mesh_sta_ip_generation(void) {return 0;}
#ifdef KATMED_TEST_SNTP_GENERATION
static uint32_t fake_root_generation;
static unsigned published_sync_sources;
uint32_t katmed_mesh_root_ip_generation(void) {return fake_root_generation;}
esp_err_t katmed_time_idf_set_root(KatmedTime *time, bool is_root, uint32_t generation,
                                   const uint8_t *server, size_t length) {
    (void)time;(void)generation;(void)server;(void)length;
    return is_root ? ESP_OK : ESP_ERR_INVALID_STATE;
}
bool katmed_time_idf_poll(KatmedTime *time, ClockSample *sample, uint32_t *server_ipv4) {
    const uint64_t now = (uint64_t)fake_microseconds / 1000;
    assert(katmed_time_accept_utc(time,now,1768464000000LL,CLOCK_SYNCHRONIZED));
    *sample=katmed_time_sample(time,now);
    *server_ipv4=1;
    return true;
}
void katmed_time_idf_commit_sync_source(uint32_t server_ipv4) {
    assert(server_ipv4==1);
    ++published_sync_sources;
}
#endif

uint32_t katmed_time_idf_sync_server_ipv4(uint32_t generation) {(void)generation;return 0;}
void katmed_mesh_notify_local_commit(void) { ++fake_mesh_notifications; }
KatmedMeshResult katmed_mesh_submit_shared(const AppEvent *event,
                                            const ClockSample *now,
                                            AppEffects *effects) {
    ++fake_shared_calls;
    fake_shared_event = *event;
    if (fake_mesh_result == MESH_ACCEPTED && fake_mesh_coordinator) {
        AppEvent accepted = *event;
        accepted.coordinator_accepted = true;
        AppResult core_result;
        if (store_apply_event(&runtime.store, &runtime.state, &accepted,
                              now, false, effects, &core_result) != STORE_OK)
            return MESH_STORE_ERROR;
    }
    return fake_mesh_result;
}

static void initialize_runtime_for(StoreBackend offline)
{
    const StoreBackend backend = {NULL,test_read,test_write};
    uint8_t catalog[KATMED_CATALOG_BYTES] = {1,2,3};
    StoreRecovery recovery = {0};
    memset(&runtime,0,sizeof(runtime));
    const uint64_t device=UINT64_C(0xAC276E46BC2C);
    const StoreResult opened=offline.read
        ? store_open_with_offline(&runtime.store,backend,offline,device,catalog,75,&recovery)
        : store_open(&runtime.store,backend,device,catalog,75,&recovery);
    assert(opened==STORE_OK);
    runtime.store_ready=true;
    runtime.boot=recovery.boot_identity;
    runtime.boot_domain=new_boot_domain(runtime.boot);
    runtime.local=recovery.local;
    ClockSample now=clock_sample(runtime.boot_domain);
    assert(app_init(&runtime.state,&recovery.shared,&now,runtime.boot,75,catalog)==APP_OK);
    runtime.state.divergent=!runtime.store.offline_active && store_durable_divergent(&runtime.store);
}

static void initialize_runtime(void)
{
    initialize_runtime_for((StoreBackend){0});
}

/* Existing tests of genuine due confirmations must no longer use START_BOOT
 * as their fixture: that notice has no medication deadline. */
static UiSubmitResult submit_due_confirm(void)
{
    if (runtime.state.start_reason == START_BOOT) {
        const ClockSample due = clock_sample(runtime.boot_domain);
        runtime.state.start_reason = START_SETTINGS;
        runtime.state.alarm_active = true;
        runtime.state.clock = due;
        runtime.state.countdown_started = due;
        runtime.state.deadline.regular_monotonic_ms = due.monotonic_ms;
        runtime.state.deadline.effective_monotonic_ms = due.monotonic_ms;
        if (due.utc_valid) {
            runtime.state.deadline.regular_utc = (UtcInstant){true,due.utc_ms};
            runtime.state.deadline.effective_utc = (UtcInstant){true,due.utc_ms};
        }
    }
    const UiRequest confirm = {.kind=UI_REQUEST_CONFIRM};
    return submit_ui(&runtime,&confirm);
}

#ifdef KATMED_TEST_SNTP_GENERATION
static void test_wifi_generation_change_during_sntp(void) {
    committed_length=0;fake_microseconds=5000000;
    initialize_runtime();katmed_time_init(&runtime.time,runtime.boot_domain);
    const StoreProvision provision={.configured=true,.network_mode=STORE_NETWORK_ONLINE,
        .group={1},.secret={1},.ssid_length=1,.ssid={'a'},.password_length=8,
        .password={'1','2','3','4','5','6','7','8'},.time_source_length=1,.time_source={'a'}};
    assert(store_save_setup(&runtime.store,&provision)==STORE_OK);
    assert(katmed_time_accept_utc(&runtime.time,4000,1768463997000LL,CLOCK_SYNCHRONIZED));
    katmed_time_set_link(&runtime.time,true);
    runtime.mesh_started=true;
    fake_mesh_coordinator=true;
    fake_root_generation=3;
    runtime.utc_source=2;
    const unsigned before=writes;
    poll_root_time(&runtime,1);
    const ClockSample old=katmed_time_sample(&runtime.time,5000);
    assert(old.utc_ms==1768463998000LL && old.quality==CLOCK_HOLDOVER);
    assert(published_sync_sources==0 && runtime.utc_source==2 && writes==before);
    fake_microseconds=6000000;
    poll_root_time(&runtime,3);
    assert(katmed_time_sample(&runtime.time,6000).quality==CLOCK_SYNCHRONIZED);
    assert(published_sync_sources==1 && runtime.utc_source==1);
    puts("SNTP observation from a superseded WLAN generation leaves the previous clock in holdover");
}
#endif

static void test_runtime_setup_and_emergency(void) {
    committed_length=0;fake_microseconds=1000000;fake_wall_sets=0;
    initialize_runtime();katmed_time_init(&runtime.time,runtime.boot_domain);
    UiRequest dismiss={.kind=UI_REQUEST_DISMISS_BOOT};
    assert(submit_ui(&runtime,&dismiss)==UI_SUBMIT_DISMISSED);
    const unsigned first_ap=setup_config_calls, first_mesh=fake_mesh_start_calls;
    const unsigned before_failed_ap=writes;
    const unsigned deinit=katmed_test_wifi_deinit_calls, stop=katmed_test_wifi_stop_calls;
    const unsigned destroyed=katmed_test_ap_destroy_calls;
    katmed_test_wifi_init_failure=true;
    assert(!start_runtime_network(&runtime) && katmed_test_ap_destroy_calls==destroyed+1 &&
           katmed_test_wifi_deinit_calls==deinit && katmed_test_wifi_stop_calls==stop);
    katmed_test_wifi_init_failure=false;
    fail_setup_config=true;
    assert(!start_runtime_network(&runtime) && !runtime.setup_ap && !fake_web_enabled);
    assert(setup_config_calls==first_ap+1 && fake_mesh_start_calls==first_mesh &&
           writes==before_failed_ap && !runtime.store.record.provision.configured &&
           !runtime.store.record.setup_dismissed);
    assert(katmed_test_ap_destroy_calls==destroyed+2 &&
           katmed_test_wifi_deinit_calls==deinit+1 && katmed_test_wifi_stop_calls==stop &&
           !runtime.setup_ssid[0] && !runtime.setup_password[0]);
    fail_setup_config=false;
    katmed_test_wifi_start_failure=true;
    assert(!start_runtime_network(&runtime) && !runtime.setup_ap && !fake_web_enabled);
    assert(katmed_test_ap_destroy_calls==destroyed+3 &&
           katmed_test_wifi_deinit_calls==deinit+2 && katmed_test_wifi_stop_calls==stop+1 &&
           !runtime.setup_ssid[0] && !runtime.setup_password[0]);
    katmed_test_wifi_start_failure=false;
    assert(start_runtime_network(&runtime) && runtime.setup_ap &&
           setup_config_calls==first_ap+3 && fake_mesh_start_calls==first_mesh && fake_web_enabled &&
           katmed_test_ap_destroy_calls==destroyed+3 && katmed_test_wifi_deinit_calls==deinit+2);
    assert(!strcmp(runtime.setup_ssid,"Katmed_ESP_SETUP") && strlen(runtime.setup_password)==16);
    publish_ui_owner(&runtime);
    katmed_test_reported_wifi_mode=WIFI_MODE_AP;
    katmed_test_ap_netif_up=true;
    UiNetworkStatus setup_status={0};
    network_status(&runtime,&setup_status);
    assert(setup_status.setup_open && !setup_status.configured && !setup_status.connected);
    assert(!strcmp(setup_status.ap_ip,"192.0.2.129"));
    katmed_test_ap_netif_up=false;
    network_status(&runtime,&setup_status);
    assert(setup_status.setup_open && !setup_status.ap_ip[0]);
    katmed_test_ap_netif_up=true;
    puts("setup AP failure releases acquired Wi-Fi resources; success publishes credentials");
    KatmedConfigRequest request={.operation=KATMED_CONFIG_SETUP_GET};KatmedConfigResponse response={0};
    unsigned before=writes;config_execute(&runtime,&request,&response);
    assert(response.status==KATMED_CONFIG_OK && !response.setup.configured &&
           response.setup.setup_open && writes==before);
    assert(setup_exit_after_physical_boot(&runtime.store,true,false,ESP_RST_POWERON)==STORE_OK &&
           !runtime.store.record.provision.configured && writes==before);
    request.operation=KATMED_CONFIG_SETUP_EXIT;
    snprintf(request.revision,sizeof(request.revision),"%s",response.snapshot.revision);
    config_execute(&runtime,&request,&response);
    assert(response.status==KATMED_CONFIG_OK && runtime.store.record.setup_dismissed &&
           !runtime.store.record.setup_requested && runtime.reboot_required && writes==before+1);
    runtime.setup_ap=false;
    runtime.reboot_required=false;
    const unsigned offline_ap=setup_config_calls, offline_mesh=fake_mesh_start_calls;
    assert(!start_runtime_network(&runtime) && !runtime.setup_ap && !fake_web_enabled &&
           setup_config_calls==offline_ap && fake_mesh_start_calls==offline_mesh);
    publish_ui_owner(&runtime);UiNetworkStatus offline_status={0};network_status(&runtime,&offline_status);
    assert(offline_status.offline_setup_exited && manual_clock_prompt_required(&runtime) &&
           !offline_status.configured && !offline_status.mesh_active && !offline_status.ap_ip[0]);
    katmed_test_ap_netif_up=false;
    katmed_test_reported_wifi_mode=WIFI_MODE_NULL;
    assert(store_request_setup(&runtime.store)==STORE_OK &&
           runtime.store.record.setup_requested && !runtime.store.record.setup_dismissed);
    assert(setup_exit_after_physical_boot(&runtime.store,true,false,ESP_RST_SW)==STORE_OK &&
           runtime.store.record.setup_requested);
    assert(start_runtime_network(&runtime) && runtime.setup_ap && fake_web_enabled);
    assert(setup_exit_after_physical_boot(&runtime.store,true,true,ESP_RST_EXT)==STORE_OK &&
           runtime.store.record.setup_requested); /* physical reset warning has priority */
    assert(setup_exit_after_physical_boot(&runtime.store,true,false,ESP_RST_EXT)==STORE_OK &&
           runtime.store.record.setup_dismissed && !runtime.store.record.setup_requested);
    runtime.setup_ap=false;
    assert(!start_runtime_network(&runtime) && !runtime.setup_ap);
    assert(store_request_setup(&runtime.store)==STORE_OK);
    assert(start_runtime_network(&runtime) && runtime.setup_ap);
    request=(KatmedConfigRequest){.operation=KATMED_CONFIG_SETUP_GET};
    config_execute(&runtime,&request,&response);
    request.operation=KATMED_CONFIG_SETUP_SAVE;
    snprintf(request.revision,sizeof(request.revision),"%s",response.snapshot.revision);
    request.setup.mode=STORE_NETWORK_OFFLINE;
    before=writes;
    snprintf(request.setup.local_datetime,sizeof(request.setup.local_datetime),"2026-03-29T02:30");
    config_execute(&runtime,&request,&response);
    assert(response.status==KATMED_CONFIG_INVALID && writes==before && !runtime.store.record.provision.configured);
    snprintf(request.setup.local_datetime,sizeof(request.setup.local_datetime),"2026-10-23T14:25");
    config_execute(&runtime,&request,&response);
    assert(response.status==KATMED_CONFIG_OK && runtime.store.record.provision.network_mode==STORE_NETWORK_OFFLINE && runtime.reboot_required);
    assert(runtime.utc_source==3 && clock_sample(runtime.boot_domain).quality==CLOCK_HOLDOVER && !time_shareable(&runtime));
    assert(!runtime.store.record.last_confirmation.valid && !runtime.store.record.has_history && runtime.store.record.pending_count==0);
    // Simulate completion of the separately scheduled restart, never a real host reset.
    runtime.reboot_required=false;config_execute(&runtime,&request,&response);
    assert(response.status==KATMED_CONFIG_STALE);
    const StoreProvision saved_profile=runtime.store.record.provision;
    UiRequest open_setup={.kind=UI_REQUEST_OPEN_SETUP};
    assert(submit_ui(&runtime,&open_setup)==UI_SUBMIT_COMMITTED &&
           runtime.store.record.setup_requested && runtime.reboot_required);
    assert(setup_exit_after_physical_boot(&runtime.store,true,false,ESP_RST_SW)==STORE_OK &&
           runtime.store.record.setup_requested); /* scheduled reboot retains setup */
    runtime.reboot_required=false; /* now running after that software reboot */
    runtime.setup_ap=true;
    request=(KatmedConfigRequest){.operation=KATMED_CONFIG_SETUP_GET};
    config_execute(&runtime,&request,&response);
    assert(response.status==KATMED_CONFIG_OK && response.setup.setup_open &&
           response.setup.configured);
    request.operation=KATMED_CONFIG_SETUP_EXIT;
    snprintf(request.revision,sizeof(request.revision),"%s",response.snapshot.revision);
    config_execute(&runtime,&request,&response);
    assert(response.status==KATMED_CONFIG_OK);
    assert(!runtime.store.record.setup_requested &&
           memcmp(&runtime.store.record.provision,&saved_profile,sizeof(saved_profile))==0);
    assert(store_request_setup(&runtime.store)==STORE_OK);
    assert(setup_exit_after_physical_boot(&runtime.store,true,true,ESP_RST_EXT)==STORE_OK &&
           runtime.store.record.setup_requested); /* reset warning remains independent */
    assert(setup_exit_after_physical_boot(&runtime.store,true,false,ESP_RST_EXT)==STORE_OK &&
           !runtime.store.record.setup_requested);
    assert(memcmp(&runtime.store.record.provision,&saved_profile,sizeof(saved_profile))==0);
    runtime.setup_ap=false;
    runtime.reboot_required=false;
    AppState state=runtime.state;StoreRecord record=runtime.store.record;before=writes;
    UiRequest emergency={.kind=UI_REQUEST_EMERGENCY};
    assert(submit_ui(&runtime,&emergency)==UI_SUBMIT_OBSERVED && runtime.emergency_button_sequence==1);
    assert(!memcmp(&state,&runtime.state,sizeof(state)) && !memcmp(&record,&runtime.store.record,sizeof(record)) && writes==before);
    request=(KatmedConfigRequest){.operation=KATMED_CONFIG_HA_GET};config_execute(&runtime,&request,&response);
    assert(response.status==KATMED_CONFIG_OK && response.ha.emergency_button_sequence==1 && !response.ha.last_dose_known && !response.ha.alarm_active);
    puts("runtime setup/manual clock/CAS and independent emergency snapshot passed");
    committed_length=0;runtime=(Runtime){0};
}

static void test_manual_setup_ap_failure_preserves_online_profile(void)
{
    committed_length=0;
    initialize_runtime();
    const StoreProvision online={.configured=true,.network_mode=STORE_NETWORK_ONLINE,
        .group={1},.secret={2},.ssid="synthetic",.ssid_length=9,
        .password="test-only",.password_length=9,.time_source="time.test",.time_source_length=9};
    assert(store_save_setup(&runtime.store,&online)==STORE_OK);
    const StoreProvision configured=runtime.store.record.provision;
    assert(store_request_setup(&runtime.store)==STORE_OK);
    const unsigned before=writes, mesh_starts=fake_mesh_start_calls;
    fail_setup_config=true;
    assert(!start_runtime_network(&runtime) && !runtime.setup_ap && !fake_web_enabled);
    assert(fake_mesh_start_calls==mesh_starts && writes==before &&
           runtime.store.record.setup_requested);
    fail_setup_config=false;
    assert(setup_exit_after_physical_boot(&runtime.store,true,false,ESP_RST_EXT)==STORE_OK);
    assert(!runtime.store.record.setup_requested &&
           !memcmp(&runtime.store.record.provision,&configured,sizeof(configured)));
    assert(start_runtime_network(&runtime) && !runtime.setup_ap && fake_web_enabled &&
           fake_mesh_start_calls==mesh_starts+1);
    puts("setup AP failure leaves Web off and preserves the online profile for physical restart");
}

static void test_mesh_only_without_station_profile(void) {
    committed_length=0;fake_microseconds=1000000;
    initialize_runtime();katmed_time_init(&runtime.time,runtime.boot_domain);
    StoreProvision mesh={0};mesh.configured=true;mesh.network_mode=STORE_NETWORK_MESH_ONLY;
    mesh.group[0]=1;mesh.secret[0]=2; /* synthetic trusted group, no WLAN secret */
    assert(store_save_setup(&runtime.store,&mesh)==STORE_OK &&
           runtime.store.record.wifi_profile_count==0);
    const unsigned before_ap=setup_config_calls,before_mesh=fake_mesh_start_calls;
    fake_mesh_result=MESH_ACCEPTED;
    assert(!start_runtime_network(&runtime) && !runtime.setup_ap &&
           runtime.mesh_started && !fake_web_enabled &&
           setup_config_calls==before_ap && fake_mesh_start_calls==before_mesh+1 &&
           fake_mesh_history_calls>0);
    fake_mesh_result=MESH_UNAVAILABLE;
    puts("mesh-only startup: trusted group starts without station profile; no setup AP");
}

static void test_offline_exit_clock_policy(void) {
    committed_length=0;fake_microseconds=1000000;manual_clock_marker=0;
    initialize_runtime();katmed_time_init(&runtime.time,runtime.boot_domain);
    assert(store_exit_setup(&runtime.store)==STORE_OK);
    publish_ui_owner(&runtime);UiNetworkStatus status={0};network_status(&runtime,&status);
    assert(status.offline_setup_exited && manual_clock_prompt_required(&runtime));
    const UiRequest dismiss={.kind=UI_REQUEST_DISMISS_BOOT};
    assert(submit_ui(&runtime,&dismiss)==UI_SUBMIT_DISMISSED);
    UiRequest set_time={.kind=UI_REQUEST_SET_SYSTEM_TIME};
    snprintf(set_time.value.local_datetime,sizeof(set_time.value.local_datetime),"2026-10-23T14:25");
    assert(submit_ui(&runtime,&set_time)==UI_SUBMIT_COMMITTED);
    publish_ui_owner(&runtime);network_status(&runtime,&status);
    assert(status.offline_setup_exited && !manual_clock_prompt_required(&runtime));
    assert(manual_clock_marker==MANUAL_CLOCK_MARKER && runtime.utc_source==3);
    assert(!runtime.store.record.provision.configured && !runtime.store.record.last_confirmation.valid);

    fake_wall.tv_sec+=60;
    initialize_runtime();katmed_time_init(&runtime.time,runtime.boot_domain);
    runtime.time_sequence=runtime.time_sequence_end;
    fail_commit_on_write=writes+1;
    restore_manual_clock_after_boot(&runtime,ESP_RST_SW);
    fail_commit_on_write=0;
    assert(store_get_status(&runtime.store,NULL,NULL,NULL)==STORE_UNAVAILABLE);
    assert(!clock_sample(runtime.boot_domain).utc_valid && runtime.utc_source==0);
    publish_ui_owner(&runtime);
    assert(manual_clock_prompt_required(&runtime));

    initialize_runtime();katmed_time_init(&runtime.time,runtime.boot_domain);
    restore_manual_clock_after_boot(&runtime,ESP_RST_SW);
    ClockSample current=clock_sample(runtime.boot_domain);
    assert(current.utc_valid && current.quality==CLOCK_HOLDOVER && runtime.utc_source==3);
    assert(current.utc_ms==(int64_t)fake_wall.tv_sec*1000);
    publish_ui_owner(&runtime);network_status(&runtime,&status);
    assert(status.offline_setup_exited && !manual_clock_prompt_required(&runtime));

    initialize_runtime();katmed_time_init(&runtime.time,runtime.boot_domain);
    restore_manual_clock_after_boot(&runtime,ESP_RST_POWERON);
    publish_ui_owner(&runtime);network_status(&runtime,&status);
    assert(!manual_clock_marker && !runtime.utc_source);
    assert(status.offline_setup_exited && manual_clock_prompt_required(&runtime));
    assert(!start_runtime_network(&runtime) && !runtime.setup_ap && !runtime.mesh_started &&
           !fake_web_enabled && !runtime.store.record.last_confirmation.valid);
    puts("offline exit clock: display sets once, soft reboot retains time, cold reboot prompts without setup AP");
}

static void initialize_offline_runtime_at(const char *local_time)
{
    committed_length=0;fail_commit=false;fake_microseconds=1000000;
    fake_mesh_coordinator=false;fake_mesh_connected=false;
    initialize_runtime();katmed_time_init(&runtime.time,runtime.boot_domain);
    const UiRequest dismiss={.kind=UI_REQUEST_DISMISS_BOOT};
    assert(submit_ui(&runtime,&dismiss)==UI_SUBMIT_DISMISSED);
    UiRequest images={.kind=UI_REQUEST_SET_IMAGE_SECONDS};images.value.seconds=28800;
    assert(submit_ui(&runtime,&images)==UI_SUBMIT_COMMITTED);
    StoreProvision offline={0};offline.configured=true;offline.network_mode=STORE_NETWORK_OFFLINE;
    assert(store_save_setup(&runtime.store,&offline)==STORE_OK);
    assert(accept_manual_clock(&runtime,local_time,NULL,true)==KATMED_CONFIG_OK);
    assert(runtime.utc_source==3 && !runtime.mesh_started &&
           clock_sample(runtime.boot_domain).quality==CLOCK_HOLDOVER);
}

static void initialize_offline_runtime(void)
{
    initialize_offline_runtime_at("2026-10-23T14:25");
}

static void test_offline_random_commits_without_mesh(void)
{
    initialize_offline_runtime();
    UiRequest rotation={.kind=UI_REQUEST_SET_ROTATION_MODE};rotation.value.rotation=ROTATION_RANDOM;
    assert(submit_ui(&runtime,&rotation)==UI_SUBMIT_COMMITTED);
    const unsigned before=writes,calls=fake_shared_calls;
    const uint32_t image=runtime.state.image_id;
    const StoreRecord original=runtime.store.record;
    fake_microseconds+=INT64_C(28800000000); /* Actual eight-hour image deadline. */
    ClockSample now=clock_sample(runtime.boot_domain);
    tick_runtime(&runtime,&now);
    assert(!runtime.state.image_due_pending && runtime.state.image_id!=image);
    assert(writes>before && fake_shared_calls==calls &&
           runtime.state.image_remaining_ms==UINT64_C(28800000));
    assert(runtime.store.record.shared.image_seconds==28800 &&
           !memcmp(&runtime.store.record.provision,&original.provision,sizeof(original.provision)) &&
           !memcmp(&runtime.store.record.last_confirmation,&original.last_confirmation,
                   sizeof(original.last_confirmation)) &&
           runtime.store.record.has_history && !runtime.store.record.history.has_last_confirmation &&
           runtime.store.record.pending_count==0 &&
           runtime.state.settings.medication_seconds==original.shared.medication_seconds);
    const uint32_t selected=runtime.state.image_id;
    initialize_runtime();
    assert(runtime.store.record.history.image_id==selected &&
           runtime.state.settings.image_seconds==28800 &&
           runtime.store.record.provision.network_mode==STORE_NETWORK_OFFLINE);
    puts("S-M1 offline RANDOM: elapsed interval selects and durably reopens without Mesh/dose");
    committed_length=0;runtime=(Runtime){0};
}

static void test_offline_manual_deadline_preserves_guards(void)
{
    initialize_offline_runtime();
    ClockSample now=clock_sample(runtime.boot_domain);ManualTimePreview preview;
    assert(app_preview_local_time(&now,14,30,&preview)==APP_OK);
    UiRequest next={.kind=UI_REQUEST_SET_NEXT_LOCAL_TIME};
    next.value.local_time.hour=14;next.value.local_time.minute=30;next.value.local_time.preview=preview;
    const unsigned before=writes,calls=fake_shared_calls;
    assert(submit_ui(&runtime,&next)==UI_SUBMIT_COMMITTED);
    assert(runtime.state.start_reason==START_MANUAL &&
           runtime.state.deadline.regular_utc.ms==preview.regular_utc.ms &&
           runtime.store.record.manual_intent.pending && runtime.store.record.has_history &&
           runtime.store.record.history.start_reason==START_MANUAL &&
           runtime.store.record.history.deadline.regular_utc.ms==preview.regular_utc.ms &&
           writes>before && fake_shared_calls==calls);
    assert(!runtime.store.record.last_confirmation.valid && runtime.store.record.pending_count==0 &&
           runtime.store.record.shared.image_seconds==28800);
    const AppState committed_state=runtime.state;
    const StoreManualIntent committed_intent=runtime.store.record.manual_intent;
    next.value.local_time.preview.regular_utc.ms++;
    assert(submit_ui(&runtime,&next)!=UI_SUBMIT_COMMITTED);
    assert(!memcmp(&runtime.state,&committed_state,sizeof(committed_state)) &&
           !memcmp(&runtime.store.record.manual_intent,&committed_intent,sizeof(committed_intent)));
    /* Existing durable ID reservation precedes Core rejection; it is not a saved deadline. */
    const unsigned committed_writes=writes;
    next.value.local_time.preview=preview;
    runtime.shared_pending=true;
    assert(submit_ui(&runtime,&next)==UI_SUBMIT_UNAVAILABLE && writes==committed_writes);
    runtime.shared_pending=false;runtime.reboot_required=true;
    assert(submit_ui(&runtime,&next)==UI_SUBMIT_UNAVAILABLE && writes==committed_writes);
    runtime.reboot_required=false;runtime.store_ready=false;
    assert(submit_ui(&runtime,&next)==UI_SUBMIT_UNAVAILABLE && writes==committed_writes);
    runtime.store_ready=true;runtime.state.alarm_active=true;
    assert(submit_ui(&runtime,&next)!=UI_SUBMIT_COMMITTED && runtime.state.alarm_active &&
           runtime.store.record.history.deadline.regular_utc.ms==preview.regular_utc.ms);
    runtime.state.alarm_active=false;
    katmed_time_init(&runtime.time,runtime.boot_domain); /* Loss of UTC is not an authority bypass. */
    assert(submit_ui(&runtime,&next)!=UI_SUBMIT_COMMITTED &&
           runtime.store.record.history.deadline.regular_utc.ms==preview.regular_utc.ms &&
           !runtime.store.record.last_confirmation.valid);
    initialize_runtime();
    assert(runtime.store.record.manual_intent.pending &&
           runtime.store.record.history.deadline.regular_utc.ms==preview.regular_utc.ms &&
           runtime.state.settings.image_seconds==28800 &&
           !runtime.store.record.last_confirmation.valid &&
           runtime.store.record.provision.network_mode==STORE_NETWORK_OFFLINE);
    puts("S-M2 offline manual deadline: durable, no Mesh/dose; preview/UTC/alarm/store/reboot/pending guards");
    committed_length=0;runtime=(Runtime){0};
}

static void schedule_manual_due_test(void)
{
    ClockSample now=clock_sample(runtime.boot_domain);ManualTimePreview preview;
    assert(app_preview_local_time(&now,14,30,&preview)==APP_OK);
    UiRequest next={.kind=UI_REQUEST_SET_NEXT_LOCAL_TIME};
    next.value.local_time.hour=14;next.value.local_time.minute=30;next.value.local_time.preview=preview;
    assert(submit_ui(&runtime,&next)==UI_SUBMIT_COMMITTED);
}

static void start_offline_due_test(void)
{
    initialize_offline_runtime();schedule_manual_due_test();
}

static void advance_to_real_due(void)
{
    assert(!runtime.state.alarm_active && runtime.state.start_reason!=START_BOOT);
    assert(runtime.state.deadline.effective_monotonic_ms>(uint64_t)(fake_microseconds/1000));
    fake_microseconds=(int64_t)runtime.state.deadline.effective_monotonic_ms*1000;
    const ClockSample now=clock_sample(runtime.boot_domain);
    assert(now.utc_valid);tick_runtime(&runtime,&now);
    assert(runtime.state.alarm_active && runtime.state.start_reason!=START_BOOT);
}

static void test_night_due_backlight(void)
{
    initialize_offline_runtime_at("2026-10-23T23:55");
    UiRequest bright={.kind=UI_REQUEST_SET_BRIGHTNESS,.value.display_value=37};
    UiRequest enable={.kind=UI_REQUEST_SET_NIGHT_ENABLED,.value.display_value=1};
    assert(submit_ui(&runtime,&bright)==UI_SUBMIT_COMMITTED);
    ClockSample now=clock_sample(runtime.boot_domain);
    assert(brightness_preview(&runtime,1));
    display_ui_poll(&runtime);display_policy_step(&runtime,&now);
    assert(applied_brightness==1 && runtime.brightness_preview==1);
    assert(submit_ui(&runtime,&enable)==UI_SUBMIT_COMMITTED);

    UiRequest next={.kind=UI_REQUEST_SET_NEXT_LOCAL_TIME};
    next.value.local_time.minute=5;
    assert(app_preview_local_time(&now,0,5,&next.value.local_time.preview)==APP_OK);
    assert(submit_ui(&runtime,&next)==UI_SUBMIT_COMMITTED);
    const KatmedConfigRequest get_config={.operation=KATMED_CONFIG_GET};
    KatmedConfigResponse config={0};
    config_execute(&runtime,&get_config,&config);
    assert(config.status==KATMED_CONFIG_OK && config.snapshot.next_due_state==KATMED_DUE_ACTIVE);
    assert(strcmp(config.snapshot.next_due_hhmm,"00:00")==0);
    assert(strcmp(config.snapshot.next_due_regular_hhmm,"00:05")==0);

    runtime.backlight_applied=true;
    backlight_enabled=true;
    const unsigned before=backlight_calls;
    display_policy_step(&runtime,&now);
    assert(!backlight_enabled && backlight_calls==before+1);
    assert(!runtime.brightness_preview && applied_brightness==37);

    advance_to_real_due();
    now=clock_sample(runtime.boot_domain);
    fail_backlight=true;
    display_policy_step(&runtime,&now);
    assert(!backlight_enabled && !runtime.backlight_applied && !ui_display_awake);
    assert(render_ui(&runtime.state,&runtime.local,&now,NULL,false,false, NULL));
    assert(!ui_rendered_alarm);
    const unsigned presses=ui_touch_presses;
    BoardTouch touch={.down=true,.x=120,.y=120,.monotonic_ms=now.monotonic_ms};
    display_touch_sample(&runtime.state,&touch,true);
    assert(ui_touch_presses==presses);

    fail_backlight=false;
    fake_microseconds+=50000;
    now=clock_sample(runtime.boot_domain);
    display_policy_step(&runtime,&now);
    assert(backlight_enabled && ui_display_awake && backlight_calls==before+2 && applied_brightness==37);
    assert(render_ui(&runtime.state,&runtime.local,&now,NULL,false,false, NULL));
    assert(ui_rendered_alarm && "alarm must reach the UI on the first lit tick between scheduled redraws");
    touch.monotonic_ms+=10;
    display_touch_sample(&runtime.state,&touch,true);
    assert(ui_touch_presses==presses);
    touch.down=false;
    touch.monotonic_ms+=10;
    display_touch_sample(&runtime.state,&touch,true);
    touch.down=true;
    touch.monotonic_ms+=10;
    display_touch_sample(&runtime.state,&touch,true);
    assert(ui_touch_presses==presses);
    touch.monotonic_ms=now.monotonic_ms+20;
    display_touch_sample(&runtime.state,&touch,true);
    assert(ui_touch_presses==presses);
    touch.down=false;
    touch.monotonic_ms+=25;
    display_touch_sample(&runtime.state,&touch,true);
    touch.down=true;
    touch.monotonic_ms+=25;
    display_touch_sample(&runtime.state,&touch,true);
    assert(ui_touch_presses==presses+1);
    assert(!runtime.display_policy.wake_until_ms && !runtime.store.record.last_confirmation.valid);

    const UiRequest confirm={.kind=UI_REQUEST_CONFIRM};
    assert(submit_ui(&runtime,&confirm)==UI_SUBMIT_COMMITTED);
    assert(!runtime.state.alarm_active && runtime.store.record.last_confirmation.valid);
    display_policy_step(&runtime,&now);
    assert(!backlight_enabled && backlight_calls==before+3 && !runtime.display_policy.wake_until_ms);
    assert(runtime.store.record.display.brightness==37);

    touch.down=false;
    touch.monotonic_ms=now.monotonic_ms+100;
    display_touch_sample(&runtime.state,&touch,true);
    fake_microseconds+=250000;
    now=clock_sample(runtime.boot_domain);
    touch.down=true;
    touch.monotonic_ms=now.monotonic_ms;
    display_touch_sample(&runtime.state,&touch,true);
    const uint64_t wake_deadline=touch.monotonic_ms+900000;
    assert(runtime.display_policy.wake_until_ms==wake_deadline);
    fail_backlight=true;
    display_policy_step(&runtime,&now);
    assert(!backlight_enabled && !ui_display_awake);
    touch.down=false;
    touch.monotonic_ms+=100;
    display_touch_sample(&runtime.state,&touch,true);

    fake_microseconds+=INT64_C(60000000);
    now=clock_sample(runtime.boot_domain);
    display_policy_step(&runtime,&now);
    assert(!backlight_enabled);
    touch.down=true;
    touch.monotonic_ms=now.monotonic_ms;
    display_touch_sample(&runtime.state,&touch,true);
    assert(ui_touch_presses==presses+1);
    assert(runtime.display_policy.wake_until_ms==wake_deadline &&
           "a second contact in the dark must not extend the wake window");

    fail_backlight=false;
    fake_microseconds+=25000;
    now=clock_sample(runtime.boot_domain);
    display_policy_step(&runtime,&now);
    assert(backlight_enabled && ui_display_awake);
    touch.monotonic_ms=now.monotonic_ms;
    display_touch_sample(&runtime.state,&touch,true);
    assert(ui_touch_presses==presses+1);
    touch.down=false;
    touch.monotonic_ms+=100;
    display_touch_sample(&runtime.state,&touch,true);

    fake_microseconds=(int64_t)(wake_deadline-1)*1000;
    now=clock_sample(runtime.boot_domain);
    display_policy_step(&runtime,&now);
    assert(backlight_enabled);
    fake_microseconds+=1000;
    now=clock_sample(runtime.boot_domain);
    display_policy_step(&runtime,&now);
    assert(!backlight_enabled && !runtime.display_policy.wake_until_ms);
    puts("night due backlight: scheduled alarm, failed wake, queued/held contact quarantine, confirmation and darkening PASS");
}

static void test_offline_deadline_restore(void)
{
    start_offline_due_test();
    const int64_t deadline=runtime.store.record.manual_intent.effective_utc.ms;
    const unsigned shared_calls=fake_shared_calls, notifications=fake_mesh_notifications;
    initialize_runtime();
    katmed_time_init(&runtime.time,runtime.boot_domain);
    const unsigned boot_writes=writes;
    const UiRequest dismiss={.kind=UI_REQUEST_DISMISS_BOOT};
    assert(submit_ui(&runtime,&dismiss)==UI_SUBMIT_DISMISSED && writes==boot_writes);
    ClockSample now=clock_sample(runtime.boot_domain);
    assert(!now.utc_valid);
    restore_manual_if_ready(&runtime,&now);
    assert(runtime.store.record.manual_intent.pending &&
           runtime.state.start_reason==START_BOOT && writes==boot_writes);
    assert(katmed_time_accept_utc(&runtime.time,now.monotonic_ms,deadline-120000,CLOCK_HOLDOVER));
    now=clock_sample(runtime.boot_domain);
    restore_manual_if_ready(&runtime,&now);
    assert(runtime.state.start_reason==START_MANUAL &&
           runtime.state.deadline.effective_utc.ms==deadline);
    const unsigned restored_writes=writes;
    assert(restored_writes==boot_writes+2);
    restore_manual_if_ready(&runtime,&now);
    assert(writes==restored_writes && !runtime.state.has_last_confirmation &&
           !runtime.store.record.last_confirmation.valid && !runtime.store.record.pending_count);
    advance_to_real_due();
    assert(runtime.state.start_reason==START_MANUAL && runtime.state.alarm_active &&
           !runtime.state.has_last_confirmation && !runtime.store.record.last_confirmation.valid);
    const UiRequest confirm={.kind=UI_REQUEST_CONFIRM};
    assert(submit_ui(&runtime,&confirm)==UI_SUBMIT_COMMITTED);
    const EventId confirmed=runtime.store.record.last_confirmation.id;
    assert(runtime.store.record.last_confirmation.valid && !runtime.store.record.manual_intent.pending &&
           !runtime.store.record.pending_count);
    assert(submit_ui(&runtime,&confirm)==UI_SUBMIT_STALE &&
           same_id(runtime.store.record.last_confirmation.id,confirmed));
    assert(shared_calls==fake_shared_calls && notifications==fake_mesh_notifications);
    puts("Offline deadline: no clock waits; reboot restores the exact deadline once; real due and one confirmation PASS");
    committed_length=0;runtime=(Runtime){0};
}

static ClockSample reopen_manual_deadline_for(int64_t utc, StoreBackend offline)
{
    initialize_runtime_for(offline);
    katmed_time_init(&runtime.time,runtime.boot_domain);
    assert(katmed_time_accept_utc(&runtime.time,monotonic_ms(),utc,CLOCK_HOLDOVER));
    const ClockSample now=clock_sample(runtime.boot_domain);
    if (utc<store_active_manual_intent(&runtime.store)->effective_utc.ms) {
        const unsigned before=writes;
        restore_manual_if_ready(&runtime,&now);
        assert(runtime.state.alarm_active && writes==before);
    }
    const UiRequest dismiss={.kind=UI_REQUEST_DISMISS_BOOT};
    assert(submit_ui(&runtime,&dismiss)==UI_SUBMIT_DISMISSED);
    return now;
}

static ClockSample reopen_manual_deadline(int64_t utc)
{
    return reopen_manual_deadline_for(utc,(StoreBackend){0});
}

static void test_offline_after_mesh(bool follower)
{
    committed_length=0;
    offline_length=0;
    fake_microseconds=1000000;
    const StoreBackend offline_io=store_idf_offline_backend(NULL);
    initialize_runtime_for(offline_io);
    StoreProvision mesh={.configured=true,.network_mode=STORE_NETWORK_MESH_ONLY};
    mesh.group[0]=1;
    mesh.secret[0]=2;
    assert(store_save_setup(&runtime.store,&mesh)==STORE_OK);

    const uint64_t peer=follower ? 41 : runtime.boot.device;
    const ClockSample now={1000,9,INT64_C(1792758300000),true,CLOCK_SYNCHRONIZED};
    const SharedSettings defaults=app_default_settings();
    AppState root={0};
    AppEffects effects;
    const EventId origin=follower ? (EventId){peer,2,1} : runtime.boot;
    ClockSample received=now;
    received.domain=runtime.state.clock.domain;
    ClockSample source=follower ? now : received;
    source.monotonic_ms=0;
    source.utc_ms-=2000;
    assert(app_init(&root,&defaults,&source,origin,75,
                    runtime.store.current_catalog)==APP_OK);
    AppState *coordinator=follower ? &root : &runtime.state;
    if (!follower) runtime.state=root;
    assert(app_dismiss_boot_alarm(coordinator,&source,&effects)==APP_OK);
    AppEvent event={.kind=EVENT_SET_MEDICATION_INTERVAL,.id={peer,origin.epoch,2},.sender=peer,
        .round=coordinator->round,.parent_revision=coordinator->revision,.occurred_at=source,
        .coordinator_accepted=true,.value.interval_seconds=1};
    AppResult core=APP_OK;
    if (follower) assert(app_apply_event(coordinator,&event,&source,&effects)==APP_OK);
    else {
        assert(store_next_event_id(&runtime.store,&event.id)==STORE_OK);
        assert(store_apply_event(&runtime.store,coordinator,&event,&source,false,&effects,&core)==STORE_OK);
    }
    source.monotonic_ms+=1000;
    source.utc_ms+=1000;
    assert(app_tick(coordinator,&source,&effects)==APP_OK && coordinator->alarm_active);
    event=(AppEvent){.kind=EVENT_CONFIRM,.id={peer,origin.epoch,3},.sender=peer,
        .round=coordinator->round,.parent_revision=coordinator->revision,.occurred_at=source,
        .coordinator_accepted=true};
    if (follower) assert(app_apply_event(coordinator,&event,&source,&effects)==APP_OK);
    else {
        assert(store_next_event_id(&runtime.store,&event.id)==STORE_OK);
        assert(store_apply_event(&runtime.store,coordinator,&event,&source,false,&effects,&core)==STORE_OK);
    }
    const EventId group_dose=event.id;
    ManualTimePreview preview;
    assert(app_preview_local_time(&source,14,30,&preview)==APP_OK);
    event=(AppEvent){.kind=EVENT_SET_NEXT_LOCAL_TIME,.id={peer,origin.epoch,4},.sender=peer,
        .round=coordinator->round,.parent_revision=coordinator->revision,.occurred_at=source,
        .coordinator_accepted=true,.value.local_time={14,30,preview.regular_utc,preview.effective_utc}};
    if (follower) {
        assert(app_apply_event(&root,&event,&source,&effects)==APP_OK && effects.persistence_required);
        StateSnapshot snapshot;
        assert(app_make_snapshot(&root,&source,&snapshot)==APP_OK);
        event=(AppEvent){.kind=EVENT_ADOPT_SNAPSHOT,.id={peer,2,5},.sender=peer,
            .round=runtime.state.round,.parent_revision=runtime.state.revision,.occurred_at=received,
            .coordinator_accepted=true,.value.snapshot=&snapshot};
        assert(store_apply_event(&runtime.store,&runtime.state,&event,&received,false,&effects,&core)==STORE_OK);
    } else {
        assert(store_next_event_id(&runtime.store,&event.id)==STORE_OK);
        assert(store_apply_event(&runtime.store,coordinator,&event,&source,false,&effects,&core)==STORE_OK);
    }
    const StoreRecord group=runtime.store.record;
    assert(core==APP_OK && group.shared.revision.coordinator==peer &&
           group.manual_intent.pending && !group.manual_intent.offline_local &&
           group.last_confirmation.valid && same_id(group.last_confirmation.id,group_dose));

    const StoreProvision offline={.configured=true,.network_mode=STORE_NETWORK_OFFLINE};
    assert(store_save_setup(&runtime.store,&offline)==STORE_OK);
    ClockSample local=reopen_manual_deadline_for(now.utc_ms,offline_io);
    assert(runtime.store.offline_active && runtime.store.offline_status==STORE_OK &&
           runtime.state.revision.coordinator==runtime.boot.device &&
           !store_active_manual_intent(&runtime.store)->pending &&
           !store_active_confirmation(&runtime.store)->valid);
    const UiRequest medication={.kind=UI_REQUEST_SET_MEDICATION_SECONDS,.value.seconds=86400};
    const UiRequest images={.kind=UI_REQUEST_SET_IMAGE_SECONDS,.value.seconds=60};
    const UiRequest random={.kind=UI_REQUEST_SET_ROTATION_MODE,.value.rotation=ROTATION_RANDOM};
    assert(submit_ui(&runtime,&medication)==UI_SUBMIT_COMMITTED &&
           submit_ui(&runtime,&images)==UI_SUBMIT_COMMITTED &&
           submit_ui(&runtime,&random)==UI_SUBMIT_COMMITTED);
    assert(app_preview_local_time(&local,14,40,&preview)==APP_OK);
    const UiRequest next={.kind=UI_REQUEST_SET_NEXT_LOCAL_TIME,
        .value.local_time={14,40,preview}};
    assert(submit_ui(&runtime,&next)==UI_SUBMIT_COMMITTED);
    const int64_t deadline=INT64_C(1792759200000);
    const unsigned before_repeat=offline_writes;
    assert(store_save_setup(&runtime.store,&offline)==STORE_OK && offline_writes==before_repeat &&
           store_active_manual_intent(&runtime.store)->effective_utc.ms==deadline);

    local=reopen_manual_deadline_for(now.utc_ms,offline_io);
    assert(runtime.state.settings.medication_seconds==86400 &&
           runtime.state.settings.image_seconds==60 &&
           runtime.state.settings.rotation==ROTATION_RANDOM);
    restore_manual_if_ready(&runtime,&local);
    assert(runtime.state.start_reason==START_MANUAL && runtime.state.deadline.effective_utc.ms==deadline &&
           !runtime.state.has_last_confirmation && !store_active_confirmation(&runtime.store)->valid);
    const unsigned after_restore=offline_writes;
    restore_manual_if_ready(&runtime,&local);
    assert(offline_writes==after_restore);
    const unsigned notifications=fake_mesh_notifications, mesh_calls=fake_shared_calls;
    for (unsigned i=0;i<3;++i) {
        const uint32_t prior_image=runtime.state.image_id;
        fake_microseconds+=60000000;
        local=clock_sample(runtime.boot_domain);
        tick_runtime(&runtime,&local);
        assert(runtime.state.image_id!=prior_image && !runtime.state.alarm_active &&
               runtime.state.deadline.effective_utc.ms==deadline);
    }
    advance_to_real_due();
    const UiRequest confirm={.kind=UI_REQUEST_CONFIRM};
    assert(submit_ui(&runtime,&confirm)==UI_SUBMIT_COMMITTED);
    const StoreConfirmationHistory local_dose=*store_active_confirmation(&runtime.store);
    assert(local_dose.valid && local_dose.id.device==runtime.boot.device &&
           !same_id(group_dose,local_dose.id) && !store_active_manual_intent(&runtime.store)->pending &&
           fake_mesh_notifications==notifications && fake_shared_calls==mesh_calls);
    const unsigned after_confirm=offline_writes;
    assert(submit_ui(&runtime,&confirm)==UI_SUBMIT_STALE && offline_writes==after_confirm);
    assert(store_save_setup(&runtime.store,&mesh)==STORE_OK);
    initialize_runtime_for(offline_io);
    const StoreRecord *returned=&runtime.store.record;
    assert(returned->shared.revision.number==group.shared.revision.number &&
           returned->shared.revision.coordinator==peer &&
           returned->history.revision.number==group.history.revision.number &&
           returned->history.revision.coordinator==peer &&
           same_id(returned->manual_intent.source,group.manual_intent.source) &&
           returned->manual_intent.effective_utc.ms==group.manual_intent.effective_utc.ms &&
           returned->pending_count==group.pending_count && returned->conflict_count==group.conflict_count &&
           returned->last_confirmation.valid && same_id(returned->last_confirmation.id,group_dose) &&
           returned->shared.medication_seconds==group.shared.medication_seconds &&
           returned->shared.image_seconds==group.shared.image_seconds && returned->shared.rotation==group.shared.rotation &&
           !memcmp(returned->bound_group,group.bound_group,sizeof(group.bound_group)));
    assert(!runtime.store.offline_active &&
           same_id(store_active_confirmation(&runtime.store)->id,group_dose));
    if (follower) {
        source.utc_ms+=1000;
        source.monotonic_ms+=1000;
        assert(app_preview_local_time(&source,14,50,&preview)==APP_OK);
        event=(AppEvent){.kind=EVENT_SET_NEXT_LOCAL_TIME,.id={peer,2,6},.sender=peer,
            .round=root.round,.parent_revision=root.revision,.occurred_at=source,
            .coordinator_accepted=true,.value.local_time={14,50,preview.regular_utc,preview.effective_utc}};
        assert(app_apply_event(&root,&event,&source,&effects)==APP_OK);
        StateSnapshot later;
        assert(app_make_snapshot(&root,&source,&later)==APP_OK);
        received=(ClockSample){runtime.state.clock.monotonic_ms,runtime.boot_domain,
                               source.utc_ms,true,CLOCK_SYNCHRONIZED};
        event=(AppEvent){.kind=EVENT_ADOPT_SNAPSHOT,.id={peer,2,7},.sender=peer,
            .round=runtime.state.round,.parent_revision=runtime.state.revision,.occurred_at=received,
            .coordinator_accepted=true,.value.snapshot=&later};
        assert(store_apply_event(&runtime.store,&runtime.state,&event,&received,false,&effects,&core)==STORE_OK &&
               core==APP_OK && runtime.state.revision.number>group.history.revision.number &&
               same_id(store_active_confirmation(&runtime.store)->id,group_dose));
    }
    assert(store_save_setup(&runtime.store,&offline)==STORE_OK);
    (void)reopen_manual_deadline_for(now.utc_ms,offline_io);
    assert(store_active_confirmation(&runtime.store)->valid &&
           same_id(store_active_confirmation(&runtime.store)->id,local_dose.id) &&
           !store_active_manual_intent(&runtime.store)->pending);
    printf("Offline after persisted Mesh %s: local 14:40, three random images, one local dose, shared rejoin and local history PASS\n",
           follower ? "follower" : "root");
    committed_length=0;
    offline_length=0;
    runtime=(Runtime){0};
}

static void test_offline_domain_transactions(void)
{
    committed_length=offline_length=0;
    const StoreBackend io=store_idf_offline_backend(NULL);
    initialize_runtime_for(io);
    const StoreProvision offline={.configured=true,.network_mode=STORE_NETWORK_OFFLINE};
    StoreProvision mesh={.configured=true,.network_mode=STORE_NETWORK_MESH_ONLY};
    mesh.group[0]=1;
    mesh.secret[0]=2;
    assert(store_save_setup(&runtime.store,&mesh)==STORE_OK);

    const unsigned before=writes;
    offline_commit_unknown=true;
    assert(store_save_setup(&runtime.store,&offline)==STORE_COMMIT_UNKNOWN &&
           writes==before && offline_length==sizeof(offline_blob));
    offline_commit_unknown=false;
    initialize_runtime_for(io);
    assert(!runtime.store.offline_active && runtime.store.record.provision.network_mode==STORE_NETWORK_MESH_ONLY);

    fail_commit_on_write=writes+1;
    assert(store_save_setup(&runtime.store,&offline)==STORE_COMMIT_UNKNOWN);
    initialize_runtime_for(io);
    assert(!runtime.store.offline_active && runtime.store.record.provision.network_mode==STORE_NETWORK_MESH_ONLY);

    commit_then_unknown_on_write=writes+1;
    assert(store_save_setup(&runtime.store,&offline)==STORE_COMMIT_UNKNOWN);
    const int64_t soon=INT64_C(1792758300000);
    ClockSample now=reopen_manual_deadline_for(soon,io);
    assert(runtime.store.offline_active && runtime.store.offline_status==STORE_OK &&
           !store_active_manual_intent(&runtime.store)->pending);
    schedule_manual_due_test();
    const int64_t deadline=store_active_manual_intent(&runtime.store)->effective_utc.ms;
    assert(deadline==INT64_C(1792758600000));

    initialize_runtime_for(io);
    katmed_time_init(&runtime.time,runtime.boot_domain);
    const UiRequest dismiss={.kind=UI_REQUEST_DISMISS_BOOT};
    assert(submit_ui(&runtime,&dismiss)==UI_SUBMIT_DISMISSED);
    now=clock_sample(runtime.boot_domain);
    const unsigned before_clock=offline_writes;
    assert(!now.utc_valid);
    restore_manual_if_ready(&runtime,&now);
    assert(offline_writes==before_clock && store_active_manual_intent(&runtime.store)->pending);
    now=reopen_manual_deadline_for(deadline,io);
    restore_manual_if_ready(&runtime,&now);
    assert(runtime.manual_restore_status==KATMED_RESTORE_EXPIRED &&
           !store_active_manual_intent(&runtime.store)->pending &&
           !runtime.state.alarm_active && !store_active_confirmation(&runtime.store)->valid);

    schedule_manual_due_test(); /* At 14:30, this schedules the following day. */
    const StoreManualIntent held=*store_active_manual_intent(&runtime.store);
    fail_commit_on_write=writes+1;
    assert(store_save_setup(&runtime.store,&mesh)==STORE_COMMIT_UNKNOWN);
    initialize_runtime_for(io);
    assert(runtime.store.offline_active && same_id(store_active_manual_intent(&runtime.store)->source,held.source));
    commit_then_unknown_on_write=writes+1;
    assert(store_save_setup(&runtime.store,&mesh)==STORE_COMMIT_UNKNOWN);
    initialize_runtime_for(io);
    assert(!runtime.store.offline_active);
    assert(store_save_setup(&runtime.store,&offline)==STORE_OK);
    initialize_runtime_for(io);
    assert(runtime.store.offline_active && !store_active_manual_intent(&runtime.store)->pending);

    offline_read_failed=true;
    initialize_runtime_for(io);
    assert(runtime.store.offline_active && runtime.store.offline_status==STORE_IO &&
           !store_active_manual_intent(&runtime.store)->pending);
    const unsigned before_fault=offline_writes;
    const UiRequest interval={.kind=UI_REQUEST_SET_IMAGE_SECONDS,.value.seconds=120};
    assert(submit_ui(&runtime,&interval)==UI_SUBMIT_UNAVAILABLE && offline_writes==before_fault);
    offline_read_failed=false;
    offline_blob[0]^=1;
    initialize_runtime_for(io);
    assert(runtime.store.offline_active && runtime.store.offline_status==STORE_CORRUPT &&
           submit_ui(&runtime,&interval)==UI_SUBMIT_UNAVAILABLE && offline_writes==before_fault);
    offline_blob[0]^=1;
    initialize_runtime_for(io);
    assert(runtime.store.offline_status==STORE_OK);
    const uint32_t prior_images=runtime.state.settings.image_seconds;
    KatmedConfigRequest web={.operation=KATMED_CONFIG_SAVE,.field=KATMED_CONFIG_IMAGE_HOURS,.value="2"};
    config_revision(&runtime,web.revision);
    KatmedConfigResponse response;
    offline_commit_unknown=true;
    config_execute(&runtime,&web,&response);
    assert(response.status==KATMED_CONFIG_COMMIT_UNKNOWN && runtime.state.settings.image_seconds==prior_images);
    offline_commit_unknown=false;
    initialize_runtime_for(io);
    assert(runtime.store.offline_status==STORE_OK && runtime.state.settings.image_seconds==7200 &&
           runtime.store.record.shared.image_seconds==prior_images);
    puts("Offline transactions: no authority before mode commit, uncertain entry/exit, no-clock/exact expiry, corrupt and unavailable are fail-closed PASS");
    committed_length=offline_length=0;
    runtime=(Runtime){0};
}

static void test_offline_domain_legacy(void)
{
    committed_length=offline_length=0;
    initialize_offline_runtime();
    StoreProvision mesh={.configured=true,.network_mode=STORE_NETWORK_MESH_ONLY};
    mesh.group[0]=1;
    mesh.secret[0]=2;
    const StoreProvision offline={.configured=true,.network_mode=STORE_NETWORK_OFFLINE};
    assert(store_save_setup(&runtime.store,&mesh)==STORE_OK && store_save_setup(&runtime.store,&offline)==STORE_OK);
    schedule_manual_due_test(); /* Persist a real 15d/v16 explicitly marked intent. */
    const StoreManualIntent legacy=runtime.store.record.manual_intent;
    assert(legacy.pending && legacy.offline_local && committed[4]==16);
    const StoreBackend io=store_idf_offline_backend(NULL);
    fail_commit_on_write=writes+2; /* Power loss after local commit, before consuming the marked source. */
    assert(store_open_with_offline(&runtime.store,(StoreBackend){NULL,test_read,test_write},io,
        runtime.boot.device,(const uint8_t[32]){1,2,3},75,&(StoreRecovery){0})!=STORE_OK);
    const unsigned first_migration=offline_writes;
    initialize_runtime_for(io);
    assert(runtime.store.offline_status==STORE_OK && offline_writes==first_migration &&
           !runtime.store.record.manual_intent.pending &&
           same_id(store_active_manual_intent(&runtime.store)->source,legacy.source) &&
           store_active_manual_intent(&runtime.store)->effective_utc.ms==legacy.effective_utc.ms &&
           !store_active_confirmation(&runtime.store)->valid);
    initialize_runtime_for(io);
    assert(offline_writes==first_migration &&
           same_id(store_active_manual_intent(&runtime.store)->source,legacy.source));
    puts("Offline v16 migration: bound explicit local provenance copied once, interrupted cleanup idempotent, no inferred dose PASS");
    committed_length=offline_length=0;
    runtime=(Runtime){0};
}

static void test_offline_deadline_provenance(void)
{
    StoreProvision mesh={.configured=true,.network_mode=STORE_NETWORK_MESH_ONLY};
    memset(mesh.group,1,sizeof(mesh.group));memset(mesh.secret,2,sizeof(mesh.secret));
    const StoreProvision offline={.configured=true,.network_mode=STORE_NETWORK_OFFLINE};

    initialize_offline_runtime();
    assert(store_save_setup(&runtime.store,&mesh)==STORE_OK);
    assert(store_save_setup(&runtime.store,&mesh)==STORE_OK);
    runtime.mesh_started=true;fake_mesh_coordinator=true;fake_mesh_result=MESH_ACCEPTED;
    schedule_manual_due_test();
    const StoreManualIntent shared=runtime.store.record.manual_intent;
    assert(shared.pending && !shared.offline_local);
    assert(store_save_setup(&runtime.store,&offline)==STORE_OK);
    const int64_t deadline=shared.effective_utc.ms;
    ClockSample now=reopen_manual_deadline(deadline-120000);
    const unsigned before=writes, prior_shared_calls=fake_shared_calls;
    restore_manual_if_ready(&runtime,&now);
    assert(runtime.state.start_reason==START_BOOT && !runtime.state.alarm_active &&
           runtime.store.record.manual_intent.pending && writes==before);
    assert(fake_shared_calls==prior_shared_calls);

    initialize_offline_runtime();
    assert(store_save_setup(&runtime.store,&mesh)==STORE_OK);
    assert(store_save_setup(&runtime.store,&offline)==STORE_OK);
    schedule_manual_due_test();
    const StoreManualIntent local=runtime.store.record.manual_intent;
    assert(local.pending && local.offline_local && same_id(local.source,shared.source) &&
           !memcmp(local.bound_group,shared.bound_group,sizeof(local.bound_group)) &&
           local.revision.number==shared.revision.number &&
           local.revision.coordinator==shared.revision.coordinator &&
           local.effective_utc.ms==deadline);
    now=reopen_manual_deadline(deadline-120000);
    restore_manual_if_ready(&runtime,&now);
    assert(runtime.state.start_reason==START_MANUAL &&
           runtime.state.deadline.effective_utc.ms==deadline &&
           runtime.store.record.manual_intent.offline_local);
    StoreProvision foreign=mesh;
    ++foreign.group[0];
    assert(store_save_setup(&runtime.store,&foreign)==STORE_STALE &&
           runtime.store.record.manual_intent.offline_local);
    assert(store_save_setup(&runtime.store,&mesh)==STORE_OK &&
           !runtime.store.record.manual_intent.pending && runtime.store.record.has_history);
    initialize_runtime();
    runtime.mesh_started=true;
    now=clock_sample(runtime.boot_domain);
    restore_manual_if_ready(&runtime,&now);
    assert(fake_shared_calls==prior_shared_calls && !runtime.store.record.manual_intent.pending);
    assert(store_save_setup(&runtime.store,&offline)==STORE_OK);
    initialize_runtime();
    assert(!runtime.store.record.manual_intent.pending); /* No adoption across the mode round trip. */

    for (int64_t offset=0;offset<=1000;offset+=1000) {
        start_offline_due_test();
        const int64_t effective=runtime.store.record.manual_intent.effective_utc.ms;
        now=reopen_manual_deadline(effective+offset);
        restore_manual_if_ready(&runtime,&now);
        assert(runtime.manual_restore_status==KATMED_RESTORE_EXPIRED &&
               !runtime.store.record.manual_intent.pending && runtime.state.start_reason==START_BOOT &&
               !runtime.state.alarm_active && !runtime.store.record.last_confirmation.valid);
    }
    puts("Offline deadline provenance: same-bound same-source Mesh intent stays paused, explicit local restores; mode exit and exact/late expiry PASS");
    committed_length=0;runtime=(Runtime){0};fake_mesh_coordinator=false;
    fake_mesh_result=MESH_UNAVAILABLE;fake_shared_calls=0;
}

static void test_offline_confirmations_do_not_fill_mesh_queue(void)
{
    start_offline_due_test();
    const UiRequest confirm={.kind=UI_REQUEST_CONFIRM};
    const unsigned notifications=fake_mesh_notifications;
    bool all_local=true;
    for(unsigned i=0;i<10;++i) {
        advance_to_real_due();
        const UiSubmitResult result=submit_ui(&runtime,&confirm);
        assert((result==UI_SUBMIT_COMMITTED || result==UI_SUBMIT_PENDING) && !runtime.state.alarm_active);
        all_local=all_local && result==UI_SUBMIT_COMMITTED &&
                  !runtime.state.confirmation_pending_sync && runtime.store.record.pending_count==0;
        assert(runtime.state.has_last_confirmation &&
               runtime.store.record.last_confirmation.valid &&
               runtime.store.record.last_confirmation.id.sequence==runtime.state.last_confirmation_id.sequence &&
               runtime.store.record.history.last_confirmation_id.sequence==runtime.state.last_confirmation_id.sequence &&
               runtime.store.record.shared.image_seconds==28800);
        const uint64_t dose_sequence=runtime.state.last_confirmation_id.sequence;
        const UiSubmitResult duplicate=submit_ui(&runtime,&confirm);
        assert(duplicate!=UI_SUBMIT_COMMITTED && duplicate!=UI_SUBMIT_PENDING &&
               !runtime.state.alarm_active && runtime.state.last_confirmation_id.sequence==dose_sequence);
    }
    assert(all_local && runtime.store.record.pending_count==0 && fake_mesh_notifications==notifications);
    const StoreConfirmationHistory last=runtime.store.record.last_confirmation;
    initialize_runtime();
    const unsigned before_boot=writes;
    assert(runtime.state.start_reason==START_BOOT);
    assert(submit_ui(&runtime,&confirm)==UI_SUBMIT_STALE && writes==before_boot &&
           runtime.store.record.pending_count==0);
    assert(runtime.store.record.last_confirmation.valid==last.valid &&
           same_id(runtime.store.record.last_confirmation.id,last.id) &&
           runtime.store.record.last_confirmation.occurred_at.utc_ms==last.occurred_at.utc_ms);

    /* Real disconnected Mesh follower confirmations retain their existing outbox. */
    initialize_offline_runtime();
    StoreProvision mesh={0};mesh.configured=true;mesh.network_mode=STORE_NETWORK_MESH_ONLY;
    memset(mesh.group,1,sizeof(mesh.group));memset(mesh.secret,2,sizeof(mesh.secret));
    assert(store_save_setup(&runtime.store,&mesh)==STORE_OK);
    StoreProvision local={0};local.configured=true;local.network_mode=STORE_NETWORK_OFFLINE;
    assert(store_save_setup(&runtime.store,&local)==STORE_OK);
    schedule_manual_due_test(); /* Bind first; never carry an unbound intent into a different group. */
    assert(store_save_setup(&runtime.store,&mesh)==STORE_OK);
    runtime.mesh_started=true;fake_mesh_connected=false;fake_mesh_coordinator=false;
    for(unsigned i=0;i<KATMED_STORE_PENDING_MAX;++i) {
        advance_to_real_due();
        assert(submit_ui(&runtime,&confirm)==UI_SUBMIT_PENDING &&
               runtime.store.record.pending_count==i+1 && runtime.state.confirmation_pending_sync);
    }
    advance_to_real_due();
    assert(submit_ui(&runtime,&confirm)==UI_SUBMIT_UNAVAILABLE && runtime.state.alarm_active);
    const StoreRecord prior=runtime.store.record;
    StoreProvision offline={0};offline.configured=true;offline.network_mode=STORE_NETWORK_OFFLINE;
    assert(store_save_setup(&runtime.store,&offline)==STORE_OK);runtime.mesh_started=false;
    runtime.shared_pending=true;unsigned before=writes;
    assert(submit_ui(&runtime,&confirm)==UI_SUBMIT_UNAVAILABLE && writes==before && runtime.state.alarm_active);
    runtime.shared_pending=false;runtime.reboot_required=true;
    assert(submit_ui(&runtime,&confirm)==UI_SUBMIT_UNAVAILABLE && writes==before);
    runtime.reboot_required=false;runtime.store_ready=false;
    assert(submit_ui(&runtime,&confirm)==UI_SUBMIT_UNAVAILABLE && writes==before);
    runtime.store_ready=true;
    const uint64_t coordinator=runtime.state.revision.coordinator;
    runtime.state.revision.coordinator=coordinator+1;
    assert(submit_ui(&runtime,&confirm)==UI_SUBMIT_UNAVAILABLE && writes==before);
    runtime.state.revision.coordinator=coordinator;runtime.mesh_started=true;
    assert(submit_ui(&runtime,&confirm)==UI_SUBMIT_UNAVAILABLE && writes==before);
    runtime.mesh_started=false;
    assert(submit_ui(&runtime,&confirm)==UI_SUBMIT_COMMITTED && !runtime.state.alarm_active &&
           runtime.store.record.pending_count==KATMED_STORE_PENDING_MAX &&
           !memcmp(runtime.store.record.pending,prior.pending,sizeof(prior.pending)) &&
           !memcmp(runtime.store.record.bound_group,prior.bound_group,sizeof(prior.bound_group)));
    puts("S-M3: ten real Offline due confirmations, Boot/duplicate guards, follower queue and prior pending preserved");
    committed_length=0;runtime=(Runtime){0};
    fake_mesh_notifications=0;fake_shared_calls=0;
    fake_mesh_connected=false;fake_mesh_coordinator=false;
}

static void test_orientation_mode(void)
{
    initialize_runtime();
    const unsigned before=writes;
    const bool c6=orientation_auto_supported();
    assert(orientation_auto_for(&runtime)==c6);
    const AppState state=runtime.state;
    sensed_valid=true;
    if (c6) {
        const Orientation initial=runtime.local.orientation;
        const Orientation applied=board_orientation;
        sensed_orientation=(Orientation)((initial+1)%4);
        veto_display_rebuild=true;
        poll_display_orientation(&runtime);
        assert(runtime.local.orientation==initial && board_orientation==applied);
        veto_display_rebuild=false;
        poll_display_orientation(&runtime);
        assert(runtime.local.orientation==sensed_orientation && board_orientation==sensed_orientation);
    }
    for(unsigned i=0;i<10;++i){sensed_orientation=(Orientation)(i%4);poll_display_orientation(&runtime);}
    assert(writes==before && memcmp(&state,&runtime.state,sizeof(state))==0);
    if(c6)assert(runtime.local.orientation==ORIENTATION_90);
    sensed_valid=false;
    UiRequest manual={.kind=UI_REQUEST_SET_ORIENTATION};
    manual.value.orientation=runtime.local.orientation;
    assert(submit_ui(&runtime,&manual)==UI_SUBMIT_COMMITTED);
    assert(writes==before+(c6 ? 1u : 0u));
    assert(!orientation_auto_for(&runtime));
    sensed_valid=true;sensed_orientation=ORIENTATION_180;poll_display_orientation(&runtime);
    assert(runtime.local.orientation==manual.value.orientation);
    const unsigned selected=writes;
    assert(submit_ui(&runtime,&manual)==UI_SUBMIT_COMMITTED && writes==selected);
    assert(memcmp(&state,&runtime.state,sizeof(state))==0);
    initialize_runtime();
    assert(!orientation_auto_for(&runtime));
    UiRequest automatic={.kind=UI_REQUEST_SET_ORIENTATION_AUTOMATIC};
    assert(submit_ui(&runtime,&automatic)==(c6 ? UI_SUBMIT_COMMITTED : UI_SUBMIT_REJECTED));
    assert(orientation_auto_for(&runtime)==c6);
    KatmedConfigSnapshot snapshot={0};config_snapshot(&runtime,&snapshot);
    assert(snapshot.orientation_auto_supported==c6 && snapshot.orientation_automatic==c6);
    const unsigned pose_writes=writes;
    const Orientation initial=runtime.local.orientation;
    if(c6) {
        runtime.local.orientation=(Orientation)((initial+1)%4);
        KatmedConfigSnapshot moved={0};config_snapshot(&runtime,&moved);
        assert(strcmp(snapshot.revision,moved.revision)==0 && writes==pose_writes);
        runtime.local.orientation=initial;
    }
    // Web and display share the same policy command and CAS revision.
    KatmedConfigRequest request={.operation=KATMED_CONFIG_SAVE,.field=KATMED_CONFIG_ORIENTATION};
    snprintf(request.revision,sizeof(request.revision),"%s",snapshot.revision);
    snprintf(request.value,sizeof(request.value),"auto");
    const Orientation saved_startup_angle=runtime.store.record.local.orientation;
    if(c6) {
        sensed_orientation=(Orientation)((saved_startup_angle+1)%4);
        poll_display_orientation(&runtime);
        assert(runtime.local.orientation==sensed_orientation);
    }
    KatmedConfigResponse reply={0};config_execute(&runtime,&request,&reply);
    assert(reply.status==(c6 ? KATMED_CONFIG_OK : KATMED_CONFIG_INVALID));
    if(c6) {
        assert(writes==pose_writes);
        assert(runtime.store.record.local.orientation==saved_startup_angle);
        assert(runtime.local.orientation==sensed_orientation);
        assert(strcmp(snapshot.revision,reply.snapshot.revision)==0);
    }
    // The LVGL callback only queues. The app loop owns mode, angle and Store.
    display_ui_publish(&runtime);
    manual.value.orientation=runtime.local.orientation;
    const unsigned queued_writes=writes;
    assert(submit_ui_dispatch(&runtime,&manual)==UI_SUBMIT_QUEUED);
    assert(writes==queued_writes && orientation_auto_for(&runtime)==c6);
    assert(submit_ui_dispatch(&runtime,&automatic)==UI_SUBMIT_UNAVAILABLE);
    display_ui_poll(&runtime);
    assert(!orientation_auto_for(&runtime) && !orientation_automatic(&runtime));
    assert(runtime.local.orientation==manual.value.orientation);
    UiRequest done;UiSubmitResult completion;
    assert(display_mb_result(&display_mailbox,&done,&completion));
    assert(done.kind==manual.kind && done.value.orientation==manual.value.orientation &&
           completion==UI_SUBMIT_COMMITTED);
    sensed_valid=true;sensed_orientation=(Orientation)((manual.value.orientation+1)%4);
    poll_display_orientation(&runtime);
    assert(runtime.local.orientation==manual.value.orientation);
    // UI getters read only the last published mode, not live owner state.
    runtime.store.record.orientation_manual=false;
    assert(!orientation_automatic(&runtime));
    runtime.store.record.orientation_manual=c6;
    assert(submit_ui_dispatch(&runtime,&automatic)==UI_SUBMIT_QUEUED);
    fail_commit=true;display_ui_poll(&runtime);fail_commit=false;
    assert(display_mb_result(&display_mailbox,&done,&completion));
    assert(done.kind==automatic.kind && completion==(c6 ? UI_SUBMIT_UNAVAILABLE : UI_SUBMIT_REJECTED));
    assert(!orientation_automatic(&runtime));
    // An uncertain commit faults the Store. Recover from durable state before
    // a later attempt; never treat the failed transition as an auto-mode pass.
    initialize_runtime();display_ui_publish(&runtime);
    assert(submit_ui_dispatch(&runtime,&automatic)==UI_SUBMIT_QUEUED);
    display_ui_poll(&runtime);
    assert(display_mb_result(&display_mailbox,&done,&completion));
    assert(done.kind==automatic.kind && completion==(c6 ? UI_SUBMIT_COMMITTED : UI_SUBMIT_REJECTED));
    assert(orientation_automatic(&runtime)==c6);

    /* A transient board failure can prevent the immediate Store rollback. */
    sensed_valid=false;
    manual.value.orientation=ORIENTATION_0;
    assert(submit_ui(&runtime,&manual)==UI_SUBMIT_COMMITTED);
    assert(board_orientation==ORIENTATION_0 && runtime.local.orientation==ORIENTATION_0);
    failed_orientation=ORIENTATION_0;
    orientation_failures=2;
    manual.value.orientation=ORIENTATION_90;
    fail_commit=true;
    assert(submit_ui(&runtime,&manual)==UI_SUBMIT_UNAVAILABLE);
    fail_commit=false;
    assert(runtime.local.orientation==ORIENTATION_0 && board_orientation==ORIENTATION_90);
    const unsigned failed_writes=writes;
    fail_ui_lock=true;
    poll_display_orientation(&runtime);
    fail_ui_lock=false;
    assert(board_orientation==ORIENTATION_90 && orientation_failures==1);
    poll_display_orientation(&runtime);
    assert(board_orientation==ORIENTATION_90);
    poll_display_orientation(&runtime);
    assert(board_orientation==ORIENTATION_0 && runtime.local.orientation==ORIENTATION_0 &&
           !orientation_failures && writes==failed_writes);
    /* The displayed sensor angle is independent of the stored startup angle.
     * Saving the clock style must preserve both, even when they differ. */
    initialize_runtime();
    if (c6) assert(submit_ui(&runtime,&automatic)==UI_SUBMIT_COMMITTED);
    const Orientation saved_angle=runtime.store.record.local.orientation;
    sensed_orientation=(Orientation)((saved_angle+1)%4);
    sensed_valid=true;
    poll_display_orientation(&runtime);
    const Orientation shown_angle=c6 ? sensed_orientation : saved_angle;
    assert(runtime.local.orientation==shown_angle);
    const ClockStyle next_style=runtime.local.clock_style==ANALOG ? DIGITAL_LARGE : ANALOG;
    const UiRequest style={.kind=UI_REQUEST_SET_CLOCK_STYLE,.value.clock_style=next_style};
    const unsigned before_style=writes;
    assert(submit_ui(&runtime,&style)==UI_SUBMIT_COMMITTED && writes==before_style+1);
    assert(runtime.local.clock_style==next_style && runtime.local.orientation==shown_angle);
    assert(runtime.store.record.local.orientation==saved_angle);
    sensed_valid=false;
    initialize_runtime();
    assert(runtime.local.orientation==saved_angle && runtime.local.clock_style==next_style);
    assert(orientation_auto_for(&runtime)==c6);
    puts("orientation clock style: sensor pose stays live and saved startup angle survives reopen");
    printf("orientation main C%d: persistence, reboot, Web, automatic mode and rollback retry PASS\n",c6 ? 6 : 3);
}

static void test_boot_factory_identity(void)
{
    boot_mac_error=boot_mac_zero=boot_zero_epoch=false;boot_legacy_calls=0;
    EventId id={0};assert(boot_identity(&id));
    assert(id.device==UINT64_C(0x021324354657) && id.epoch!=0 && id.sequence==1);
    assert(boot_legacy_calls==0);
    struct {uint8_t mac[6],sentinel[2];} out={{0},{0xa5,0x5a}};
    assert(esp_read_mac(out.mac,ESP_MAC_EFUSE_FACTORY)==ESP_OK);
    assert(out.sentinel[0]==0xa5 && out.sentinel[1]==0x5a);
    EventId unchanged=id;boot_mac_error=true;assert(!boot_identity(&id));
    assert(memcmp(&id,&unchanged,sizeof(id))==0);boot_mac_error=false;
    boot_mac_zero=true;assert(!boot_identity(&id));boot_mac_zero=false;
    assert(memcmp(&id,&unchanged,sizeof(id))==0);
    boot_zero_epoch=true;assert(boot_identity(&id) && id.epoch==1 && id.sequence==1);
    boot_zero_epoch=false;fake_random_counter=UINT32_C(0x12345678);
    // Do not conceal the pre-existing Store identity boundary with a migration/bypass.
    committed_length=0;Store store;StoreRecovery recovery;uint8_t catalog[KATMED_CATALOG_BYTES]={3};
    const StoreBackend backend={NULL,test_read,test_write};
    assert(store_open(&store,backend,UINT64_C(0x021324fffe35),catalog,75,&recovery)==STORE_OK);
    const unsigned before=writes;
    assert(store_open(&store,backend,UINT64_C(0x021324354657),catalog,75,&recovery)==STORE_CORRUPT);
    assert(writes==before);committed_length=0;
    puts("boot identity: actual producer fixed factoryMAC48, sentinel6/error/zero/epoch/C3contract; mismatched persisted Store identity stays failclosed PASS");
}

static void test_display_app_loop_bridge(void) {
    initialize_runtime();display_ui_publish(&runtime);
    unsigned before=writes;
    UiRequest request={.kind=UI_REQUEST_SET_BRIGHTNESS};request.value.display_value=25;
    assert(submit_ui_dispatch(&runtime,&request)==UI_SUBMIT_QUEUED && writes==before);
    KatmedDisplaySettings snapshot;display_settings(&runtime,&snapshot);assert(snapshot.brightness==100);
    probe_display_write=true;display_ui_poll(&runtime);probe_display_write=false;
    assert(display_write_probes && runtime.store.record.display.brightness==25);
    display_settings(&runtime,&snapshot);assert(snapshot.brightness==25);
    UiRequest done;UiSubmitResult result;
    assert(display_mb_result(&display_mailbox,&done,&result) && done.kind==request.kind && result==UI_SUBMIT_COMMITTED);
    request.kind=UI_REQUEST_COPY_NIGHT;assert(submit_ui_dispatch(&runtime,&request)==UI_SUBMIT_QUEUED);
    display_ui_poll(&runtime);
    assert(display_mb_result(&display_mailbox,&done,&result) && done.kind==UI_REQUEST_COPY_NIGHT && result==UI_SUBMIT_UNAVAILABLE);
    assert(!runtime.display_policy.wake_until_ms);
    puts("N-M1 real Main bridge: callback no Store/Mesh; actual Store interleave getter nonblocking/coherent; exact result ownership PASS");
}

static void test_brightness_preview_bridge(void)
{
    committed_length=0;initialize_runtime();display_ui_publish(&runtime);
    ClockSample now=clock_sample(runtime.boot_domain);
    runtime.brightness_applied=100;applied_brightness=100;
    unsigned before=writes,board_before=brightness_calls;
    for(unsigned i=1;i<=70;++i)assert(brightness_preview(&runtime,(uint8_t)i));
    assert(writes==before && brightness_calls==board_before && !runtime.brightness_preview);
    display_ui_poll(&runtime);assert(runtime.brightness_preview==70);
    display_policy_step(&runtime,&now);
    assert(applied_brightness==70 && brightness_calls==board_before+1 && writes==before);
    assert(runtime.store.record.display.brightness==100);
    assert(brightness_preview(&runtime,0));display_ui_poll(&runtime);display_policy_step(&runtime,&now);
    assert(applied_brightness==100 && writes==before);
    assert(!brightness_preview(&runtime,101));
    assert(brightness_preview(&runtime,45));display_ui_poll(&runtime);display_policy_step(&runtime,&now);
    UiRequest request={.kind=UI_REQUEST_SET_BRIGHTNESS,.value.display_value=45};
    assert(submit_ui_dispatch(&runtime,&request)==UI_SUBMIT_QUEUED);
    assert(!brightness_preview(&runtime,50)); // pending commit must not accept a newer preview
    display_ui_poll(&runtime);display_policy_step(&runtime,&now);
    assert(writes==before+1 && applied_brightness==45 && !runtime.brightness_preview);
    UiRequest done;UiSubmitResult result;
    assert(display_mb_result(&display_mailbox,&done,&result) && result==UI_SUBMIT_COMMITTED &&
           done.kind==UI_REQUEST_SET_BRIGHTNESS && done.value.display_value==45);
    initialize_runtime();assert(runtime.store.record.display.brightness==45); // durable reopen
    display_ui_publish(&runtime);runtime.brightness_applied=45;before=writes;
    assert(brightness_preview(&runtime,60));display_ui_poll(&runtime);display_policy_step(&runtime,&now);
    assert(applied_brightness==60 && writes==before);
    request.value.display_value=60;assert(submit_ui_dispatch(&runtime,&request)==UI_SUBMIT_QUEUED);
    fail_commit=true;display_ui_poll(&runtime);fail_commit=false;display_policy_step(&runtime,&now);
    assert(display_mb_result(&display_mailbox,&done,&result) && result==UI_SUBMIT_UNAVAILABLE);
    assert(!runtime.brightness_preview && applied_brightness==45 && runtime.store.record.display.brightness==45);
    // COMMIT_UNKNOWN does not become success through a preview or a matching value.
    assert(brightness_preview(&runtime,80));display_ui_poll(&runtime);display_policy_step(&runtime,&now);
    assert(!runtime.brightness_preview && applied_brightness==45);
    request.value.display_value=45;assert(submit_ui_dispatch(&runtime,&request)==UI_SUBMIT_QUEUED);
    display_ui_poll(&runtime);assert(display_mb_result(&display_mailbox,&done,&result) && result==UI_SUBMIT_UNAVAILABLE);
    initialize_runtime();display_ui_publish(&runtime);before=writes;runtime.brightness_applied=45;
    fail_brightness=true;request.value.display_value=80;
    assert(submit_ui_dispatch(&runtime,&request)==UI_SUBMIT_QUEUED);display_ui_poll(&runtime);
    assert(display_mb_result(&display_mailbox,&done,&result) && result==UI_SUBMIT_UNAVAILABLE && writes==before);
    fail_brightness=false;

    /* A real minimum is distinguishable from a cancel (zero) and survives reopen. */
    assert(brightness_preview(&runtime,1));
    display_ui_poll(&runtime);display_policy_step(&runtime,&now);
    assert(applied_brightness==1 && writes==before && runtime.store.record.display.brightness==45);
    request.value.display_value=1;
    assert(submit_ui_dispatch(&runtime,&request)==UI_SUBMIT_QUEUED);
    display_ui_poll(&runtime);display_policy_step(&runtime,&now);
    assert(display_mb_result(&display_mailbox,&done,&result) && result==UI_SUBMIT_COMMITTED &&
           done.kind==UI_REQUEST_SET_BRIGHTNESS && done.value.display_value==1);
    KatmedDisplaySettings snapshot;
    display_settings(&runtime,&snapshot);
    assert(writes==before+1 && snapshot.brightness==1 && applied_brightness==1 &&
           !runtime.brightness_preview);
    initialize_runtime();display_ui_publish(&runtime);
    assert(runtime.store.record.display.brightness==1);
    const unsigned after_reopen=writes; // opening the Store persists its boot identity
    assert(submit_ui_dispatch(&runtime,&request)==UI_SUBMIT_QUEUED);
    display_ui_poll(&runtime);
    assert(display_mb_result(&display_mailbox,&done,&result) && result==UI_SUBMIT_COMMITTED &&
           writes==after_reopen);
    assert(!runtime.display_policy.wake_until_ms && !fake_mesh_notifications);
    puts("brightness preview: coalescing, zero preview writes, release and minimum commits, reopen, duplicate, Store/Board rollback PASS");
}

static void test_local_display_settings(void) {
    initialize_runtime();
    UiRequest dismiss={.kind=UI_REQUEST_DISMISS_BOOT};
    assert(submit_ui(&runtime,&dismiss)==UI_SUBMIT_DISMISSED);
    const unsigned no_navigation_writes=writes;
    KatmedConfigSnapshot current={0};config_snapshot(&runtime,&current);
    assert(writes==no_navigation_writes && current.display.brightness==100 && !current.display.night_enabled);
    const bool last_dose=runtime.state.has_last_confirmation;
    const uint32_t medication=runtime.state.settings.medication_seconds;
    UiRequest bright={.kind=UI_REQUEST_SET_BRIGHTNESS};bright.value.display_value=25;
    assert(submit_ui(&runtime,&bright)==UI_SUBMIT_COMMITTED);
    UiRequest enable={.kind=UI_REQUEST_SET_NIGHT_ENABLED};enable.value.display_value=1;
    assert(submit_ui(&runtime,&enable)==UI_SUBMIT_COMMITTED);
    UiRequest start={.kind=UI_REQUEST_SET_NIGHT_START};start.value.display_value=420;
    unsigned before=writes;
    assert(submit_ui(&runtime,&start)==UI_SUBMIT_REJECTED && writes==before); // equal end rejected
    config_snapshot(&runtime,&current);
    KatmedConfigRequest request={.operation=KATMED_CONFIG_SAVE,.field=KATMED_CONFIG_NIGHT_START};
    snprintf(request.revision,sizeof(request.revision),"%s",current.revision);
    snprintf(request.value,sizeof(request.value),"21:30");
    KatmedConfigResponse response={0};config_execute(&runtime,&request,&response);
    assert(response.status==KATMED_CONFIG_OK && runtime.store.record.display.night_start==1290);
    config_execute(&runtime,&request,&response);assert(response.status==KATMED_CONFIG_STALE);
    assert(runtime.state.has_last_confirmation==last_dose && runtime.state.settings.medication_seconds==medication);
    assert(!runtime.display_policy.wake_until_ms && !runtime.reboot_required);
    before=writes;UiRequest copy={.kind=UI_REQUEST_COPY_NIGHT};
    assert(submit_ui(&runtime,&copy)==UI_SUBMIT_UNAVAILABLE && writes==before);
    puts("night Main/UI/Web: local offline save, CAS, no medication/wake mutation and unavailable Mesh gate PASS");
}

typedef struct {uint8_t wanted,out;bool get;KatmedConfigStatus status;atomic_bool done;} LanguageClient;
static void *language_client(void *ctx){
    LanguageClient *c=ctx;
#ifdef KATMED_TEST_LEGACY_LANGUAGE_API
    bool ok=c->get ? web_language_get(&runtime,&c->out) : web_language_set(&runtime,c->wanted);
    c->status=ok?KATMED_CONFIG_OK:KATMED_CONFIG_UNAVAILABLE;
#else
    c->status=c->get ? web_language_get(&runtime,&c->out) : web_language_set(&runtime,c->wanted,&c->out);
#endif
    atomic_store(&c->done,true);return NULL;
}
static void owner_call(LanguageClient *client){
    pthread_t thread;assert(pthread_create(&thread,NULL,language_client,client)==0);
    while(!atomic_load(&client->done)){
        katmed_config_poll(config_execute,&runtime);
        const struct timespec pause={0,1000000};nanosleep(&pause,NULL);
    }
    pthread_join(thread,NULL);
}
typedef struct {KatmedConfigRequest request;KatmedConfigResponse response;KatmedConfigStatus status;atomic_bool done;} TimedLanguageClient;
static bool timed_language_started;
static unsigned timed_gate_rejections;
static void *timed_language_client(void *ctx){
    TimedLanguageClient *c=ctx;c->status=katmed_config_exchange(&c->request,&c->response,100);
    atomic_store(&c->done,true);return NULL;
}
static void slow_language_execute(void *ctx,const KatmedConfigRequest *request,KatmedConfigResponse *response){
    timed_language_started=true;
    KatmedConfigRequest blocked={.operation=KATMED_CONFIG_LANGUAGE_SAVE,.language=2};KatmedConfigResponse ignored={0};
    assert(katmed_config_exchange(&blocked,&ignored,10)==KATMED_CONFIG_UNAVAILABLE);++timed_gate_rejections;
    config_execute(ctx,request,response);
    const struct timespec pause={0,200000000};nanosleep(&pause,NULL);
}
static void test_language_timeout_contract(void){
    initialize_runtime();const unsigned before=writes;uint8_t old=runtime.store.record.language,wanted=old==0?1:0;
    KatmedConfigRequest queued={.operation=KATMED_CONFIG_LANGUAGE_SAVE,.language=wanted};KatmedConfigResponse response={0};
    assert(katmed_config_exchange(&queued,&response,20)==KATMED_CONFIG_UNAVAILABLE);
    katmed_config_poll(config_execute,&runtime);assert(writes==before && runtime.store.record.language==old);
    TimedLanguageClient running={.request={.operation=KATMED_CONFIG_LANGUAGE_SAVE,.language=wanted}};
    pthread_t thread;assert(pthread_create(&thread,NULL,timed_language_client,&running)==0);
    while(!atomic_load(&running.done) && !timed_language_started){katmed_config_poll(slow_language_execute,&runtime);const struct timespec pause={0,1000000};nanosleep(&pause,NULL);}
    pthread_join(thread,NULL);
    assert(timed_language_started && timed_gate_rejections==1 && running.status==KATMED_CONFIG_COMMIT_UNKNOWN);
    assert(runtime.store.record.language==wanted && writes==before+1);
    LanguageClient get={.get=true,.out=255};owner_call(&get);assert(get.status==KATMED_CONFIG_OK && get.out==wanted);
    puts("Real language bridge: gate wait unavailable; queued cancellation no sideeffect; processing timeout unknown after actual commit; subsequent owner GET PASS");
}

static void test_language_http_owner(void){
    committed_length=0;initialize_runtime();display_ui_publish(&runtime);
    assert(katmed_config_bridge_start());language_owner_thread=pthread_self();
    const uint8_t original=runtime.store.record.language,wanted=original==0?1:0;
    language_owner_probe=true;
    LanguageClient save={.wanted=wanted,.out=255};owner_call(&save);
    assert(save.status==KATMED_CONFIG_OK);
#ifndef KATMED_TEST_LEGACY_LANGUAGE_API
    assert(save.out==wanted);
#endif
    assert(!language_owner_probe);display_ui_poll(&runtime);
    UiRequest done;UiSubmitResult result;assert(display_mb_result(&display_mailbox,&done,&result) && result==UI_SUBMIT_COMMITTED);
    Store reopened;StoreRecovery recovery;uint8_t catalog[KATMED_CATALOG_BYTES]={3};
    assert(store_open(&reopened,(StoreBackend){NULL,test_read,test_write},UINT64_C(0xAC276E46BC2C),catalog,75,&recovery)==STORE_OK);
    assert(reopened.record.language==wanted && reopened.record.display.brightness==37);
    LanguageClient get={.get=true,.out=255};owner_call(&get);assert(get.status==KATMED_CONFIG_OK && get.out==wanted);
#ifndef KATMED_TEST_LEGACY_LANGUAGE_API
    uint8_t unchanged=254;
    assert(web_language_get(NULL,&unchanged)==KATMED_CONFIG_UNAVAILABLE && unchanged==254);
    assert(web_language_set(NULL,1,&unchanged)==KATMED_CONFIG_UNAVAILABLE && unchanged==254);
    assert(web_language_get(&runtime,NULL)==KATMED_CONFIG_UNAVAILABLE);
    for(uint8_t locale=0;locale<KATMED_LANGUAGE_COUNT;++locale){
        LanguageClient each={.wanted=locale,.out=255};owner_call(&each);
        assert(each.status==KATMED_CONFIG_OK && each.out==locale && katmed_i18n_selected()==locale);
    }
    LanguageClient restore={.wanted=wanted,.out=255};owner_call(&restore);assert(restore.status==KATMED_CONFIG_OK);
#endif
    unsigned before=writes;LanguageClient noop={.wanted=wanted,.out=255};owner_call(&noop);assert(noop.status==KATMED_CONFIG_OK && writes==before);
    LanguageClient invalid={.wanted=255,.out=254};owner_call(&invalid);assert(invalid.status==KATMED_CONFIG_INVALID && invalid.out==254 && writes==before);
    fail_commit=true;LanguageClient failed={.wanted=original,.out=254};owner_call(&failed);fail_commit=false;
    assert(failed.status==KATMED_CONFIG_COMMIT_UNKNOWN && failed.out==254 && runtime.store.record.language==wanted && katmed_i18n_selected()==wanted);
    LanguageClient unavailable={.get=true,.out=254};owner_call(&unavailable);assert(unavailable.status==KATMED_CONFIG_UNAVAILABLE && unavailable.out==254);
    test_language_timeout_contract();
    puts("Real HTTP service -> real bridge -> Main -> real Store/Core: owner-thread backend, queued physical display, reopen retains both, GET/invalid/noop/uncertain commit PASS");
}

static int test_language_physical_clock(void){
    committed_length=0;initialize_runtime();display_ui_publish(&runtime);assert(katmed_config_bridge_start());
    const uint8_t wanted=runtime.store.record.language==0?1:0;probe_physical_clock=true;
    LanguageClient save={.wanted=wanted,.out=255};owner_call(&save);assert(save.status==KATMED_CONFIG_OK);
    display_ui_poll(&runtime);
    Store reopened;StoreRecovery recovery;uint8_t catalog[KATMED_CATALOG_BYTES]={3};
    assert(store_open(&reopened,(StoreBackend){NULL,test_read,test_write},UINT64_C(0xAC276E46BC2C),catalog,75,&recovery)==STORE_OK);
    bool retained=reopened.record.language==wanted && reopened.record.local.clock_style==ANALOG;
    printf("Actual owner language + physical clock boundary: both_retained=%d\n",retained);
    return retained?0:3;
}

static void test_language_app_owner(void) {
    committed_length=0;initialize_runtime();display_ui_publish(&runtime);
    const uint8_t old=runtime.store.record.language,wanted=old==0?1:0;
    const unsigned before=writes;
    UiRequest language={.kind=UI_REQUEST_SET_LANGUAGE,.value.language=wanted};
    assert(submit_ui_dispatch(&runtime,&language)==UI_SUBMIT_QUEUED);
    assert(writes==before && runtime.store.record.language==old);
    assert(submit_ui_dispatch(&runtime,&language)==UI_SUBMIT_UNAVAILABLE);
    display_ui_poll(&runtime);
    UiRequest done;UiSubmitResult result;
    assert(display_mb_result(&display_mailbox,&done,&result));
    assert(done.kind==UI_REQUEST_SET_LANGUAGE && result==UI_SUBMIT_COMMITTED);
    assert(runtime.store.record.language==wanted && katmed_i18n_selected()==wanted);
    UiRequest display={.kind=UI_REQUEST_SET_BRIGHTNESS,.value.display_value=37};
    assert(submit_ui_dispatch(&runtime,&display)==UI_SUBMIT_QUEUED);display_ui_poll(&runtime);
    assert(display_mb_result(&display_mailbox,&done,&result) && result==UI_SUBMIT_COMMITTED);
    Store reopened;StoreRecovery recovery;uint8_t catalog[KATMED_CATALOG_BYTES]={3};
    assert(store_open(&reopened,(StoreBackend){NULL,test_read,test_write},UINT64_C(0xAC276E46BC2C),catalog,75,&recovery)==STORE_OK);
    assert(reopened.record.language==wanted && reopened.record.display.brightness==37);
    unsigned duplicate=writes;
    assert(submit_ui_dispatch(&runtime,&language)==UI_SUBMIT_QUEUED);display_ui_poll(&runtime);
    assert(display_mb_result(&display_mailbox,&done,&result) && result==UI_SUBMIT_COMMITTED && writes==duplicate);
    language.value.language=255;assert(submit_ui_dispatch(&runtime,&language)==UI_SUBMIT_QUEUED);display_ui_poll(&runtime);
    assert(display_mb_result(&display_mailbox,&done,&result) && result==UI_SUBMIT_REJECTED && writes==duplicate);
    language.value.language=old;fail_commit=true;
    assert(submit_ui_dispatch(&runtime,&language)==UI_SUBMIT_QUEUED);display_ui_poll(&runtime);fail_commit=false;
    assert(display_mb_result(&display_mailbox,&done,&result) && result==UI_SUBMIT_UNAVAILABLE);
    assert(runtime.store.record.language==wanted && katmed_i18n_selected()==wanted);
    puts("Real Main language dispatch: queued/notcommitted, busy failure, owner Store transaction, persisted language+display, duplicate/invalid/commitfailure PASS");
}

static UiSubmitResult take_owner_result(UiRequest *done)
{
    UiSubmitResult result;assert(display_mb_result(&display_mailbox,done,&result));return result;
}
static UiSubmitResult execute_physical(UiRequest request)
{
    const unsigned before=writes;
    assert(submit_ui_dispatch(&runtime,&request)==UI_SUBMIT_QUEUED && writes==before);
    assert(submit_ui_dispatch(&runtime,&request)==UI_SUBMIT_UNAVAILABLE);
    request.value.seconds=0; /* caller stack can change after the POD copy */
    display_ui_poll(&runtime);UiRequest done;return take_owner_result(&done);
}
static void test_one_physical_category(unsigned category)
{
    committed_length=0;initialize_offline_runtime();display_ui_publish(&runtime);assert(katmed_config_bridge_start());
    UiRequest intents[]={
        {.kind=UI_REQUEST_SET_ROTATION_MODE,.value.rotation=ROTATION_RANDOM},
        {.kind=UI_REQUEST_SET_IMAGE_SECONDS,.value.seconds=43200},
        {.kind=UI_REQUEST_SET_MEDICATION_SECONDS,.value.seconds=86400},
        {.kind=UI_REQUEST_SET_NEXT_LOCAL_TIME}
    };
    assert(category<4);interleaved_intent=intents[category];
    if(category==3){ClockSample now=clock_sample(runtime.boot_domain);ManualTimePreview preview;
        assert(app_preview_local_time(&now,14,30,&preview)==APP_OK);
        interleaved_intent.value.local_time.hour=14;interleaved_intent.value.local_time.minute=30;interleaved_intent.value.local_time.preview=preview;}
    uint8_t wanted=runtime.store.record.language==0?1:0;probe_physical_intent=true;
    LanguageClient save={.wanted=wanted,.out=255};owner_call(&save);assert(save.status==KATMED_CONFIG_OK && !probe_physical_intent);
    display_ui_poll(&runtime);UiRequest done;assert(take_owner_result(&done)==UI_SUBMIT_COMMITTED && done.kind==interleaved_intent.kind);
    Store reopened;StoreRecovery recovery;uint8_t catalog[KATMED_CATALOG_BYTES]={1,2,3};
    assert(store_open(&reopened,(StoreBackend){NULL,test_read,test_write},runtime.boot.device,catalog,75,&recovery)==STORE_OK && reopened.record.language==wanted);
    if(category==0)assert(reopened.record.shared.rotation==ROTATION_RANDOM);
    if(category==1)assert(reopened.record.shared.image_seconds==43200);
    if(category==2)assert(reopened.record.shared.medication_seconds==86400);
    if(category==3)assert(reopened.record.manual_intent.pending && reopened.record.manual_intent.regular_utc.ms==interleaved_intent.value.local_time.preview.regular_utc.ms);
    printf("Actual language/physical category %u backend interleave and reopen PASS\n",category);
}
static void test_all_physical_owners(void)
{
    /* This process has one real bridge; each backend interleave uses the real
     * producer and real owner transaction, not a second Store policy. */
    assert(katmed_config_bridge_start());
    UiRequest intents[]={
        {.kind=UI_REQUEST_SET_ROTATION_MODE,.value.rotation=ROTATION_RANDOM},
        {.kind=UI_REQUEST_SET_IMAGE_SECONDS,.value.seconds=43200},
        {.kind=UI_REQUEST_SET_MEDICATION_SECONDS,.value.seconds=86400},
        {.kind=UI_REQUEST_SET_NEXT_LOCAL_TIME}
    };
    for(size_t i=0;i<sizeof(intents)/sizeof(intents[0]);++i){
        committed_length=0;initialize_offline_runtime();display_ui_publish(&runtime);
        if(intents[i].kind==UI_REQUEST_SET_NEXT_LOCAL_TIME){
            ClockSample now=clock_sample(runtime.boot_domain);ManualTimePreview preview;
            assert(app_preview_local_time(&now,14,30,&preview)==APP_OK);
            intents[i].value.local_time.hour=14;intents[i].value.local_time.minute=30;intents[i].value.local_time.preview=preview;
        }
        const uint8_t wanted=runtime.store.record.language==0?1:0;
        interleaved_intent=intents[i];probe_physical_intent=true;
        LanguageClient save={.wanted=wanted,.out=255};owner_call(&save);assert(save.status==KATMED_CONFIG_OK && !probe_physical_intent);
        display_ui_poll(&runtime);UiRequest done;assert(take_owner_result(&done)==UI_SUBMIT_COMMITTED && done.kind==intents[i].kind);
        Store reopened;StoreRecovery recovery;uint8_t catalog[KATMED_CATALOG_BYTES]={1,2,3};
        assert(store_open(&reopened,(StoreBackend){NULL,test_read,test_write},runtime.boot.device,catalog,75,&recovery)==STORE_OK);
        assert(reopened.record.language==wanted);
        if(i==0)assert(reopened.record.shared.rotation==ROTATION_RANDOM);
        if(i==1)assert(reopened.record.shared.image_seconds==43200);
        if(i==2)assert(reopened.record.shared.medication_seconds==86400);
        if(i==3)assert(reopened.record.manual_intent.pending && reopened.record.manual_intent.regular_utc.ms==intents[i].value.local_time.preview.regular_utc.ms);
    }
    committed_length=0;initialize_runtime();display_ui_publish(&runtime);
    assert(execute_physical((UiRequest){.kind=UI_REQUEST_DISMISS_BOOT})==UI_SUBMIT_DISMISSED);
    const unsigned before=writes;
    assert(submit_ui(&runtime,&(UiRequest){.kind=UI_REQUEST_EMERGENCY})==UI_SUBMIT_OBSERVED && runtime.emergency_button_sequence==1 && writes==before);
    katmed_time_init(&runtime.time,runtime.boot_domain);
    assert(execute_physical((UiRequest){.kind=UI_REQUEST_SET_SYSTEM_TIME,.value.local_datetime="2026-10-23T14:25"})==UI_SUBMIT_COMMITTED);
    assert(execute_physical((UiRequest){.kind=UI_REQUEST_OPEN_SETUP})==UI_SUBMIT_COMMITTED && runtime.store.record.setup_requested);
    runtime.reboot_required=false;runtime.setup_ap=true;
    assert(execute_physical((UiRequest){.kind=UI_REQUEST_EXIT_SETUP})==UI_SUBMIT_COMMITTED && runtime.store.record.setup_dismissed);
    runtime.reboot_required=false;
    UiRequest invalid={.kind=UI_REQUEST_SET_ROTATION_MODE,.value.rotation=(RotationMode)255};
    assert(execute_physical(invalid)!=UI_SUBMIT_COMMITTED);
    committed_length=0;initialize_offline_runtime();display_ui_publish(&runtime);
    UiRequest guarded={.kind=UI_REQUEST_CONFIRM,.guard_model=true,.expected_round=runtime.state.round,.expected_revision=runtime.state.revision};
    assert(submit_ui_dispatch(&runtime,&guarded)==UI_SUBMIT_QUEUED);
    ++runtime.state.round.ordinal;
    unsigned count=writes;display_ui_poll(&runtime);UiRequest done;
    assert(take_owner_result(&done)==UI_SUBMIT_STALE && writes==count);
    /* Actual domain authority/PENDING_SHARED/event ID path is still executed
     * by submit_ui_with_id, just on its owner rather than on taskLVGL. */
    committed_length=0;initialize_runtime();runtime.mesh_started=true;fake_mesh_connected=true;fake_mesh_coordinator=false;fake_mesh_result=MESH_PENDING;
    UiRequest rotate={.kind=UI_REQUEST_SET_ROTATION_MODE,.value.rotation=ROTATION_RANDOM};
    assert(execute_physical(rotate)==UI_SUBMIT_PENDING_SHARED && runtime.shared_pending);
    EventId pending=runtime.shared_id;
    assert(execute_physical(rotate)==UI_SUBMIT_UNAVAILABLE && same_id(pending,runtime.shared_id));
    mesh_shared_result(&runtime,pending,MESH_SHARED_REJECTED);assert(!runtime.shared_pending && runtime.shared_feedback==-1);
    fake_mesh_result=MESH_UNAVAILABLE;
    assert(execute_physical(rotate)==UI_SUBMIT_UNAVAILABLE && !runtime.shared_pending);
    puts("All physical owner categories: actual producer/backend interleave, copied intent, busy/stale/domain/PENDING_SHARED/result ownership PASS");
}

typedef struct {unsigned action;bool ok,value;atomic_bool done;size_t count;char revision[KATMED_WEB_WIFI_REVISION_SIZE];KatmedWebWifiStatusDiagnostic diagnostic;KatmedWebWifiProfileUpdate update;KatmedWebWifiProfileView views[KATMED_CONFIG_WIFI_MAX];} WifiClient;
static void *wifi_client(void *context)
{
    WifiClient *c=context;
    switch(c->action){
    case 0:c->ok=web_wifi_save_profiles(&runtime,&c->update,1,c->revision)==KATMED_WEB_WIFI_SAVE_OK;break;
    case 1:c->ok=web_wifi_list_profiles(&runtime,c->views,KATMED_CONFIG_WIFI_MAX,&c->count,c->revision);break;
    case 2:c->ok=web_wifi_delete_profile(&runtime,c->update.id);break;
    case 3:c->ok=web_wifi_configured(&runtime,&c->value,&c->diagnostic);break;
    case 5:c->ok=web_wifi_recovery_available(&runtime,&c->value,&c->diagnostic);break;
    case 6:c->ok=web_wifi_profile_limit(&runtime,&c->count,&c->diagnostic);break;
    case 4:c->ok=web_wifi_schedule_reconnect(&runtime);break;
    }
    atomic_store(&c->done,true);return NULL;
}
static void wifi_owner_call(WifiClient *c)
{
    if(c->action==0)wifi_revision(&runtime,c->revision);
    pthread_t thread;assert(pthread_create(&thread,NULL,wifi_client,c)==0);
    while(!atomic_load(&c->done)){katmed_config_poll(config_execute,&runtime);const struct timespec pause={0,1000000};nanosleep(&pause,NULL);}
    pthread_join(thread,NULL);
}
static void test_wifi_owner(void)
{
    committed_length=0;initialize_runtime();display_ui_publish(&runtime);assert(katmed_config_bridge_start());language_owner_thread=pthread_self();
    WifiClient status={.action=3};wifi_owner_call(&status);assert(status.ok && !status.value);
    assert(status.diagnostic.available && status.diagnostic.bridge==KATMED_CONFIG_OK &&
           status.diagnostic.bridge_diag==KATMED_CONFIG_BRIDGE_DIAG_RESPONSE &&
           (status.diagnostic.trace.valid & (KATMED_CONFIG_TRACE_POLL_ENTER |
             KATMED_CONFIG_TRACE_POLL_COMPLETE | KATMED_CONFIG_TRACE_WAIT_RETURN |
             KATMED_CONFIG_TRACE_DECISION)) == (KATMED_CONFIG_TRACE_POLL_ENTER |
             KATMED_CONFIG_TRACE_POLL_COMPLETE | KATMED_CONFIG_TRACE_WAIT_RETURN |
             KATMED_CONFIG_TRACE_DECISION) &&
           status.diagnostic.trace.wait_signalled &&
           status.diagnostic.trace.slot_at_decision==KATMED_CONFIG_TRACE_SLOT_DONE &&
           !(status.diagnostic.trace.valid & KATMED_CONFIG_TRACE_PHASE_ENQUEUE));
    status=(WifiClient){.action=5};wifi_owner_call(&status);assert(status.ok && status.value);
    status=(WifiClient){.action=6};wifi_owner_call(&status);assert(status.ok && status.count==KATMED_STORE_WIFI_PROFILE_MAX);
    LanguageClient language={.wanted=1,.out=255};owner_call(&language);assert(language.status==KATMED_CONFIG_OK);
    WifiClient save={.update={.priority=1,.credential_action=KATMED_WEB_WIFI_CREDENTIAL_REPLACE,.ssid="synthetic-network",.password="synthetic-only"}};
    language_owner_probe=true;wifi_owner_call(&save);assert(save.ok && !language_owner_probe);
    display_ui_poll(&runtime);UiRequest done;assert(take_owner_result(&done)==UI_SUBMIT_COMMITTED);
    assert(runtime.store.record.language==1 && runtime.store.record.display.brightness==37 && runtime.store.record.wifi_profile_count==1);
    WifiClient list={.action=1};wifi_owner_call(&list);assert(list.ok && list.count==1 && list.views[0].secured && !strcmp(list.views[0].ssid,"synthetic-network"));
    save=(WifiClient){.update={.id=list.views[0].id,.priority=1,.credential_action=KATMED_WEB_WIFI_CREDENTIAL_KEEP,.ssid="synthetic-renamed"}};
    wifi_owner_call(&save);assert(save.ok && runtime.store.record.wifi_profiles[0].password_length==14);
    WifiClient invalid={.update={.id=list.views[0].id,.priority=0,.credential_action=KATMED_WEB_WIFI_CREDENTIAL_KEEP,.ssid="synthetic-renamed"}};
    unsigned before=writes;wifi_owner_call(&invalid);assert(!invalid.ok && writes==before);
    invalid=(WifiClient){.update={.priority=1,.credential_action=KATMED_WEB_WIFI_CREDENTIAL_REPLACE}};memset(invalid.update.ssid,'x',sizeof(invalid.update.ssid));
    wifi_owner_call(&invalid);assert(!invalid.ok && writes==before);
    invalid=(WifiClient){.update={.id=list.views[0].id,.priority=1,.credential_action=(KatmedWebWifiCredentialAction)256,.ssid="synthetic-renamed"}};
    wifi_owner_call(&invalid);assert(!invalid.ok && writes==before);
    runtime.mesh_started=true;WifiClient reconnect={.action=4};unsigned calls=fake_reconnect_calls;wifi_owner_call(&reconnect);assert(reconnect.ok && fake_reconnect_calls==calls+1);
    WifiClient remove={.action=2,.update.id=list.views[0].id};wifi_owner_call(&remove);assert(remove.ok && runtime.store.record.wifi_profile_count==0 && runtime.store.record.language==1);
    KatmedConfigRequest queued={.operation=KATMED_CONFIG_WIFI_SAVE,.wifi.count=0};KatmedConfigResponse response={0};
    before=writes;assert(katmed_config_exchange(&queued,&response,20)==KATMED_CONFIG_UNAVAILABLE);katmed_config_poll(config_execute,&runtime);assert(writes==before);
    save=(WifiClient){.update={.priority=1,.credential_action=KATMED_WEB_WIFI_CREDENTIAL_OPEN,.ssid="synthetic-open"}};
    fail_commit=true;wifi_owner_call(&save);fail_commit=false;assert(!save.ok && runtime.store.uncertain);
    KatmedConfigResponse unknown={0};config_execute(&runtime,&queued,&unknown);assert(unknown.status==KATMED_CONFIG_COMMIT_UNKNOWN);
    status=(WifiClient){.action=5};wifi_owner_call(&status);assert(status.ok && !status.value);
    status=(WifiClient){.action=3};wifi_owner_call(&status);assert(!status.ok);
    puts("Real HTTP WiFi callbacks -> copied bridge -> owner -> real Store: list/KEEP/save/delete/reconnect/invalid/cancel/commitfailure/physical interleave PASS");
}

static KatmedConfigResponse wifi_owner_request(const KatmedConfigRequest *request)
{
    KatmedConfigResponse response={0};
    config_execute(&runtime,request,&response);
    return response;
}

static void test_wifi_list_revision(void)
{
    committed_length=0;
    initialize_runtime();
    const KatmedConfigRequest list={.operation=KATMED_CONFIG_WIFI_LIST};
    KatmedConfigResponse initial=wifi_owner_request(&list);
    assert(initial.status==KATMED_CONFIG_OK && initial.wifi.count==0);
    KatmedConfigRequest save={.operation=KATMED_CONFIG_WIFI_SAVE,.wifi.count=1};
    save.wifi.profiles[0]=(KatmedConfigWifiUpdate){
        .priority=1,.credential_action=KATMED_WEB_WIFI_CREDENTIAL_OPEN,.ssid="synthetic-original"};
    strcpy(save.revision,initial.snapshot.revision);
    assert(wifi_owner_request(&save).status==KATMED_CONFIG_OK);
    KatmedConfigResponse before_add=wifi_owner_request(&list);
    assert(before_add.wifi.count==1 && before_add.wifi.profiles[0].id);
    KatmedConfigRequest stale=save;
    stale.wifi.profiles[0].id=before_add.wifi.profiles[0].id;
    stale.wifi.profiles[0].credential_action=KATMED_WEB_WIFI_CREDENTIAL_KEEP;
    strcpy(stale.revision,before_add.snapshot.revision);
    KatmedConfigRequest add=stale;
    add.wifi.count=2;
    add.wifi.profiles[1]=(KatmedConfigWifiUpdate){
        .priority=2,.credential_action=KATMED_WEB_WIFI_CREDENTIAL_OPEN,.ssid="synthetic-fallback"};
    assert(wifi_owner_request(&add).status==KATMED_CONFIG_OK);

    strcpy(stale.wifi.profiles[0].ssid,"synthetic-renamed");
    const unsigned committed_writes=writes;
    assert(wifi_owner_request(&stale).status==KATMED_CONFIG_STALE);
    assert(writes==committed_writes && runtime.store.record.wifi_profile_count==2);
    KatmedConfigResponse after_add=wifi_owner_request(&list);
    assert(after_add.snapshot.revision[0] &&
           strcmp(before_add.snapshot.revision,after_add.snapshot.revision));
    assert(wifi_owner_request(&stale).status==KATMED_CONFIG_STALE);
    assert(writes==committed_writes);
    strcpy(add.revision,after_add.snapshot.revision);
    add.wifi.profiles[0]=stale.wifi.profiles[0];
    add.wifi.profiles[1].id=after_add.wifi.profiles[1].id;
    add.wifi.profiles[1].credential_action=KATMED_WEB_WIFI_CREDENTIAL_KEEP;
    assert(wifi_owner_request(&add).status==KATMED_CONFIG_OK);
    assert(runtime.store.record.wifi_profile_count==2);
    assert(runtime.store.record.wifi_profiles[1].id==after_add.wifi.profiles[1].id);
    KatmedConfigResponse renamed=wifi_owner_request(&list);
    assert(store_set_language(&runtime.store,1)==STORE_OK);
    KatmedConfigResponse language_changed=wifi_owner_request(&list);
    assert(!strcmp(language_changed.snapshot.revision,renamed.snapshot.revision));
    strcpy(add.revision,renamed.snapshot.revision);
    add.wifi.profiles[0].credential_action=KATMED_WEB_WIFI_CREDENTIAL_REPLACE;
    strcpy(add.wifi.profiles[0].password,"synthetic-new-password");
    assert(wifi_owner_request(&add).status==KATMED_CONFIG_OK);
    KatmedConfigResponse credentials_changed=wifi_owner_request(&list);
    assert(strcmp(credentials_changed.snapshot.revision,renamed.snapshot.revision));
    assert(wifi_owner_request(&add).status==KATMED_CONFIG_STALE);
    puts("A stale WLAN list cannot overwrite a concurrently added fallback");
    puts("WLAN revisions track credentials and ignore unrelated settings");
}

static void test_owner_domain_completion(void)
{
    committed_length=0;start_offline_due_test();advance_to_real_due();
    UiRequest confirm={.kind=UI_REQUEST_CONFIRM,.guard_model=true,.expected_round=runtime.state.round,.expected_revision=runtime.state.revision};
    assert(execute_physical(confirm)==UI_SUBMIT_COMMITTED && !runtime.state.alarm_active && runtime.store.record.last_confirmation.valid && runtime.store.record.pending_count==0);
    ClockSample confirmation;
    assert(historical_confirmation(&runtime,&confirmation) &&
           confirmation.utc_ms==store_active_confirmation(&runtime.store)->occurred_at.utc_ms);
    assert(execute_physical(confirm)==UI_SUBMIT_STALE);
    committed_length=0;initialize_offline_runtime();
    StoreProvision mesh={.configured=true,.network_mode=STORE_NETWORK_MESH_ONLY};
    memset(mesh.group,1,sizeof(mesh.group));memset(mesh.secret,2,sizeof(mesh.secret));
    assert(store_save_setup(&runtime.store,&mesh)==STORE_OK);
    StoreProvision offline={.configured=true,.network_mode=STORE_NETWORK_OFFLINE};
    assert(store_save_setup(&runtime.store,&offline)==STORE_OK);schedule_manual_due_test();
    assert(store_save_setup(&runtime.store,&mesh)==STORE_OK);advance_to_real_due();
    runtime.mesh_started=true;fake_mesh_coordinator=false;fake_mesh_connected=true;
    assert(execute_physical((UiRequest){.kind=UI_REQUEST_CONFIRM})==UI_SUBMIT_PENDING && runtime.store.record.pending_count==1 && runtime.state.confirmation_pending_sync);
    committed_length=0;initialize_offline_runtime();
    UiRequest revision={.kind=UI_REQUEST_SET_ROTATION_MODE,.guard_model=true,.expected_round=runtime.state.round,.expected_revision=runtime.state.revision,.value.rotation=ROTATION_RANDOM};
    ++revision.expected_revision.number;unsigned before=writes;
    assert(execute_physical(revision)==UI_SUBMIT_STALE && writes==before);
    fail_commit=true;
    assert(execute_physical((UiRequest){.kind=UI_REQUEST_SET_IMAGE_SECONDS,.value.seconds=43200})==UI_SUBMIT_UNAVAILABLE);
    fail_commit=false;assert(runtime.store.uncertain);
    committed_length=0;initialize_runtime();runtime.mesh_started=true;fake_mesh_coordinator=false;fake_mesh_connected=true;fake_mesh_result=MESH_PENDING;
    UiRequest rotation={.kind=UI_REQUEST_SET_ROTATION_MODE,.value.rotation=ROTATION_RANDOM};
    assert(submit_ui_dispatch(&runtime,&rotation)==UI_SUBMIT_QUEUED);display_ui_poll(&runtime);
    assert(runtime.shared_pending);mesh_shared_result(&runtime,runtime.shared_id,MESH_SHARED_REJECTED);
    ClockSample now=clock_sample(runtime.boot_domain);fail_ui_lock=true;
    assert(!render_ui(&runtime.state,&runtime.local,&now,NULL,false,false, NULL) && runtime.shared_feedback==-1 && deferred_calls==0 && final_shared_calls==0);
    fail_ui_lock=false;publish_ui_owner(&runtime);
    assert(render_ui(&runtime.state,&runtime.local,&now,NULL,false,false, NULL) && runtime.shared_feedback==0 && deferred_calls==1 && final_shared_calls==1 && ui_completion_order==2);
    UiRequest done;UiSubmitResult result;assert(!display_mb_result(&display_mailbox,&done,&result));
    assert(submit_ui_dispatch(&runtime,&rotation)==UI_SUBMIT_QUEUED);display_ui_poll(&runtime);(void)take_owner_result(&done);
    puts("Real queued confirm/domain/uncertain Store result and render lock miss -> deferred pending before final Mesh result -> no stuck slot PASS");
}

static void test_owner_snapshot(void)
{
    committed_length=0;initialize_runtime();publish_ui_owner(&runtime);
    AppState state;LocalSettings local;ClockSample clock;
    KatmedWebWifiRenderSnapshot wifi={0};
    assert(!web_wifi_render_snapshot(&runtime,&wifi));
    publish_render_owner(&runtime);
    assert(web_wifi_render_snapshot(&runtime,&wifi) && wifi.recovery);
    finish_render_owner();
    assert(!web_wifi_render_snapshot(&runtime,&wifi));
    assert(read_ui_model(&runtime,&state,&local,&clock) && storage_ready(&runtime));
    const ClockStyle old=local.clock_style;
    LocalSettings wanted=runtime.local;wanted.clock_style=ANALOG;
    assert(store_set_local(&runtime.store,&runtime.local,&wanted)==STORE_OK);
    assert(read_ui_model(&runtime,&state,&local,&clock) && local.clock_style==old);
    publish_ui_owner(&runtime);assert(read_ui_model(&runtime,&state,&local,&clock) && local.clock_style==ANALOG);
    runtime.mesh_started=true;
    fake_mesh_connected=true;fake_mesh_peer_recent=false;
    publish_ui_owner(&runtime);assert(!group_connected(&runtime));
    fake_mesh_peer_recent=true;
    publish_ui_owner(&runtime);assert(group_connected(&runtime));
    fake_mesh_connected=false;fake_mesh_peer_recent=false;

    const unsigned reads_before_idle=mesh_peer_status_reads;
    display_ui_poll(&runtime);
    publish_render_owner(&runtime);
    finish_render_owner();
    assert(mesh_peer_status_reads-reads_before_idle==1);
    assert(!group_connected(&runtime));

    const UiRequest request={.kind=UI_REQUEST_SET_CLOCK_STYLE,.value.clock_style=old};
    UiRequest done;
    UiSubmitResult result;
    assert(submit_ui_dispatch(&runtime,&request)==UI_SUBMIT_QUEUED);
    display_ui_poll(&runtime);
    assert(display_mb_result(&display_mailbox,&done,&result));
    assert(done.kind==request.kind && result==UI_SUBMIT_COMMITTED);
    assert(read_ui_model(&runtime,&state,&local,&clock) && local.clock_style==old);

    runtime.store.uncertain=true;
    assert(storage_ready(&runtime));publish_ui_owner(&runtime);assert(!storage_ready(&runtime));
    publish_render_owner(&runtime);
    assert(!web_wifi_render_snapshot(&runtime,&wifi));
    finish_render_owner();
#ifndef KATMED_TEST_PRE_COHERENCE
    printf("Published owner POD snapshots PASS; sizeof UI snapshot=%zu request=%zu response=%zu intent=%zu\n",sizeof(ui_owner_snapshot),sizeof(KatmedConfigRequest),sizeof(KatmedConfigResponse),sizeof(UiRequest));
#endif
}

#ifdef KATMED_TEST_EMERGENCY_UI
extern void host_emergency_attach(const UiServices *services);
extern void host_emergency_press(void);
extern void host_emergency_duplicate_release(void);
extern void host_emergency_invalid_press(void);
extern const char *host_emergency_feedback(void);
extern unsigned host_emergency_feedback_calls(void);
extern unsigned host_emergency_observed_feedback(void);
extern unsigned host_emergency_failed_feedback(void);
extern unsigned host_emergency_ordinary_feedback(void);
static void render_emergency_results(void)
{
    publish_ui_owner(&runtime);ClockSample now=clock_sample(runtime.boot_domain);
    assert(render_ui(&runtime.state,&runtime.local,&now,NULL,false,false, NULL));
}
static void test_emergency_owner(void)
{
    const UiServices services={.context=&runtime,.submit=submit_ui_dispatch,.read_model=read_ui_model};
    for(unsigned phase=0;phase<4;++phase){
        committed_length=0;initialize_runtime();display_ui_publish(&runtime);
        host_emergency_attach(&services);
        assert(display_mailbox.state==0 && display_mailbox.emergency_pending==0 && display_mailbox.emergency_observed==0 && display_mailbox.emergency_failed==0);
        const StoreRecord before=runtime.store.record;const AppState state=runtime.state;const unsigned before_writes=writes;
        const UiRequest ordinary={.kind=UI_REQUEST_SET_CLOCK_STYLE,.value.clock_style=ANALOG};
        if(phase){assert(services.submit(services.context,&ordinary)==UI_SUBMIT_QUEUED);}
        if(phase==2){
            emergency_processing_probe=true;display_ui_poll(&runtime);assert(!emergency_processing_probe);
        }else{
            if(phase==3)display_ui_poll(&runtime); /* completed but UI has not drained it */
            assert(display_mailbox.state==(phase==0 ? 0u : phase==1 ? 1u : 3u));
            for(unsigned i=0;i<3;++i)host_emergency_press();
            assert(runtime.emergency_button_sequence==0 && display_mailbox.emergency_pending==3);
            assert(!strcmp(host_emergency_feedback(),"Änderung vorgemerkt"));
            host_emergency_duplicate_release();host_emergency_invalid_press();
            assert(display_mailbox.emergency_pending==3); /* actual touch guard, no double release */
            if(!phase)assert(services.submit(services.context,&ordinary)==UI_SUBMIT_QUEUED);
            else assert(services.submit(services.context,&ordinary)==UI_SUBMIT_UNAVAILABLE);
            display_ui_poll(&runtime);
        }
        assert(runtime.emergency_button_sequence==3 && display_mailbox.state==3 && display_mailbox.emergency_observed==3 && !display_mailbox.emergency_failed);
        StoreRecord expected=before;expected.local.clock_style=ANALOG;
        assert(writes==before_writes+1 && !memcmp(&expected,&runtime.store.record,sizeof(expected)) && !memcmp(&state,&runtime.state,sizeof(state)));
        KatmedConfigRequest get={.operation=KATMED_CONFIG_HA_GET};KatmedConfigResponse response={0};config_execute(&runtime,&get,&response);
        assert(response.status==KATMED_CONFIG_OK && response.ha.emergency_button_sequence==3);
        unsigned feedbacks=host_emergency_feedback_calls();
        if(phase==3){
            fail_ui_lock=true;ClockSample now=clock_sample(runtime.boot_domain);
            assert(!render_ui(&runtime.state,&runtime.local,&now,NULL,false,false, NULL));
            assert(display_mailbox.state==3 && display_mailbox.emergency_observed==3 && host_emergency_feedback_calls()==feedbacks);
            fail_ui_lock=false;
        }
        render_emergency_results();
        assert(display_mailbox.state==0 && display_mailbox.emergency_observed==0 && display_mailbox.emergency_failed==0);
        assert(host_emergency_observed_feedback()==1 && host_emergency_ordinary_feedback()==1 && host_emergency_failed_feedback()==0);
        assert(host_emergency_feedback_calls()==feedbacks+2 && !strcmp(host_emergency_feedback(),"Gespeichert"));
        /* Ordinary result remains the final feedback; the emergency completion
         * cannot steal its slot or falsely report an ordinary commit. */
        display_ui_poll(&runtime);render_emergency_results();
        assert(runtime.emergency_button_sequence==3 && writes==before_writes+1 && host_emergency_feedback_calls()==feedbacks+2);
        printf("Actual touch/registered dispatch phase %u: 3 presses/HA sequence3; ordinary retained; typed UI completions consumed once\n",phase);
    }
    committed_length=0;initialize_runtime();display_ui_publish(&runtime);host_emergency_attach(&services);
    const StoreRecord original=runtime.store.record;unsigned before=writes;
    host_emergency_press();emergency_ui_poll(&runtime);assert(runtime.emergency_button_sequence==1);
    runtime.reboot_required=true;host_emergency_press();emergency_ui_poll(&runtime);
    assert(display_mailbox.emergency_observed==1 && display_mailbox.emergency_failed==1 && runtime.emergency_button_sequence==1 && writes==before);
    render_emergency_results();assert(host_emergency_observed_feedback()==1 && host_emergency_failed_feedback()==1 && !strcmp(host_emergency_feedback(),"Speichern derzeit nicht verfügbar"));
    runtime.reboot_required=false;runtime.store.uncertain=true;host_emergency_press();emergency_ui_poll(&runtime);
    assert(runtime.emergency_button_sequence==2 && writes==before);render_emergency_results();
    assert(!memcmp(&original,&runtime.store.record,sizeof(original)));
    /* Synthetic arithmetic boundaries, not billions of physical presses.
     * Preserve the original UINT32 sequence saturation without wrapping. A
     * separate completion counter must not silently overflow or lose presses. */
    runtime.emergency_button_sequence=UINT32_MAX-1;host_emergency_press();host_emergency_press();emergency_ui_poll(&runtime);
    assert(runtime.emergency_button_sequence==UINT32_MAX);render_emergency_results();
    DISPLAY_MB_LOCK(&display_mailbox);display_mailbox.emergency_pending=UINT64_MAX-1;DISPLAY_MB_UNLOCK(&display_mailbox);
    host_emergency_press();assert(display_mailbox.emergency_pending==UINT64_MAX && !strcmp(host_emergency_feedback(),"Änderung vorgemerkt"));
    host_emergency_press();assert(display_mailbox.emergency_pending==UINT64_MAX && !strcmp(host_emergency_feedback(),"Speichern derzeit nicht verfügbar"));
    emergency_ui_poll(&runtime);assert(runtime.emergency_button_sequence==UINT32_MAX && display_mailbox.emergency_observed==UINT64_MAX);
    host_emergency_press();assert(!display_mailbox.emergency_pending); /* capacity includes unconsumed completions */
    render_emergency_results();host_emergency_press();emergency_ui_poll(&runtime);render_emergency_results();
    assert(runtime.emergency_button_sequence==UINT32_MAX && !display_mailbox.emergency_pending && !display_mailbox.emergency_observed && !display_mailbox.emergency_failed && writes==before);
    puts("Emergency owner: exact HA sequence, original uint32 limit, explicit counter-capacity failure, queued vs RAM-observed, reboot failure and unknown-Store independence PASS");
}

#endif

static void setup_with_existing_manual_marker(KatmedConfigRequest *save)
{
    committed_length=0;fail_commit=false;fail_commit_on_write=0;
    commit_then_unknown_on_write=0;probe_setup_marker=false;
    fake_microseconds=1000000;fake_wall_sets=0;fail_wall_set_on=0;
    fake_wall=(struct timeval){.tv_sec=1600000000};manual_clock_marker=0;
    initialize_runtime();katmed_time_init(&runtime.time,runtime.boot_domain);
    StoreProvision offline={.configured=true,.network_mode=STORE_NETWORK_OFFLINE};
    assert(store_save_setup(&runtime.store,&offline)==STORE_OK);
    assert(store_request_setup(&runtime.store)==STORE_OK);
    assert(start_runtime_network(&runtime) && runtime.setup_ap);
    assert(accept_manual_clock(&runtime,"2026-10-23T12:00",NULL,true)==KATMED_CONFIG_OK &&
           manual_clock_marker==MANUAL_CLOCK_MARKER && runtime.utc_source==3);
    fake_microseconds+=1000000;
    KatmedConfigRequest get={.operation=KATMED_CONFIG_SETUP_GET};
    KatmedConfigResponse reply={0};config_execute(&runtime,&get,&reply);
    assert(reply.status==KATMED_CONFIG_OK && reply.setup.configured && reply.setup.setup_open);
    *save=(KatmedConfigRequest){.operation=KATMED_CONFIG_SETUP_SAVE};
    snprintf(save->revision,sizeof(save->revision),"%s",reply.snapshot.revision);
    save->setup.mode=STORE_NETWORK_OFFLINE;
    snprintf(save->setup.local_datetime,sizeof(save->setup.local_datetime),"2026-10-23T14:25");
}

static void assert_sw_boot_skips_untrusted_wall(void)
{
    initialize_runtime();katmed_time_init(&runtime.time,runtime.boot_domain);
    assert(runtime.store_ready && runtime.store.record.provision.configured &&
           runtime.store.record.provision.network_mode==STORE_NETWORK_OFFLINE &&
           ESP_RST_SW!=ESP_RST_POWERON);
    restore_manual_clock_after_boot(&runtime,ESP_RST_SW);
    assert(!runtime.time.utc_known && runtime.utc_source==0);
}

static void test_setup_marker_rollback_failures(void)
{
    for (unsigned failure=0; failure<5; ++failure) {
        KatmedConfigRequest save;
        setup_with_existing_manual_marker(&save);
        const AppState old_state=runtime.state;
        const KatmedTime old_time=runtime.time;
        const struct timeval old_wall=fake_wall;
        const unsigned old_writes=writes, old_wall_sets=fake_wall_sets;
        if (failure==1 || failure==2)
            runtime.time_sequence=runtime.time_sequence_end; /* Force ID reservation failure. */
        if (failure) fail_commit_on_write=writes+1;
        if (failure==0) fail_wall_set_on=fake_wall_sets+1;
        if (failure==2 || failure==4) fail_wall_set_on=fake_wall_sets+2;
        probe_setup_marker=true;
        KatmedConfigResponse reply={0};config_execute(&runtime,&save,&reply);
        probe_setup_marker=false;fail_commit_on_write=0;fail_wall_set_on=0;
        assert(reply.status==(failure==0 ? KATMED_CONFIG_TIME_UNAVAILABLE :
               KATMED_CONFIG_COMMIT_UNKNOWN) &&
               writes==old_writes+(failure ? 1u : 0u) &&
               fake_wall_sets==old_wall_sets+(failure ? 2u : 1u) &&
               !memcmp(&runtime.state,&old_state,sizeof(old_state)) &&
               !memcmp(&runtime.time,&old_time,sizeof(old_time)) &&
               runtime.utc_source==3 && runtime.setup_ap && !runtime.reboot_required &&
               manual_clock_marker==((failure==2 || failure==4) ? 0 : MANUAL_CLOCK_MARKER));
        if (failure==2 || failure==4) {
            assert(fake_wall.tv_sec!=old_wall.tv_sec);
            assert_sw_boot_skips_untrusted_wall();
        } else assert(fake_wall.tv_sec==old_wall.tv_sec);
    }
}

static void test_setup_save_clock_transaction(void)
{
    for (unsigned variant=0; variant<2; ++variant) {
        const uint8_t mode=variant ? STORE_NETWORK_MESH_ONLY : STORE_NETWORK_OFFLINE;
        committed_length=0;fail_commit=false;fail_commit_on_write=0;
        fake_microseconds=1000000;fake_wall_sets=0;fail_wall_set_on=0;
        fake_wall=(struct timeval){.tv_sec=1600000000};manual_clock_marker=0;
        initialize_runtime();katmed_time_init(&runtime.time,runtime.boot_domain);
        assert(start_runtime_network(&runtime) && runtime.setup_ap && fake_web_enabled);
        KatmedConfigRequest get={.operation=KATMED_CONFIG_SETUP_GET};
        KatmedConfigResponse reply={0};config_execute(&runtime,&get,&reply);
        assert(reply.status==KATMED_CONFIG_OK && reply.setup.setup_open &&
               !reply.setup.configured && reply.setup.clock_required);
        KatmedConfigRequest save={.operation=KATMED_CONFIG_SETUP_SAVE};
        snprintf(save.revision,sizeof(save.revision),"%s",reply.snapshot.revision);
        save.setup.mode=mode;
        snprintf(save.setup.local_datetime,sizeof(save.setup.local_datetime),"2026-10-23T14:25");
        if (mode==STORE_NETWORK_MESH_ONLY) {
            save.setup.group_action=2;save.setup.group[0]=1;save.setup.secret[0]=2;
        }
        const StoreProvision old_provision=runtime.store.record.provision;
        const AppState old_state=runtime.state;
        const KatmedTime old_time=runtime.time;
        const struct timeval old_wall=fake_wall;
        const unsigned before=writes;
        fail_wall_set_on=fake_wall_sets+1;
        config_execute(&runtime,&save,&reply);fail_wall_set_on=0;
        assert(reply.status==KATMED_CONFIG_TIME_UNAVAILABLE && writes==before &&
               fake_wall_sets==1 && fake_wall.tv_sec==old_wall.tv_sec &&
               !runtime.reboot_required && runtime.setup_ap &&
               !memcmp(&runtime.store.record.provision,&old_provision,sizeof(old_provision)) &&
               !memcmp(&runtime.state,&old_state,sizeof(old_state)) &&
               !memcmp(&runtime.time,&old_time,sizeof(old_time)) &&
               manual_clock_marker==0 && runtime.utc_source==0);

        /* Reject the nonpersistent TIME_SYNC event after settimeofday succeeds. */
        runtime.state.has_time_sync=true;
        runtime.state.last_time_sync=runtime.state.clock;
        runtime.state.last_time_sync.utc_valid=true;
        runtime.state.last_time_sync.utc_ms=INT64_C(1792758300000);
        runtime.state.last_time_sync.quality=CLOCK_HOLDOVER;
        runtime.state.last_time_sync_id=runtime.boot;
        const AppState rejected_state=runtime.state;
        const unsigned app_before=writes, wall_before=fake_wall_sets;
        config_execute(&runtime,&save,&reply);
        assert(reply.status==KATMED_CONFIG_TIME_UNAVAILABLE &&
               writes==app_before+1 && fake_wall_sets==wall_before+2 &&
               fake_wall.tv_sec==old_wall.tv_sec &&
               !memcmp(&runtime.state,&rejected_state,sizeof(rejected_state)) &&
               !memcmp(&runtime.time,&old_time,sizeof(old_time)) &&
               !runtime.store.record.provision.configured &&
               !runtime.reboot_required && manual_clock_marker==0 && runtime.utc_source==0 &&
               store_get_status(&runtime.store,NULL,NULL,NULL)==STORE_OK);
        runtime.state=old_state;
        const unsigned stale_before=writes, stale_wall=fake_wall_sets;
        config_execute(&runtime,&save,&reply);
        assert(reply.status==KATMED_CONFIG_STALE && writes==stale_before &&
               fake_wall_sets==stale_wall);
        config_execute(&runtime,&get,&reply);
        assert(reply.status==KATMED_CONFIG_OK && !reply.setup.configured &&
               reply.setup.clock_required);
        snprintf(save.revision,sizeof(save.revision),"%s",reply.snapshot.revision);

        if (mode==STORE_NETWORK_MESH_ONLY) {
            save.setup.group[0]=0;save.setup.secret[0]=0;
            const unsigned rejected_before=writes, rejected_wall=fake_wall_sets;
            config_execute(&runtime,&save,&reply);
            assert(reply.status==KATMED_CONFIG_INVALID && writes==rejected_before &&
                   fake_wall_sets==rejected_wall+2 && fake_wall.tv_sec==old_wall.tv_sec &&
                   !memcmp(&runtime.state,&old_state,sizeof(old_state)) &&
                   !memcmp(&runtime.time,&old_time,sizeof(old_time)) &&
                   !runtime.store.record.provision.configured && !runtime.reboot_required &&
                   manual_clock_marker==0 && runtime.utc_source==0);
            fail_wall_set_on=fake_wall_sets+2;
            config_execute(&runtime,&save,&reply);fail_wall_set_on=0;
            assert(reply.status==KATMED_CONFIG_COMMIT_UNKNOWN &&
                   !runtime.store.record.provision.configured &&
                   !memcmp(&runtime.state,&old_state,sizeof(old_state)) &&
                   !memcmp(&runtime.time,&old_time,sizeof(old_time)) &&
                   !runtime.reboot_required && manual_clock_marker==0 && runtime.utc_source==0);
            fake_wall=old_wall; /* Simulate external recovery of the failed wall-clock rollback. */
            save.setup.group[0]=1;save.setup.secret[0]=2;
        }

        /* The reserved ID is durable; only this setup write has an uncertain result. */
        const unsigned commit_before=writes, commit_wall=fake_wall_sets;
        fail_commit_on_write=writes+1;
        config_execute(&runtime,&save,&reply);fail_commit_on_write=0;
        assert(reply.status==KATMED_CONFIG_COMMIT_UNKNOWN && writes==commit_before+1 &&
               fake_wall_sets==commit_wall+2 && fake_wall.tv_sec==old_wall.tv_sec &&
               !memcmp(&runtime.store.record.provision,&old_provision,sizeof(old_provision)) &&
               !memcmp(&runtime.state,&old_state,sizeof(old_state)) &&
               !memcmp(&runtime.time,&old_time,sizeof(old_time)) &&
               !runtime.reboot_required && runtime.setup_ap &&
               manual_clock_marker==0 && runtime.utc_source==0 &&
               store_get_status(&runtime.store,NULL,NULL,NULL)==STORE_UNAVAILABLE);

        /* Reopen the committed blob after the uncertain result, then retry. */
        initialize_runtime();katmed_time_init(&runtime.time,runtime.boot_domain);
        assert(!runtime.store.record.provision.configured && manual_clock_marker==0 &&
               !clock_sample(runtime.boot_domain).utc_valid);
        assert(start_runtime_network(&runtime) && runtime.setup_ap && fake_web_enabled);
        config_execute(&runtime,&get,&reply);
        assert(reply.status==KATMED_CONFIG_OK && reply.setup.setup_open &&
               !reply.setup.configured && reply.setup.clock_required);
        snprintf(save.revision,sizeof(save.revision),"%s",reply.snapshot.revision);
        config_execute(&runtime,&save,&reply);
        assert(reply.status==KATMED_CONFIG_OK && runtime.reboot_required &&
               runtime.setup_ap && runtime.store.record.provision.configured &&
               runtime.store.record.provision.network_mode==mode &&
               runtime.utc_source==3 && manual_clock_marker==MANUAL_CLOCK_MARKER &&
               clock_sample(runtime.boot_domain).quality==CLOCK_HOLDOVER);
        if (mode==STORE_NETWORK_MESH_ONLY)
            assert(runtime.store.record.provision.group[0]==1 &&
                   runtime.store.record.provision.secret[0]==2);
        runtime.reboot_required=false;
        config_execute(&runtime,&save,&reply);
        assert(reply.status==KATMED_CONFIG_STALE);
    }
    /* A configured group with synthetic shared data rejects a new binding. */
    committed_length=0;fail_commit=false;fail_commit_on_write=0;
    fake_microseconds=1000000;fake_wall=(struct timeval){.tv_sec=1600000000};
    manual_clock_marker=0;
    initialize_runtime();katmed_time_init(&runtime.time,runtime.boot_domain);
    runtime.store.record.shared.image_seconds=8u*3600u;
    StoreProvision bound={.configured=true,.network_mode=STORE_NETWORK_MESH_ONLY,
                          .group={1},.secret={2}};
    assert(store_save_setup(&runtime.store,&bound)==STORE_OK);
    assert(store_request_setup(&runtime.store)==STORE_OK);
    assert(start_runtime_network(&runtime) && runtime.setup_ap);
    KatmedConfigRequest get={.operation=KATMED_CONFIG_SETUP_GET};
    KatmedConfigResponse reply={0};config_execute(&runtime,&get,&reply);
    assert(reply.status==KATMED_CONFIG_OK && reply.setup.configured && reply.setup.setup_open);
    KatmedConfigRequest save={.operation=KATMED_CONFIG_SETUP_SAVE};
    snprintf(save.revision,sizeof(save.revision),"%s",reply.snapshot.revision);
    save.setup.mode=STORE_NETWORK_MESH_ONLY;save.setup.group_action=2;
    save.setup.group[0]=3;save.setup.secret[0]=4;
    snprintf(save.setup.local_datetime,sizeof(save.setup.local_datetime),"2026-10-23T14:25");
    const AppState prior_state=runtime.state;
    const KatmedTime prior_time=runtime.time;
    const struct timeval prior_wall=fake_wall;
    const StoreProvision prior_provision=runtime.store.record.provision;
    const unsigned bound_before=writes, bound_wall=fake_wall_sets;
    config_execute(&runtime,&save,&reply);
    assert(reply.status==KATMED_CONFIG_STALE && writes==bound_before+1 &&
           fake_wall_sets==bound_wall+2 && fake_wall.tv_sec==prior_wall.tv_sec &&
           !memcmp(&runtime.state,&prior_state,sizeof(prior_state)) &&
           !memcmp(&runtime.time,&prior_time,sizeof(prior_time)) &&
           !memcmp(&runtime.store.record.provision,&prior_provision,sizeof(prior_provision)) &&
           runtime.store.record.bound_group[0]==1 &&
           runtime.setup_ap && !runtime.reboot_required &&
           manual_clock_marker==0 && runtime.utc_source==0 &&
           store_get_status(&runtime.store,NULL,NULL,NULL)==STORE_OK);
    initialize_runtime();katmed_time_init(&runtime.time,runtime.boot_domain);
    assert(runtime.store.record.provision.group[0]==1 &&
           runtime.store.record.provision.secret[0]==2);
    assert(start_runtime_network(&runtime) && runtime.setup_ap);
    config_execute(&runtime,&get,&reply);
    snprintf(save.revision,sizeof(save.revision),"%s",reply.snapshot.revision);
    save.setup.group[0]=1;save.setup.secret[0]=2;
    config_execute(&runtime,&save,&reply);
    assert(reply.status==KATMED_CONFIG_OK && runtime.reboot_required &&
           runtime.store.record.provision.group[0]==1 &&
           runtime.store.record.provision.secret[0]==2 &&
           manual_clock_marker==MANUAL_CLOCK_MARKER);
    /* Online setup retains its store-only path and does not set a manual clock. */
    committed_length=0;fake_microseconds=1000000;manual_clock_marker=0;
    initialize_runtime();katmed_time_init(&runtime.time,runtime.boot_domain);
    assert(start_runtime_network(&runtime) && runtime.setup_ap);
    config_execute(&runtime,&get,&reply);
    assert(reply.status==KATMED_CONFIG_OK);
    save=(KatmedConfigRequest){.operation=KATMED_CONFIG_SETUP_SAVE};
    snprintf(save.revision,sizeof(save.revision),"%s",reply.snapshot.revision);
    save.setup.mode=STORE_NETWORK_ONLINE;save.setup.group_action=2;
    save.setup.group[0]=1;save.setup.secret[0]=2;
    snprintf(save.setup.ssid,sizeof(save.setup.ssid),"synthetic");
    snprintf(save.setup.password,sizeof(save.setup.password),"test-only");
    snprintf(save.setup.time_source,sizeof(save.setup.time_source),"time.test");
    const unsigned online_wall=fake_wall_sets;
    config_execute(&runtime,&save,&reply);
    assert(reply.status==KATMED_CONFIG_OK && runtime.reboot_required &&
           runtime.store.record.provision.network_mode==STORE_NETWORK_ONLINE &&
           runtime.store.record.wifi_profile_count==1 &&
           fake_wall_sets==online_wall && !runtime.time.utc_known &&
           manual_clock_marker==0 && runtime.utc_source==0);
    puts("setup save clock transaction: offline/mesh failures, rollback, reopen, retry passed");
}

static void test_setup_commit_unknown_after_write(void)
{
    committed_length=0;fail_commit=false;fail_commit_on_write=0;
    commit_then_unknown_on_write=0;probe_setup_marker=false;
    fake_microseconds=1000000;fake_wall_sets=0;fail_wall_set_on=0;
    fake_wall=(struct timeval){.tv_sec=1600000000};manual_clock_marker=0;
    initialize_runtime();katmed_time_init(&runtime.time,runtime.boot_domain);
    assert(start_runtime_network(&runtime) && runtime.setup_ap);
    KatmedConfigRequest get={.operation=KATMED_CONFIG_SETUP_GET};
    KatmedConfigResponse reply={0};config_execute(&runtime,&get,&reply);
    assert(reply.status==KATMED_CONFIG_OK && !reply.setup.configured);
    KatmedConfigRequest save={.operation=KATMED_CONFIG_SETUP_SAVE};
    snprintf(save.revision,sizeof(save.revision),"%s",reply.snapshot.revision);
    save.setup.mode=STORE_NETWORK_OFFLINE;
    snprintf(save.setup.local_datetime,sizeof(save.setup.local_datetime),"2026-10-23T14:25");
    const AppState old_state=runtime.state;
    const KatmedTime old_time=runtime.time;
    const struct timeval old_wall=fake_wall;
    const unsigned before=writes;
    commit_then_unknown_on_write=writes+2; /* ID reservation, then setup blob. */
    probe_setup_marker=true;
    config_execute(&runtime,&save,&reply);
    probe_setup_marker=false;commit_then_unknown_on_write=0;
    assert(reply.status==KATMED_CONFIG_COMMIT_UNKNOWN && writes==before+2 &&
           runtime.store.uncertain && !runtime.store.record.provision.configured &&
           !runtime.reboot_required && runtime.setup_ap &&
           !memcmp(&runtime.state,&old_state,sizeof(old_state)) &&
           !memcmp(&runtime.time,&old_time,sizeof(old_time)) &&
           fake_wall.tv_sec==old_wall.tv_sec && manual_clock_marker==0 &&
           runtime.utc_source==0);
    initialize_runtime();katmed_time_init(&runtime.time,runtime.boot_domain);
    assert(runtime.store.record.provision.configured &&
           runtime.store.record.provision.network_mode==STORE_NETWORK_OFFLINE &&
           manual_clock_marker==0 && !runtime.time.utc_known);
}

static void test_independent_system_datetime(void)
{
    committed_length=0;fail_commit=false;fake_microseconds=1000000;fake_wall_sets=0;
    initialize_runtime();katmed_time_init(&runtime.time,runtime.boot_domain);
    StoreProvision online={.configured=true,.network_mode=STORE_NETWORK_ONLINE,
        .group={1},.secret={2},.ssid="synthetic",.ssid_length=9,
        .password="test-only",.password_length=9,.time_source="time.test",.time_source_length=9};
    assert(store_save_setup(&runtime.store,&online)==STORE_OK);
    const StoreRecord original=runtime.store.record;
    const uint32_t medication=runtime.state.settings.medication_seconds;
    const uint32_t images=runtime.state.settings.image_seconds;
    const unsigned shared_calls=fake_shared_calls,mesh_calls=fake_mesh_start_calls;
    const unsigned ap_calls=setup_config_calls,web_calls=fake_web_policy_calls;
    KatmedConfigRequest get={.operation=KATMED_CONFIG_GET};
    KatmedConfigResponse reply={0};config_execute(&runtime,&get,&reply);
    assert(reply.status==KATMED_CONFIG_OK && !reply.snapshot.system_datetime[0]);
    KatmedConfigRequest set={.operation=KATMED_CONFIG_SAVE,.field=KATMED_CONFIG_SYSTEM_DATETIME};
    snprintf(set.revision,sizeof(set.revision),"%s",reply.snapshot.revision);
    const char *invalid[]={"2026-03-29T02:30","2026-10-25T02:30","2026-02-30T12:00","14:25"};
    const unsigned before_invalid=writes;
    for(unsigned i=0;i<sizeof(invalid)/sizeof(invalid[0]);++i) {
        snprintf(set.value,sizeof(set.value),"%s",invalid[i]);
        config_execute(&runtime,&set,&reply);
        assert(reply.status==KATMED_CONFIG_INVALID && fake_wall_sets==0 && writes==before_invalid);
    }
    snprintf(set.value,sizeof(set.value),"2026-10-23T14:25");
    config_execute(&runtime,&set,&reply);
    assert(reply.status==KATMED_CONFIG_OK && fake_wall_sets==1 &&
           !strcmp(reply.snapshot.system_datetime,set.value) && writes>before_invalid);
    assert(runtime.utc_source==3 && !time_shareable(&runtime) &&
           clock_sample(runtime.boot_domain).quality==CLOCK_HOLDOVER);
    const unsigned before_stale=writes;
    config_execute(&runtime,&set,&reply);
    assert(reply.status==KATMED_CONFIG_STALE && fake_wall_sets==1 && writes==before_stale);
    fake_microseconds+=INT64_C(60000000);
    config_execute(&runtime,&get,&reply);
    assert(reply.status==KATMED_CONFIG_OK && !strcmp(reply.snapshot.system_datetime,"2026-10-23T14:26"));
    snprintf(set.revision,sizeof(set.revision),"%s",reply.snapshot.revision);
    snprintf(set.value,sizeof(set.value),"2026-10-23T15:00");
    config_execute(&runtime,&set,&reply);
    assert(reply.status==KATMED_CONFIG_OK && fake_wall_sets==2);
    config_execute(&runtime,&set,&reply);
    assert(reply.status==KATMED_CONFIG_STALE && fake_wall_sets==2);
    assert(!memcmp(&original.provision,&runtime.store.record.provision,sizeof(original.provision)) &&
           !memcmp(original.wifi_profiles,runtime.store.record.wifi_profiles,sizeof(original.wifi_profiles)) &&
           !memcmp(&original.local,&runtime.store.record.local,sizeof(original.local)) &&
           !memcmp(&original.display,&runtime.store.record.display,sizeof(original.display)) &&
           !memcmp(&original.last_confirmation,&runtime.store.record.last_confirmation,sizeof(original.last_confirmation)));
    assert(runtime.state.start_reason==START_BOOT && runtime.state.alarm_active &&
           !runtime.store.record.last_confirmation.valid &&
           runtime.state.settings.medication_seconds==medication && runtime.state.settings.image_seconds==images);
    assert(!runtime.reboot_required && !runtime.setup_ap && fake_shared_calls==shared_calls &&
           fake_mesh_start_calls==mesh_calls && setup_config_calls==ap_calls && fake_web_policy_calls==web_calls);
    config_execute(&runtime,&get,&reply);
    snprintf(set.revision,sizeof(set.revision),"%s",reply.snapshot.revision);
    snprintf(set.value,sizeof(set.value),"2026-10-23T16:00");
    const KatmedTime previous=runtime.time;
    const struct timeval previous_wall=fake_wall;
    const unsigned failure_writes=writes, failure_wall_sets=fake_wall_sets;
    const uint32_t failure_trace=runtime.store.backend_commit_failures;
    fake_microseconds+=1000000;
    runtime.time_sequence=runtime.time_sequence_end;
    fail_commit=true;config_execute(&runtime,&set,&reply);fail_commit=false;
    assert(reply.status==KATMED_CONFIG_COMMIT_UNKNOWN && writes==failure_writes+1 &&
           runtime.store.backend_commit_failures==failure_trace+1 &&
           runtime.store.uncertain && fake_wall_sets==failure_wall_sets+2 &&
           fake_wall.tv_sec==previous_wall.tv_sec &&
           !memcmp(&previous,&runtime.time,sizeof(previous)) &&
           manual_clock_marker==MANUAL_CLOCK_MARKER && runtime.utc_source==3);
    puts("independent system datetime: owner/CAS/getter/DST/failure/profile isolation passed; wall clock is fake");
}

static void test_independent_system_datetime_failed_rollback(void)
{
    KatmedConfigRequest setup_save;
    setup_with_existing_manual_marker(&setup_save);
    KatmedConfigRequest get={.operation=KATMED_CONFIG_GET};
    KatmedConfigResponse reply={0};config_execute(&runtime,&get,&reply);
    assert(reply.status==KATMED_CONFIG_OK);
    KatmedConfigRequest set={.operation=KATMED_CONFIG_SAVE,
                             .field=KATMED_CONFIG_SYSTEM_DATETIME};
    snprintf(set.revision,sizeof(set.revision),"%s",reply.snapshot.revision);
    snprintf(set.value,sizeof(set.value),"2026-10-23T16:00");
    const AppState old_state=runtime.state;
    const KatmedTime old_time=runtime.time;
    const struct timeval old_wall=fake_wall;
    const unsigned before=writes, before_wall=fake_wall_sets;
    const uint32_t before_failures=runtime.store.backend_commit_failures;
    runtime.time_sequence=runtime.time_sequence_end;
    fail_commit_on_write=writes+1;
    fail_wall_set_on=fake_wall_sets+2;
    probe_setup_marker=true;
    config_execute(&runtime,&set,&reply);
    probe_setup_marker=false;fail_commit_on_write=0;fail_wall_set_on=0;
    assert(reply.status==KATMED_CONFIG_COMMIT_UNKNOWN && writes==before+1 &&
           runtime.store.backend_commit_failures==before_failures+1 &&
           runtime.store.uncertain && fake_wall_sets==before_wall+2 &&
           fake_wall.tv_sec!=old_wall.tv_sec &&
           !memcmp(&runtime.state,&old_state,sizeof(old_state)) &&
           !memcmp(&runtime.time,&old_time,sizeof(old_time)) &&
           manual_clock_marker==0 && runtime.utc_source==3);
    assert_sw_boot_skips_untrusted_wall();
}

static void test_independent_system_datetime_unavailable(void)
{
    committed_length=0;fail_commit=false;fail_commit_on_write=0;
    fake_microseconds=1000000;fake_wall_sets=0;
    fake_wall=(struct timeval){.tv_sec=1600000000};
    manual_clock_marker=0;
    initialize_runtime();katmed_time_init(&runtime.time,runtime.boot_domain);
    const KatmedConfigRequest get={.operation=KATMED_CONFIG_GET};
    KatmedConfigResponse reply={0};config_execute(&runtime,&get,&reply);
    assert(reply.status==KATMED_CONFIG_OK);
    KatmedConfigRequest set={.operation=KATMED_CONFIG_SAVE,.field=KATMED_CONFIG_SYSTEM_DATETIME};
    snprintf(set.revision,sizeof(set.revision),"%s",reply.snapshot.revision);
    snprintf(set.value,sizeof(set.value),"2026-10-23T14:25");
    const unsigned before=writes;
    fail_wall_set_on=1;
    config_execute(&runtime,&set,&reply);
    fail_wall_set_on=0;
    assert(reply.status==KATMED_CONFIG_TIME_UNAVAILABLE && writes==before &&
           fake_wall.tv_sec==1600000000 && !clock_sample(runtime.boot_domain).utc_valid &&
           manual_clock_marker==0 && runtime.utc_source==0 && !runtime.reboot_required);
    UiRequest display={.kind=UI_REQUEST_SET_SYSTEM_TIME};
    snprintf(display.value.local_datetime,sizeof(display.value.local_datetime),"%s","2026-10-23T14:25");
    fail_wall_set_on=2;
    assert(submit_ui(&runtime,&display)==UI_SUBMIT_UNAVAILABLE && writes==before);
    fail_wall_set_on=0;
    config_execute(&runtime,&set,&reply);
    assert(reply.status==KATMED_CONFIG_OK &&
           !strcmp(reply.snapshot.system_datetime,"2026-10-23T14:25"));
    puts("manual clock: clock unavailable distinguished from invalid input on web and display");
}

static void test_reset_display_close_retry(void)
{
    memset(&runtime,0,sizeof(runtime));
    reset_marker=false;
    fake_microseconds=1000000;
    reset_mutex=xSemaphoreCreateMutexStatic(&reset_mutex_storage);
    assert(katmed_runtime_reset_arm(&runtime,false) && reset_marker);
    assert(web_reset_cancel(&runtime)==KATMED_WEB_RESET_CANCELLED && !reset_marker);
    const uint64_t generation=runtime.reset_web_close_generation;
    fail_ui_lock=true;
    reset_display_step(&runtime,monotonic_ms());
    fail_ui_lock=false;
    assert(runtime.reset_web_close && reset_display_closes==0);
    block_reset_lock_during_display=true;
    reset_display_step(&runtime,monotonic_ms());
    block_reset_lock_during_display=false;
    assert(runtime.reset_web_close && runtime.reset_web_close_generation==generation &&
           reset_display_closes==0);
    reset_display_step(&runtime,monotonic_ms());
    reset_display_step(&runtime,monotonic_ms());
    assert(!runtime.reset_web_close && reset_display_closes==1);
    assert(!runtime.reset_requested && !runtime.reset_active && !reset_marker);

    /* A newly armed tile must survive a notification for its predecessor. */
    assert(katmed_runtime_reset_arm(&runtime,false) && reset_marker);
    assert(web_reset_cancel(&runtime)==KATMED_WEB_RESET_CANCELLED && !reset_marker);
    assert(katmed_runtime_reset_arm(&runtime,false) && reset_marker);
    reset_display_step(&runtime,monotonic_ms());
    assert(!runtime.reset_web_close && reset_display_closes==1 && reset_marker);
    assert(katmed_runtime_reset_cancel(&runtime) && !reset_marker);
    /* Expiry revokes the one-boot marker even when the panel cannot close. */
    assert(katmed_runtime_reset_arm(&runtime,false) && reset_marker);
    const uint64_t deadline=runtime.reset_prepared_at_ms+reset_confirmation_lifetime_ms;
    fail_ui_lock=true;
    fake_microseconds=deadline*1000u;
    reset_display_step(&runtime,monotonic_ms());
    assert(reset_marker && runtime.reset_prepared && !runtime.reset_web_close);
    fake_microseconds+=1000u;
    reset_display_step(&runtime,monotonic_ms());
    assert(!reset_marker && !runtime.reset_prepared && runtime.reset_web_close);
    assert(reset_display_closes==1);
    assert(web_reset_status(&runtime)==KATMED_WEB_RESET_IDLE);
    fail_ui_lock=false;
    reset_display_step(&runtime,monotonic_ms());
    assert(!runtime.reset_web_close && reset_display_closes==2);
    puts("reset display close retries both locks and cannot close a newer preparation");
    puts("physical reset preparation expires even when the display is locked");
}

int main(int argc, char **argv)
{
#ifdef KATMED_TEST_SNTP_GENERATION
    if(argc==2 && !strcmp(argv[1],"sntp_generation")) {
        test_wifi_generation_change_during_sntp();return 0;
    }
#endif

    if(argc==2 && !strcmp(argv[1],"reset_display_retry")) {
        test_reset_display_close_retry();return 0;
    }
    if(argc==2 && !strcmp(argv[1],"system_datetime")){
        test_independent_system_datetime();
        test_independent_system_datetime_unavailable();
        test_independent_system_datetime_failed_rollback();return 0;
    }
    if(argc==2 && !strcmp(argv[1],"setup_save_clock")){
        test_setup_save_clock_transaction();
        test_setup_marker_rollback_failures();
        test_setup_commit_unknown_after_write();return 0;
    }
#ifdef KATMED_TEST_EMERGENCY_UI
    if(argc==2 && !strcmp(argv[1],"emergency_owner")){test_emergency_owner();return 0;}
#endif
    if(argc==2 && !strcmp(argv[1],"owner_completion")){test_owner_domain_completion();return 0;}
    if(argc==2 && !strncmp(argv[1],"physical_category_",18)){test_one_physical_category((unsigned)(argv[1][18]-'0'));return 0;}
    if(argc==2 && !strcmp(argv[1],"physical_owners")){test_all_physical_owners();return 0;}
    if(argc==2 && !strcmp(argv[1],"wifi_owner")){test_wifi_owner();return 0;}
    if(argc==2 && !strcmp(argv[1],"wifi_list_revision")){test_wifi_list_revision();return 0;}
    if(argc==2 && !strcmp(argv[1],"owner_snapshot")){test_owner_snapshot();return 0;}
    if(argc==2 && !strcmp(argv[1],"language_clock_owner")){return test_language_physical_clock();}
    if(argc==2 && !strcmp(argv[1],"language_http_owner")){test_language_http_owner();return 0;}
    if(argc==2 && !strcmp(argv[1],"language_owner")){test_language_app_owner();return 0;}
    if(argc==2 && !strcmp(argv[1],"boot_identity")){test_boot_factory_identity();return 0;}
    if(argc==2 && !strcmp(argv[1],"offline_exit_clock")){
        test_offline_exit_clock_policy();
        return 0;
    }
    if(argc==2 && !strcmp(argv[1],"night_due_backlight")){
        test_night_due_backlight();
        return 0;
    }
    if(argc==2 && !strcmp(argv[1],"night_bridge")){
        test_display_app_loop_bridge();
        test_brightness_preview_bridge();
        test_boot_factory_identity();
        test_night_due_backlight();
        return 0;
    }
    if(argc==2 && !strcmp(argv[1],"night")){test_local_display_settings();return 0;}
    if (argc==2 && strcmp(argv[1],"orientation")==0) {test_orientation_mode();return 0;}
    if (argc==2 && strcmp(argv[1],"offline_confirm")==0) {
        test_offline_confirmations_do_not_fill_mesh_queue();return 0;
    }
    if (argc==2 && strcmp(argv[1],"offline_random")==0) {
        test_offline_random_commits_without_mesh();return 0;
    }
    if (argc==2 && strcmp(argv[1],"offline_deadline")==0) {
        test_offline_manual_deadline_preserves_guards();return 0;
    }
    if (argc==2 && strcmp(argv[1],"offline_deadline_restore")==0) {
        test_offline_deadline_restore();return 0;
    }
    if (argc==2 && strcmp(argv[1],"offline_deadline_provenance")==0) {
        test_offline_deadline_provenance();return 0;
    }
    if (argc==2 && strcmp(argv[1],"offline_after_mesh_follower")==0) {
        test_offline_after_mesh(true);return 0;
    }
    if (argc==2 && strcmp(argv[1],"offline_after_mesh_root")==0) {
        test_offline_after_mesh(false);return 0;
    }
    if (argc==2 && strcmp(argv[1],"offline_domain_transactions")==0) {
        test_offline_domain_transactions();return 0;
    }
    if (argc==2 && strcmp(argv[1],"offline_domain_legacy")==0) {
        test_offline_domain_legacy();return 0;
    }
    assert(argc==1);
    test_offline_confirmations_do_not_fill_mesh_queue();
    test_offline_random_commits_without_mesh();
    test_offline_manual_deadline_preserves_guards();
    test_offline_deadline_restore();
    test_offline_deadline_provenance();
    test_offline_after_mesh(true);
    test_offline_after_mesh(false);
    test_offline_domain_transactions();
    test_offline_domain_legacy();
    Runtime setup={0};
    assert(start_setup_ap(&setup) && setup.setup_ap && setup_config_calls==1);
    test_runtime_setup_and_emergency();
    test_manual_setup_ap_failure_preserves_online_profile();
    test_mesh_only_without_station_profile();
    test_offline_exit_clock_policy();
    fake_microseconds=1000000;
    initialize_runtime();
    assert(runtime.state.alarm_active && !runtime.state.has_last_confirmation);
    katmed_time_init(&runtime.time,runtime.boot_domain);
    mesh_utc_received(&runtime,monotonic_ms(),INT64_C(1792400400000),CLOCK_SYNCHRONIZED);
    assert(runtime.state.has_time_sync &&
           runtime.state.last_time_sync.quality==CLOCK_SYNCHRONIZED &&
           !runtime.state.has_last_confirmation);
    initialize_runtime();
    const unsigned before=writes;
    UiRequest shared = {.kind=UI_REQUEST_SET_MEDICATION_SECONDS};
    shared.value.seconds=3600;
    assert(submit_ui(&runtime,&shared)==UI_SUBMIT_UNAVAILABLE && writes==before);
    UiRequest confirm = {.kind=UI_REQUEST_CONFIRM};
    fake_microseconds=2000000;
    const UiRequest dismiss = {.kind=UI_REQUEST_DISMISS_BOOT};
    const size_t boot_blob_length=committed_length;
    uint8_t boot_blob[KATMED_STORE_BLOB_MAX];
    memcpy(boot_blob,committed,boot_blob_length);
    assert(submit_ui(&runtime,&dismiss)==UI_SUBMIT_DISMISSED);
    assert(writes==before && committed_length==boot_blob_length &&
           memcmp(committed,boot_blob,boot_blob_length)==0 &&
           !runtime.state.has_last_confirmation &&
           runtime.state.deadline.effective_monotonic_ms==0 &&
           runtime.store.record.pending_count==0);
    assert(submit_ui(&runtime,&dismiss)==UI_SUBMIT_STALE);
    assert(submit_ui(&runtime,&confirm)==UI_SUBMIT_STALE);
    assert(writes==before);
    assert(submit_due_confirm()==UI_SUBMIT_PENDING);
    assert(!runtime.state.alarm_active && runtime.state.has_last_confirmation &&
           runtime.state.confirmation_pending_sync && runtime.store.record.pending_count==1);
    const EventId first=runtime.state.last_confirmation_id;
    assert(submit_ui(&runtime,&confirm)==UI_SUBMIT_STALE);
    assert(runtime.store.record.pending_count==1 &&
           runtime.state.last_confirmation_id.sequence==first.sequence);
    UiRequest clock_style = {.kind=UI_REQUEST_SET_CLOCK_STYLE};
    clock_style.value.clock_style=ANALOG;
    assert(submit_ui(&runtime,&clock_style)==UI_SUBMIT_COMMITTED);
    assert(runtime.local.clock_style==ANALOG);
    UiRequest orientation = {.kind=UI_REQUEST_SET_ORIENTATION};
    orientation.value.orientation=ORIENTATION_270;
    assert(submit_ui(&runtime,&orientation)==UI_SUBMIT_COMMITTED);
    assert(runtime.local.orientation==ORIENTATION_270 && board_orientation==ORIENTATION_270);
    const unsigned after=writes;
    fake_microseconds+=25000;
    AppEffects effects={0};
    ClockSample now=clock_sample(runtime.boot_domain);
    assert(app_tick(&runtime.state,&now,&effects)==APP_OK);
    assert(!effects.persistence_required && writes==after);
    assert(ui_next_view(BACKGROUND,SWIPE_RIGHT,false)==CLOCK);
    assert(ui_next_view(CLOCK,SWIPE_LEFT,false)==BACKGROUND);
    assert(writes==after); // Transient clock visibility never reaches Store.
    initialize_runtime(); // Actual decode and fresh boot identity, no reused timer.
    assert(runtime.state.alarm_active && runtime.state.start_reason==START_BOOT);
    assert(runtime.local.orientation==ORIENTATION_270 && runtime.local.clock_style==ANALOG);
    publish_ui_owner(&runtime);
    assert(pending_confirmations(&runtime)==1 && storage_ready(&runtime));
    ClockSample historical={0};
    assert(historical_confirmation(&runtime,&historical));
    assert(!historical.utc_valid && historical.domain!=runtime.state.clock.domain);
    assert(runtime.state.deadline.effective_monotonic_ms==0);
    const StoreRecord preserved=runtime.store.record;
    const size_t preserved_length=committed_length;
    uint8_t preserved_blob[KATMED_STORE_BLOB_MAX];
    memcpy(preserved_blob,committed,preserved_length);
    const unsigned before_reboot_dismiss=writes;
    runtime.mesh_started=true;
    fake_mesh_connected=true; /* Group transport is available on this boot. */
    fake_mesh_coordinator=false;
    assert(submit_ui(&runtime,&dismiss)==UI_SUBMIT_DISMISSED);
    assert(writes==before_reboot_dismiss && fake_mesh_notifications==0 &&
           committed_length==preserved_length &&
           memcmp(committed,preserved_blob,preserved_length)==0 &&
           memcmp(&runtime.store.record,&preserved,sizeof(preserved))==0);
    assert(submit_ui(&runtime,&dismiss)==UI_SUBMIT_STALE);
    assert(submit_ui(&runtime,&confirm)==UI_SUBMIT_STALE);
    assert(store_ack_pending(&runtime.store,&runtime.state,
           (EventId){runtime.boot.device,runtime.boot.epoch,2},true)==STORE_NOT_FOUND);
    assert(writes==before_reboot_dismiss && fake_mesh_notifications==0 &&
           runtime.store.record.pending_count==1 &&
           runtime.store.record.last_confirmation.valid &&
           runtime.store.record.history.deadline.effective_monotonic_ms==
               preserved.history.deadline.effective_monotonic_ms);
    initialize_runtime();
    assert(runtime.state.alarm_active && runtime.state.start_reason==START_BOOT &&
           runtime.store.record.pending_count==1 &&
           runtime.store.record.last_confirmation.valid &&
           runtime.store.record.history.deadline.effective_monotonic_ms==
               preserved.history.deadline.effective_monotonic_ms);
    fail_commit=true;
    const AppState before_state=runtime.state;
    fake_microseconds+=1000000;
    assert(submit_due_confirm()==UI_SUBMIT_UNAVAILABLE);
    publish_ui_owner(&runtime);
    assert(runtime.state.alarm_active==before_state.alarm_active &&
           runtime.state.round.ordinal==before_state.round.ordinal && !storage_ready(&runtime));
    /* Real board callback + Core + durable Store, with no authenticated peer.
     * The Mesh transport double below still commits through store_apply_event. */
    committed_length=0;
    fail_commit=false;
    initialize_runtime();
    runtime.mesh_started=true;
    fake_mesh_connected=false;
    fake_mesh_coordinator=true;
    fake_mesh_result=MESH_ACCEPTED;
    UiRequest image={.kind=UI_REQUEST_SET_IMAGE_SECONDS};
    image.value.seconds=7200;
    assert(submit_ui(&runtime,&image)==UI_SUBMIT_COMMITTED);
    assert(runtime.state.settings.image_seconds==7200 &&
           runtime.store.record.shared.image_seconds==7200);
    initialize_runtime();
    assert(runtime.state.settings.image_seconds==7200); /* Actual blob decode. */
    runtime.mesh_started=true;
    katmed_time_init(&runtime.time,runtime.boot_domain);
    assert(katmed_time_accept_utc(&runtime.time,(uint64_t)(fake_microseconds/1000),INT64_C(1792400400000),CLOCK_SYNCHRONIZED));
    fake_microseconds+=1000000;
    assert(submit_due_confirm()==UI_SUBMIT_PENDING);
    KatmedConfigRequest web={.operation=KATMED_CONFIG_GET};
    KatmedConfigResponse web_reply={0};
    config_execute(&runtime,&web,&web_reply);
    assert(web_reply.status==KATMED_CONFIG_OK &&
           strcmp(web_reply.snapshot.image_hours,"2")==0);
    web.operation=KATMED_CONFIG_SAVE;
    web.field=KATMED_CONFIG_MEDICATION_HOURS;
    strcpy(web.revision,"stale");
    strcpy(web.value,"1.5");
    config_execute(&runtime,&web,&web_reply);
    assert(web_reply.status==KATMED_CONFIG_STALE);
    web.operation=KATMED_CONFIG_GET;
    config_execute(&runtime,&web,&web_reply);
    strcpy(web.revision,web_reply.snapshot.revision);
    web.operation=KATMED_CONFIG_SAVE;
    strcpy(web.value,"0");
    config_execute(&runtime,&web,&web_reply);
    assert(web_reply.status==KATMED_CONFIG_INVALID);
    web.field=KATMED_CONFIG_ORIENTATION;
    strcpy(web.value,"180");
    config_execute(&runtime,&web,&web_reply);
    assert(web_reply.status==KATMED_CONFIG_OK &&
           web_reply.snapshot.orientation==ORIENTATION_180 &&
           board_orientation==ORIENTATION_180);
    web.operation=KATMED_CONFIG_PREVIEW_TIME;
    strcpy(web.revision,web_reply.snapshot.revision);
    strcpy(web.value,"14:30");
    config_execute(&runtime,&web,&web_reply);
    assert(web_reply.status==KATMED_CONFIG_OK &&
           strcmp(web_reply.preview.time,"14:30")==0);
    web.operation=KATMED_CONFIG_SAVE;
    web.field=KATMED_CONFIG_NEXT_DUE_HHMM;
    strcpy(web.preview_token,"invalid");
    const unsigned before_bad_token=writes;
    config_execute(&runtime,&web,&web_reply);
    assert(web_reply.status==KATMED_CONFIG_STALE && writes==before_bad_token);
    web.operation=KATMED_CONFIG_PREVIEW_TIME;
    config_execute(&runtime,&web,&web_reply);
    assert(web_reply.status==KATMED_CONFIG_OK);
    strcpy(web.preview_token,web_reply.preview.preview_token);
    web.operation=KATMED_CONFIG_SAVE;
    ClockSample manual_now=clock_sample(runtime.boot_domain);
    ManualTimePreview preview;
    assert(app_preview_local_time(&manual_now,14,30,&preview)==APP_OK);
    config_execute(&runtime,&web,&web_reply);
    assert(web_reply.status==KATMED_CONFIG_OK &&
           web_reply.snapshot.next_due_state==KATMED_DUE_ACTIVE);
    assert(runtime.state.start_reason==START_MANUAL &&
           runtime.state.deadline.regular_utc.ms==preview.regular_utc.ms &&
           runtime.store.record.history.deadline.regular_utc.ms==preview.regular_utc.ms);
    const uint8_t pending_saved=runtime.store.record.pending_count;
    const EventId confirmation_saved=runtime.state.last_confirmation_id;
    initialize_runtime(); /* Reopen/decode the actual manual-time history. */
    assert(runtime.store.record.history.start_reason==START_MANUAL &&
           runtime.store.record.manual_intent.pending &&
           runtime.store.record.history.deadline.regular_utc.ms==preview.regular_utc.ms &&
           runtime.store.record.pending_count==pending_saved &&
           runtime.store.record.last_confirmation.id.sequence==confirmation_saved.sequence);
    web=(KatmedConfigRequest){.operation=KATMED_CONFIG_GET};
    config_execute(&runtime,&web,&web_reply);
    assert(web_reply.status==KATMED_CONFIG_OK &&
           web_reply.snapshot.next_due_state==KATMED_DUE_PAUSED_BOOT &&
           strcmp(web_reply.snapshot.next_due_hhmm,"14:30")==0);
    runtime.mesh_started=true;
    fake_mesh_connected=true;
    katmed_time_init(&runtime.time,runtime.boot_domain);
    const int64_t earlier=(preview.effective_utc.ms<preview.regular_utc.ms ?
        preview.effective_utc.ms:preview.regular_utc.ms)-600000;
    assert(katmed_time_accept_utc(&runtime.time,(uint64_t)(fake_microseconds/1000),
                                  earlier,CLOCK_SYNCHRONIZED));
    ClockSample restore_now=clock_sample(runtime.boot_domain);
    assert(apply_time_sample(&runtime,&restore_now));
    /* Feed two authenticated Boot snapshots through the same Core/Store
     * entry used by the Mesh adapter, one on each side of local dismissal. */
    AppState peer_boot={0};
    ClockSample peer_captured={1000,99,restore_now.utc_ms-1000,true,CLOCK_SYNCHRONIZED};
    assert(app_init(&peer_boot,&runtime.state.settings,&peer_captured,
                    (EventId){99,5,1},75,runtime.state.catalog_id)==APP_OK);
    StateSnapshot peer_snapshot={0};
    assert(app_make_snapshot(&peer_boot,&peer_captured,&peer_snapshot)==APP_OK);
    AppEvent peer_event={0};
    peer_event.kind=EVENT_ADOPT_SNAPSHOT;
    peer_event.id=(EventId){99,5,2};
    peer_event.sender=99;
    peer_event.round=runtime.state.round;
    peer_event.parent_revision=runtime.state.revision;
    peer_event.occurred_at=restore_now;
    peer_event.coordinator_accepted=true;
    peer_event.value.snapshot=&peer_snapshot;
    const StoreRecord before_peer_boot=runtime.store.record;
    const unsigned before_peer_writes=writes;
    const unsigned before_peer_notifications=fake_mesh_notifications;
    AppEffects peer_effects={0};
    AppResult peer_core=APP_INVALID;
    assert(store_apply_event(&runtime.store,&runtime.state,&peer_event,&restore_now,
                             false,&peer_effects,&peer_core)==STORE_OK && peer_core==APP_OK);
    assert(runtime.state.alarm_active && runtime.state.start_reason==START_BOOT &&
           !runtime.state.has_last_confirmation &&
           memcmp(&runtime.store.record,&before_peer_boot,sizeof(before_peer_boot))==0 &&
           writes==before_peer_writes &&
           fake_mesh_notifications==before_peer_notifications);
    restore_manual_if_ready(&runtime,&restore_now);
    assert(runtime.state.alarm_active && runtime.store.record.manual_intent.pending);
    fake_microseconds+=1000000;
    assert(submit_ui(&runtime,&dismiss)==UI_SUBMIT_DISMISSED);
    restore_now=clock_sample(runtime.boot_domain);
    peer_captured.monotonic_ms+=1000;
    peer_captured.utc_ms+=1000;
    assert(app_make_snapshot(&peer_boot,&peer_captured,&peer_snapshot)==APP_OK);
    peer_event.id.sequence=3;
    peer_event.round=runtime.state.round;
    peer_event.parent_revision=runtime.state.revision;
    peer_event.occurred_at=restore_now;
    assert(store_apply_event(&runtime.store,&runtime.state,&peer_event,&restore_now,
                             false,&peer_effects,&peer_core)==STORE_OK && peer_core==APP_OK);
    assert(!runtime.state.alarm_active && runtime.state.start_reason==START_BOOT &&
           !runtime.state.has_last_confirmation &&
           !peer_effects.alarm_started && !peer_effects.persistence_required &&
           !peer_effects.broadcast_required &&
           memcmp(&runtime.store.record,&before_peer_boot,sizeof(before_peer_boot))==0 &&
           writes==before_peer_writes &&
           fake_mesh_notifications==before_peer_notifications);
    assert(submit_ui(&runtime,&confirm)==UI_SUBMIT_STALE &&
           writes==before_peer_writes &&
           runtime.store.record.manual_intent.pending);
    restore_manual_if_ready(&runtime,&restore_now);
    assert(runtime.state.start_reason==START_MANUAL &&
           runtime.state.deadline.regular_utc.ms==preview.regular_utc.ms &&
           runtime.store.record.manual_intent.pending);
    uint8_t saved_before_expiry[KATMED_STORE_BLOB_MAX];
    const size_t saved_before_expiry_length=committed_length;
    memcpy(saved_before_expiry,committed,committed_length);
    initialize_runtime();
    runtime.mesh_started=true;
    katmed_time_init(&runtime.time,runtime.boot_domain);
    assert(katmed_time_accept_utc(&runtime.time,(uint64_t)(fake_microseconds/1000),
                                  earlier,CLOCK_SYNCHRONIZED));
    ClockSample rejected_now=clock_sample(runtime.boot_domain);
    assert(apply_time_sample(&runtime,&rejected_now));
    assert(runtime.state.alarm_active && runtime.store.record.manual_intent.pending);
    fake_microseconds+=1000000;
    assert(submit_ui(&runtime,&dismiss)==UI_SUBMIT_DISMISSED);
    fake_mesh_result=MESH_REJECTED;
    rejected_now=clock_sample(runtime.boot_domain);
    restore_manual_if_ready(&runtime,&rejected_now);
    assert(runtime.manual_restore_attempted &&
           runtime.manual_restore_status==KATMED_RESTORE_CONFLICT &&
           !runtime.store.record.manual_intent.pending);
    web=(KatmedConfigRequest){.operation=KATMED_CONFIG_GET};
    config_execute(&runtime,&web,&web_reply);
    assert(web_reply.status==KATMED_CONFIG_OK &&
           web_reply.snapshot.next_due_state!=KATMED_DUE_PAUSED_BOOT &&
           web_reply.snapshot.restore_status==KATMED_RESTORE_CONFLICT);
    initialize_runtime();
    assert(!runtime.store.record.manual_intent.pending); /* Durable rejection. */
    memcpy(committed,saved_before_expiry,saved_before_expiry_length);
    committed_length=saved_before_expiry_length;
    initialize_runtime();
    runtime.mesh_started=true;
    katmed_time_init(&runtime.time,runtime.boot_domain);
    assert(katmed_time_accept_utc(&runtime.time,(uint64_t)(fake_microseconds/1000),
                                  earlier,CLOCK_SYNCHRONIZED));
    ClockSample delayed_now=clock_sample(runtime.boot_domain);
    assert(apply_time_sample(&runtime,&delayed_now));
    fake_mesh_coordinator=false;
    fake_mesh_connected=true;
    fake_mesh_result=MESH_PENDING;
    fake_microseconds+=1000000;
    assert(submit_ui(&runtime,&dismiss)==UI_SUBMIT_DISMISSED);
    delayed_now=clock_sample(runtime.boot_domain);
    restore_manual_if_ready(&runtime,&delayed_now);
    assert(runtime.manual_restore_waiting && runtime.shared_pending &&
           runtime.store.record.manual_intent.pending);
    mesh_shared_result(&runtime,fake_shared_event.id,MESH_SHARED_REJECTED);
    restore_manual_if_ready(&runtime,&delayed_now);
    assert(!runtime.manual_restore_waiting && !runtime.manual_restore_rejected &&
           runtime.manual_restore_status==KATMED_RESTORE_CONFLICT &&
           !runtime.store.record.manual_intent.pending);
    initialize_runtime();
    assert(!runtime.store.record.manual_intent.pending); /* Delayed rejection durable. */
    memcpy(committed,saved_before_expiry,saved_before_expiry_length);
    committed_length=saved_before_expiry_length;
    initialize_runtime();
    runtime.mesh_started=true;
    katmed_time_init(&runtime.time,runtime.boot_domain);
    assert(katmed_time_accept_utc(&runtime.time,(uint64_t)(fake_microseconds/1000),
                                  earlier,CLOCK_SYNCHRONIZED));
    ClockSample timeout_now=clock_sample(runtime.boot_domain);
    assert(apply_time_sample(&runtime,&timeout_now));
    fake_mesh_result=MESH_PENDING;
    fake_microseconds+=1000000;
    assert(submit_ui(&runtime,&dismiss)==UI_SUBMIT_DISMISSED);
    timeout_now=clock_sample(runtime.boot_domain);
    restore_manual_if_ready(&runtime,&timeout_now);
    const EventId timed_out_id=runtime.shared_id;
    const uint64_t reserved_sequence=runtime.store.record.next_sequence;
    mesh_shared_result(&runtime,timed_out_id,MESH_SHARED_TIMEOUT);
    assert(!runtime.shared_pending && runtime.manual_restore_retry &&
           !runtime.manual_restore_attempted &&
           runtime.store.record.manual_intent.pending &&
           runtime.manual_restore_status==KATMED_RESTORE_NONE);
    fake_mesh_result=MESH_UNAVAILABLE;
    restore_manual_if_ready(&runtime,&timeout_now);
    assert(runtime.manual_restore_retry && runtime.store.record.manual_intent.pending);
    fake_mesh_result=MESH_PENDING;
    restore_manual_if_ready(&runtime,&timeout_now);
    assert(runtime.shared_pending && runtime.manual_restore_waiting &&
           runtime.shared_id.sequence==timed_out_id.sequence &&
           runtime.store.record.next_sequence==reserved_sequence &&
           runtime.store.record.manual_intent.pending);
    /* Lost ACK: the coordinator state arrives durably after the timeout.
     * Main must recognize it before issuing a second request. */
    mesh_shared_result(&runtime,timed_out_id,MESH_SHARED_TIMEOUT);
    Store reopened_timeout={0};StoreRecovery timeout_recovery={0};
    const StoreBackend timeout_backend={NULL,test_read,test_write};
    uint8_t timeout_catalog[KATMED_CATALOG_BYTES]={1,2,3};
    assert(store_open(&reopened_timeout,timeout_backend,UINT64_C(0xAC276E46BC2C),
                      timeout_catalog,75,&timeout_recovery)==STORE_OK);
    assert(reopened_timeout.record.manual_intent.pending);
    AppEvent adopted=fake_shared_event;adopted.coordinator_accepted=true;
    AppEffects adopted_effects={0};AppResult adopted_result;
    assert(store_apply_event(&runtime.store,&runtime.state,&adopted,&timeout_now,
                            false,&adopted_effects,&adopted_result)==STORE_OK);
    const unsigned calls_before_adopted=fake_shared_calls;
    restore_manual_if_ready(&runtime,&timeout_now);
    assert(runtime.manual_restore_attempted && !runtime.manual_restore_retry &&
           fake_shared_calls==calls_before_adopted && runtime.state.start_reason==START_MANUAL);
    /* An unrelated or late callback cannot turn an adopted result into conflict. */
    mesh_shared_result(&runtime,timed_out_id,MESH_SHARED_REJECTED);
    restore_manual_if_ready(&runtime,&timeout_now);
    assert(!runtime.manual_restore_rejected && runtime.state.start_reason==START_MANUAL);
    initialize_runtime();
    assert(runtime.store.record.manual_intent.pending);
    /* Restore the original boot image for definitive retry rejection. */
    memcpy(committed,saved_before_expiry,saved_before_expiry_length);
    committed_length=saved_before_expiry_length;
    initialize_runtime();
    runtime.manual_restore_rejected=true;
    restore_manual_if_ready(&runtime,&timeout_now);
    assert(!runtime.store.record.manual_intent.pending &&
           runtime.manual_restore_status==KATMED_RESTORE_CONFLICT);
    initialize_runtime();
    assert(!runtime.store.record.manual_intent.pending);
    fake_mesh_coordinator=true;
    fake_mesh_result=MESH_ACCEPTED;
    memcpy(committed,saved_before_expiry,saved_before_expiry_length);
    committed_length=saved_before_expiry_length;
    initialize_runtime();
    katmed_time_init(&runtime.time,runtime.boot_domain);
    assert(katmed_time_accept_utc(&runtime.time,(uint64_t)(fake_microseconds/1000),
        preview.regular_utc.ms+600000,CLOCK_SYNCHRONIZED));
    ClockSample expired_now=clock_sample(runtime.boot_domain);
    restore_manual_if_ready(&runtime,&expired_now);
    assert(!runtime.store.record.manual_intent.pending &&
           runtime.manual_restore_status==KATMED_RESTORE_EXPIRED &&
           runtime.state.alarm_active);
    web=(KatmedConfigRequest){.operation=KATMED_CONFIG_GET};
    config_execute(&runtime,&web,&web_reply);
    assert(web_reply.status==KATMED_CONFIG_OK &&
           web_reply.snapshot.restore_status==KATMED_RESTORE_EXPIRED);

    memcpy(committed,saved_before_expiry,saved_before_expiry_length);
    committed_length=saved_before_expiry_length;
    initialize_runtime();
    katmed_time_init(&runtime.time,runtime.boot_domain);
    assert(katmed_time_accept_utc(&runtime.time,(uint64_t)(fake_microseconds/1000),
                                  earlier,CLOCK_SYNCHRONIZED));
    runtime.state.settings.revision.number++; /* Conflicting live group state. */
    ClockSample conflict_now=clock_sample(runtime.boot_domain);
    restore_manual_if_ready(&runtime,&conflict_now);
    assert(!runtime.store.record.manual_intent.pending &&
           runtime.manual_restore_status==KATMED_RESTORE_CONFLICT);
    initialize_runtime();
    runtime.mesh_started=true;
    /* This guard fixture represents an already-bound group, not the newly
     * supported fresh-unbound local-settings case. */
    runtime.store.record.group_origin=STORE_GROUP_ORIGIN_FIRST_BOUND;
    runtime.store.record.bound_group[0]=1;
    const unsigned committed_settings=writes;
    fake_mesh_connected=false;
    fake_mesh_coordinator=false; /* Disconnected follower must not self-authorize. */
    image.value.seconds=3600;
    assert(submit_ui(&runtime,&image)==UI_SUBMIT_UNAVAILABLE && writes==committed_settings);
    fake_mesh_coordinator=true;
    runtime.mesh_started=false; /* A stopped bound runtime stays blocked. */
    assert(submit_ui(&runtime,&image)==UI_SUBMIT_UNAVAILABLE && writes==committed_settings);
    runtime.mesh_started=true;
    fail_commit=true;
    const AppState stable=runtime.state;
    assert(submit_ui(&runtime,&image)==UI_SUBMIT_UNAVAILABLE);
    assert(runtime.state.settings.image_seconds==stable.settings.image_seconds &&
           runtime.state.revision.number==stable.revision.number);

    /* A synthetic persisted group identity without a clock still has only a
     * boot notice. No credential, network, or physical device is involved. */
    fail_commit=false;
    committed_length=0;
    initialize_runtime();
    runtime.store.record.group_origin=STORE_GROUP_ORIGIN_FIRST_BOUND;
    runtime.store.record.bound_group[0]=1;
    LocalSettings bound_local=runtime.local;
    bound_local.clock_style=ANALOG;
    assert(store_set_local(&runtime.store,&runtime.local,&bound_local)==STORE_OK);
    initialize_runtime();
    assert(runtime.store.record.group_origin==STORE_GROUP_ORIGIN_FIRST_BOUND &&
           runtime.store.record.bound_group[0]==1 &&
           !runtime.state.clock.utc_valid && !runtime.state.has_last_confirmation);
    runtime.mesh_started=true;
    fake_mesh_connected=true;
    fake_mesh_coordinator=true;
    const StoreRecord bound_before=runtime.store.record;
    const unsigned bound_writes=writes;
    const unsigned bound_notifications=fake_mesh_notifications;
    assert(submit_ui(&runtime,&dismiss)==UI_SUBMIT_DISMISSED);
    assert(writes==bound_writes && fake_mesh_notifications==bound_notifications &&
           memcmp(&runtime.store.record,&bound_before,sizeof(bound_before))==0 &&
           runtime.store.record.pending_count==0 &&
           runtime.state.deadline.effective_monotonic_ms==0);
    /* Neither an HTTP offer nor a prepared reboot can enter the journal.
     * Only a new display token after the one-boot marker may request it. */
    memset(&runtime,0,sizeof(runtime));
    reset_mutex=xSemaphoreCreateMutexStatic(&reset_mutex_storage);
    fake_microseconds=1000000;
    char reset_token[33]={0};size_t reset_length=0;
    assert(!katmed_runtime_reset_prepare(&runtime,reset_token,sizeof(reset_token),&reset_length));
    assert(web_reset_offer(&runtime) && runtime.reset_web_offer && !reset_marker);
    assert(web_reset_status(&runtime)==KATMED_WEB_RESET_PREPARING);
    assert(katmed_runtime_reset_arm(&runtime,true) && reset_marker);
    assert(web_reset_status(&runtime)==KATMED_WEB_RESET_PREPARED);
    const uint64_t armed_at=runtime.reset_prepared_at_ms;
    assert(!reset_expired_locked(&runtime,armed_at-1)); /* Main sampled before the display armed. */
    assert(!reset_expired_locked(&runtime,armed_at+90000));
    assert(reset_expired_locked(&runtime,armed_at+90001));
    assert(katmed_runtime_reset_confirm(&runtime,"stale",5)==1 && !runtime.reset_requested);
    fail_reset_marker_cancel=true;
    assert(!katmed_runtime_reset_cancel(&runtime) && reset_marker && runtime.reset_prepared);
    fail_reset_marker_cancel=false;
    assert(katmed_runtime_reset_cancel(&runtime) && !reset_marker);
    assert(katmed_reset_idf_take_preparation(&runtime.reset_warning_ready) &&
           !runtime.reset_warning_ready);
    assert(katmed_runtime_reset_arm(&runtime,false) && reset_marker);
    memset(&runtime,0,sizeof(runtime)); /* next boot */
    assert(katmed_reset_idf_take_preparation(&runtime.reset_warning_ready) &&
           runtime.reset_warning_ready && !reset_marker);
    assert(katmed_reset_idf_take_preparation(&reset_marker) && !reset_marker);
    assert(!reset_reason_allows_warning(ESP_RST_SW));
    assert(!reset_reason_allows_warning(ESP_RST_WDT));
    assert(!reset_reason_allows_warning(ESP_RST_BROWNOUT));
    assert(!reset_reason_allows_warning(ESP_RST_UNKNOWN));
    assert(reset_reason_allows_warning(ESP_RST_EXT));
    assert(reset_reason_allows_warning(ESP_RST_POWERON));
    assert(katmed_runtime_reset_prepare(&runtime,reset_token,sizeof(reset_token),&reset_length));
    assert(reset_length==32 && !runtime.reset_requested);
    const uint64_t warning_expires=runtime.reset_confirmation.expires_ms;
    assert(!reset_expired_locked(&runtime,warning_expires));
    fake_microseconds=warning_expires*1000u+1000u;
    assert(katmed_runtime_reset_confirm(&runtime,reset_token,reset_length)==1);
    assert(reset_expired_locked(&runtime,monotonic_ms()));
    assert(reset_cancel_locked(&runtime) && !reset_marker);
    assert(web_reset_status(&runtime)==KATMED_WEB_RESET_IDLE);
    assert(!runtime.reset_requested && !runtime.reset_active);
    assert(!katmed_runtime_reset_prepare(&runtime,reset_token,sizeof(reset_token),&reset_length));
    assert(katmed_runtime_reset_arm(&runtime,false) && reset_marker);
    memset(&runtime,0,sizeof(runtime));
    assert(katmed_reset_idf_take_preparation(&runtime.reset_warning_ready) &&
           runtime.reset_warning_ready && !reset_marker);
    assert(katmed_runtime_reset_prepare(&runtime,reset_token,sizeof(reset_token),&reset_length));
    const unsigned marker_cancels=reset_marker_cancel_calls;
    fail_reset_marker_cancel=true;
    /* This is the same callback that ui_render uses to make room for a due alarm. */
    assert(katmed_runtime_reset_cancel(&runtime) && "the consumed marker cannot block closing the warning");
    assert(reset_marker_cancel_calls==marker_cancels && !runtime.reset_warning_ready && !reset_marker);
    assert(katmed_runtime_reset_confirm(&runtime,reset_token,reset_length)==1 && !runtime.reset_requested);
    fail_reset_marker_cancel=false;

    assert(katmed_runtime_reset_arm(&runtime,false) && reset_marker);
    memset(&runtime,0,sizeof(runtime));
    assert(katmed_reset_idf_take_preparation(&runtime.reset_warning_ready) &&
           runtime.reset_warning_ready && !reset_marker);
    assert(katmed_runtime_reset_prepare(&runtime,reset_token,sizeof(reset_token),&reset_length));
    assert(katmed_runtime_reset_confirm(&runtime,"stale",5)==1 && !runtime.reset_requested);
    assert(katmed_runtime_reset_confirm(&runtime,reset_token,reset_length)==0 &&
           runtime.reset_requested && !runtime.reset_warning_ready);
    assert(katmed_runtime_reset_confirm(&runtime,reset_token,reset_length)==1);
    assert(web_reset_status(&runtime)==KATMED_WEB_RESET_STOP_PENDING);
    assert(web_reset_cancel(&runtime)==KATMED_WEB_RESET_CANCEL_TOO_LATE);
    assert(runtime.reset_requested && !runtime.reset_web_close);
    runtime.reset_requested=false;runtime.reset_active=true;
    assert(web_reset_cancel(&runtime)==KATMED_WEB_RESET_CANCEL_TOO_LATE);
    assert(web_reset_status(&runtime)==KATMED_WEB_RESET_COMMITTED);
    runtime.reset_active=false;

    /* A queued close belongs to its old tile, even if local preparation
     * writes a fresh NVS marker before the main loop can close it. */
    assert(web_reset_offer(&runtime));
    assert(katmed_runtime_reset_arm(&runtime,true) && reset_marker);
    assert(web_reset_cancel(&runtime)==KATMED_WEB_RESET_CANCELLED);
    const uint64_t old_close=runtime.reset_web_close_generation;
    assert(reset_close_matches_locked(&runtime,old_close));
    assert(katmed_runtime_reset_arm(&runtime,false) && reset_marker);
    assert(!reset_close_matches_locked(&runtime,old_close));
    assert(web_reset_status(&runtime)==KATMED_WEB_RESET_PREPARED);
    assert(web_reset_cancel(&runtime)==KATMED_WEB_RESET_CANCELLED);
    assert(!reset_marker);

    assert(web_reset_offer(&runtime));
    const uint64_t rejected_epoch=runtime.reset_web_offer_epoch;
    reset_web_offer_complete(&runtime,rejected_epoch,false); /* Alarm/UI refusal. */
    assert(web_reset_status(&runtime)==KATMED_WEB_RESET_UNAVAILABLE);
    assert(!reset_marker && !runtime.reset_web_offer);
    assert(web_reset_offer(&runtime));
    reset_web_offer_complete(&runtime,rejected_epoch,false); /* stale result */
    assert(web_reset_status(&runtime)==KATMED_WEB_RESET_PREPARING);
    assert(web_reset_cancel(&runtime)==KATMED_WEB_RESET_CANCELLED);
    /* BOOT may cancel the durable preparation and then observe IO9 Low.
     * Its abandoned restart must still retire the stale display tile. */
    runtime.reset_web_close=false;
    assert(katmed_runtime_reset_arm(&runtime,false) && reset_marker);
    const unsigned boot_writes=writes, boot_notifications=fake_mesh_notifications;
    assert(boot_cancel_preparation(&runtime) && !reset_marker);
    assert(runtime.reset_web_close &&
           reset_close_matches_locked(&runtime,runtime.reset_web_close_generation));
    assert(writes==boot_writes && fake_mesh_notifications==boot_notifications);
    const uint64_t boot_close=runtime.reset_web_close_generation;
    assert(katmed_runtime_reset_arm(&runtime,false) && reset_marker);
    assert(!reset_close_matches_locked(&runtime,boot_close));
    assert(katmed_runtime_reset_cancel(&runtime) && !reset_marker);
    puts("main solo-root settings: image persistence, next-time history, follower/unstarted and commit failure OK");
    puts("physical reset runtime: offer, cancel, one-boot marker, warning, fresh one-use confirmation OK");
    puts("main submit/reboot regression passed");
    return 0;
}
