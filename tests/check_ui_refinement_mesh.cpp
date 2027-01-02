#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wreturn-type"
#define main prior_engine_main
#include "host_mesh/check_engine.cpp"
#undef main
#pragma GCC diagnostic pop
#include "katmed_image_store.h"

extern "C" void refinement_actual_tick(Store *,AppState *,const ClockSample *);
extern "C" uint32_t refinement_display_selection(void);

static std::vector<uint32_t> uploads;
static uint32_t upload_generation = 1;
static KatmedImageStatus upload_inventory_status = KATMED_IMAGE_OK;
static unsigned inventory_reads;

extern "C" uint32_t katmed_image_store_local_generation(void) { return upload_generation; }

extern "C" KatmedImageStatus katmed_image_store_local_pick(
    uint32_t current, bool random, KatmedLocalImageInventory *out)
{
    ++inventory_reads;
    if (upload_inventory_status != KATMED_IMAGE_OK) return upload_inventory_status;
    *out = {};
    for (const auto id : uploads) {
        ++out->count;
        if (!out->first || id < out->first) out->first = id;
        if (id == current) out->contains_current = true;
        else if (random ? !out->selected :
                         (id > current && (!out->selected || id < out->selected))) out->selected = id;
    }
    return KATMED_IMAGE_OK;
}

static void local_playback_test()
{
    level = 2;
    assert(!katmed_mesh_is_coordinator());
    uploads = {22, 32};
    ++upload_generation;
    refinement_actual_tick(&store, &state, &now);
    const unsigned first_read = inventory_reads;
    for (unsigned step = 0; step < 5; ++step) {
        advance_now(now.monotonic_ms + 10);
        refinement_actual_tick(&store, &state, &now);
    }
    assert(inventory_reads == first_read);
    const uint32_t shared = state.image_id;
    bool picked_upload = false;
    for (unsigned i = 0; i < 160 && !picked_upload; ++i) {
        advance_now(now.monotonic_ms + 1000);
        refinement_actual_tick(&store, &state, &now);
        picked_upload = (refinement_display_selection() & KATMED_DISPLAY_LOCAL_IMAGE) != 0;
    }
    assert(picked_upload && state.image_id == shared && state.image_due_pending);
    assert(state.image_count == KATMED_STANDARD_IMAGE_COUNT);
    state.catalog_mismatch = true;
    refinement_actual_tick(&store, &state, &now);
    assert(refinement_display_selection() == state.image_id);
    state.catalog_mismatch = false;
    for (unsigned i = 0; i < 160; ++i) {
        advance_now(now.monotonic_ms + 1000);
        refinement_actual_tick(&store, &state, &now);
        if (refinement_display_selection() & KATMED_DISPLAY_LOCAL_IMAGE) break;
    }
    assert(refinement_display_selection() & KATMED_DISPLAY_LOCAL_IMAGE);

    const uint32_t displayed = refinement_display_selection();
    const uint32_t id = displayed & ~KATMED_DISPLAY_LOCAL_IMAGE;
    uploads = {id};
    ++upload_generation;
    upload_inventory_status = KATMED_IMAGE_UNAVAILABLE;
    refinement_actual_tick(&store, &state, &now);
    const unsigned blocked = inventory_reads;
    upload_inventory_status = KATMED_IMAGE_OK;
    advance_now(now.monotonic_ms + 500);
    refinement_actual_tick(&store, &state, &now);
    assert(refinement_display_selection() == displayed && inventory_reads == blocked);

    uploads = {id == 22 ? 32u : 22u};
    ++upload_generation;
    refinement_actual_tick(&store, &state, &now);
    assert(refinement_display_selection() == shared && state.image_id == shared);
    assert(inventory_reads == blocked + 1);

    uploads.clear();
    ++upload_generation;
    refinement_actual_tick(&store, &state, &now);
    assert(refinement_display_selection() == shared && state.image_id == shared);
    assert(!state.alarm_active && !state.has_last_confirmation);
    std::puts("Local playback: active upload removal falls back while other uploads remain; shared image and alarm state unchanged");
}

static bool due_pick_retry_test()
{
    uploads = {22};
    ++upload_generation;
    refinement_actual_tick(&store, &state, &now);
    assert(state.image_count == 1 && refinement_display_selection() == 0);
    const unsigned baseline = inventory_reads;
    upload_inventory_status = KATMED_IMAGE_IO_ERROR;
    advance_now(now.monotonic_ms + uint64_t{KATMED_DEFAULT_IMAGE_SECONDS} * 1000);
    refinement_actual_tick(&store, &state, &now);
    assert(inventory_reads == baseline + 1 && refinement_display_selection() == 0);
    upload_inventory_status = KATMED_IMAGE_OK;
    advance_now(now.monotonic_ms + 50);
    refinement_actual_tick(&store, &state, &now);
    assert(inventory_reads == baseline + 1 && refinement_display_selection() == 0);
    advance_now(now.monotonic_ms + 950);
    refinement_actual_tick(&store, &state, &now);
    const bool recovered = refinement_display_selection() == (KATMED_DISPLAY_LOCAL_IMAGE | 22);
    std::printf("Due local pick: attempts=%u displayed=%u recovered=%u after 1000ms without mutation\n",
                inventory_reads - baseline, refinement_display_selection(), unsigned(recovered));
    if (!recovered) return false;
    assert(inventory_reads == baseline + 2 && state.image_id == 0);
    const uint64_t interval_ms = uint64_t{KATMED_DEFAULT_IMAGE_SECONDS} * 1000;
    advance_now(now.monotonic_ms + interval_ms);
    refinement_actual_tick(&store, &state, &now);
    assert(refinement_display_selection() == 0);
    upload_inventory_status = KATMED_IMAGE_UNAVAILABLE;
    advance_now(now.monotonic_ms + interval_ms);
    refinement_actual_tick(&store, &state, &now);
    const unsigned first_block = inventory_reads;
    advance_now(now.monotonic_ms + 1000);
    refinement_actual_tick(&store, &state, &now);
    assert(inventory_reads == first_block + 1 && refinement_display_selection() == 0);
    upload_inventory_status = KATMED_IMAGE_OK;
    state.alarm_active = true;
    advance_now(now.monotonic_ms + 2000);
    refinement_actual_tick(&store, &state, &now);
    assert(inventory_reads == first_block + 1 && refinement_display_selection() == 0);
    AppEffects effects{};
    assert(app_dismiss_boot_alarm(&state, &now, &effects) == APP_OK);
    refinement_actual_tick(&store, &state, &now);
    assert(inventory_reads == first_block + 2);
    assert(refinement_display_selection() == (KATMED_DISPLAY_LOCAL_IMAGE | 22));
    assert(!state.alarm_active && !state.has_last_confirmation);
    std::puts("Due local pick: persistent gate retries at cadence, alarm pauses retry, dismissal resumes PASS");

    advance_now(now.monotonic_ms + interval_ms);
    refinement_actual_tick(&store, &state, &now);
    assert(refinement_display_selection() == 0);
    upload_inventory_status = KATMED_IMAGE_UNAVAILABLE;
    advance_now(now.monotonic_ms + interval_ms);
    refinement_actual_tick(&store, &state, &now);
    const unsigned pending = inventory_reads;
    AppEvent off{};
    assert(store_next_event_id(&store, &off.id) == STORE_OK);
    off.kind = EVENT_SET_ROTATION_MODE;
    off.sender = off.id.device;
    off.round = state.round;
    off.parent_revision = state.revision;
    off.occurred_at = now;
    off.value.rotation = ROTATION_OFF;
    assert(katmed_mesh_submit_shared(&off, &now, &effects) == MESH_ACCEPTED);
    upload_inventory_status = KATMED_IMAGE_OK;
    advance_now(now.monotonic_ms + 2000);
    refinement_actual_tick(&store, &state, &now);
    assert(inventory_reads == pending && refinement_display_selection() == 0);
    assert(state.settings.rotation == ROTATION_OFF);
    std::puts("Due local pick: turning playback off cancels pending retry PASS");

    uploads = {22, 32};
    ++upload_generation;
    upload_inventory_status = KATMED_IMAGE_IO_ERROR;
    refinement_actual_tick(&store, &state, &now);
    assert(inventory_reads == pending + 1);
    advance_now(now.monotonic_ms + 999);
    refinement_actual_tick(&store, &state, &now);
    assert(inventory_reads == pending + 1);
    upload_inventory_status = KATMED_IMAGE_OK;
    advance_now(now.monotonic_ms + 1);
    refinement_actual_tick(&store, &state, &now);
    assert(inventory_reads == pending + 2 && refinement_display_selection() == 0);
    advance_now(now.monotonic_ms + 1000);
    refinement_actual_tick(&store, &state, &now);
    assert(inventory_reads == pending + 2);
    std::puts("Local inventory: transient directory error recovers after 1000ms without a new mutation");
    return true;
}

static bool local_only_playback_test()
{
    uploads = {32, 22};
    ++upload_generation;
    AppEffects dismissed{};
    assert(app_dismiss_boot_alarm(&state, &now, &dismissed) == APP_OK);
    refinement_actual_tick(&store, &state, &now);
    if (refinement_display_selection() != (KATMED_DISPLAY_LOCAL_IMAGE | 22)) {
        std::fprintf(stderr, "Missing factory images hid the readable uploaded image\n");
        return false;
    }
    assert(state.image_count == 0 && state.catalog_mismatch && state.image_id == 0);
    const uint64_t interval_ms = uint64_t{state.settings.image_seconds} * 1000;
    for (const uint32_t expected : {32u, 22u}) {
        advance_now(now.monotonic_ms + interval_ms);
        refinement_actual_tick(&store, &state, &now);
        assert(refinement_display_selection() == (KATMED_DISPLAY_LOCAL_IMAGE | expected));
    }
    uploads = {32};
    ++upload_generation;
    refinement_actual_tick(&store, &state, &now);
    assert(refinement_display_selection() == (KATMED_DISPLAY_LOCAL_IMAGE | 32));

    state.settings.rotation = ROTATION_RANDOM;
    refinement_actual_tick(&store, &state, &now);
    advance_now(now.monotonic_ms + interval_ms);
    refinement_actual_tick(&store, &state, &now);
    assert(refinement_display_selection() == (KATMED_DISPLAY_LOCAL_IMAGE | 32));
    uploads = {32, 54};
    ++upload_generation;
    advance_now(now.monotonic_ms + interval_ms);
    refinement_actual_tick(&store, &state, &now);
    assert(refinement_display_selection() == (KATMED_DISPLAY_LOCAL_IMAGE | 54));

    uploads.clear();
    ++upload_generation;
    refinement_actual_tick(&store, &state, &now);
    assert(refinement_display_selection() == 0 && state.image_id == 0);
    std::puts("Missing factory images: uploaded playback, wrap, and removal PASS");
    return true;
}

int main(int argc, char **argv)
{
    const bool retry = argc == 2 && !std::strcmp(argv[1], "local-pick-retry");
    const bool local_only = argc == 2 && !std::strcmp(argv[1], "local-only");
    assert(argc == 1 || retry || local_only || (argc == 2 && !std::strcmp(argv[1], "local-playback")));
    const uint32_t standard_count = local_only ? 0 : retry ? 1 : KATMED_STANDARD_IMAGE_COUNT;
    const uint8_t catalog[KATMED_CATALOG_BYTES]={1,2,3};
    StoreRecovery recovered{};StoreBackend backend{&memory,read_blob,write_blob};
    assert(store_open(&store,backend,11,catalog,standard_count,&recovered)==STORE_OK);
    for(unsigned i=0;i<16;++i)provision.group[i]=uint8_t(i+1);
    for(unsigned i=0;i<32;++i)provision.secret[i]=uint8_t(i+30);
    std::memcpy(provision.ssid,"testssid",8);provision.ssid_length=8;
    std::memcpy(provision.password,"password",8);provision.password_length=8;
    std::memcpy(provision.time_source,"pool.ntp.org",12);provision.time_source_length=12;
    provision.configured=true;store.record.provision=provision;
    std::memcpy(store.record.bound_group,provision.group,16);
    store.record.group_origin=STORE_GROUP_ORIGIN_FIRST_BOUND;
    if (local_only) recovered.shared.image_seconds = 1;
    assert(app_init(&state,&recovered.shared,&now,recovered.boot_identity,standard_count,catalog)==APP_OK);
    if (local_only) return local_only_playback_test() ? 0 : 1;
    KatmedMeshServices services{&store,&state,nullptr,shared_result,utc_received,nullptr,nullptr};
    assert(katmed_mesh_start(&provision,&services)==MESH_ACCEPTED);
    host_station_present=true;
    level=ROOT;katmed_mesh_poll(&now);
    char published_name[32]{};bool assigned=false,uncertain=true;
    katmed_mesh_device_name(published_name,sizeof(published_name),&assigned,&uncertain);
    assert(assigned&&!uncertain&&!std::strcmp(published_name,"KatmedESP-001")&&
           !std::strcmp(host_hostname,published_name));
    const unsigned before_dismiss=memory.commits;
    AppEffects dismiss_effects{};
    assert(state.start_reason==START_BOOT&&state.alarm_active);
    assert(app_dismiss_boot_alarm(&state,&now,&dismiss_effects)==APP_OK);
    assert(!state.alarm_active&&!state.has_last_confirmation&&
           !dismiss_effects.persistence_required&&!dismiss_effects.broadcast_required&&
           memory.commits==before_dismiss);
    for(AppEventKind kind:{EVENT_SET_IMAGE_INTERVAL,EVENT_SET_ROTATION_MODE}) {
        EventId id{};assert(store_next_event_id(&store,&id)==STORE_OK);
        AppEvent event{};event.kind=kind;event.id=id;event.sender=id.device;
        event.round=state.round;event.parent_revision=state.revision;event.occurred_at=now;
        if(kind==EVENT_SET_IMAGE_INTERVAL)
            event.value.interval_seconds=retry ? KATMED_DEFAULT_IMAGE_SECONDS : 1;
        if(kind==EVENT_SET_ROTATION_MODE)event.value.rotation=ROTATION_RANDOM;
        AppEffects effects{};
        assert(katmed_mesh_submit_shared(&event,&now,&effects)==MESH_ACCEPTED);
    }
    if (retry) return due_pick_retry_test() ? 0 : 1;
    if (argc == 2) {
        local_playback_test();
        return 0;
    }
    assert(katmed_mesh_is_coordinator()&&!katmed_mesh_connected());
    const auto previous=state.image_id;
    advance_now(2000);
    level=2;unsigned before=memory.commits;
    refinement_actual_tick(&store,&state,&now);
    assert(state.image_due_pending&&state.image_id==previous&&memory.commits==before);
    level=0;refinement_actual_tick(&store,&state,&now);
    assert(state.image_id==previous&&memory.commits==before);
    level=ROOT;store.record.provision.configured=false;
    refinement_actual_tick(&store,&state,&now);
    assert(state.image_id==previous&&memory.commits==before);
    store.record.provision.configured=true;store.record.provision.group[0]^=1;
    refinement_actual_tick(&store,&state,&now);
    assert(state.image_id==previous&&memory.commits==before);
    store.record.provision.group[0]^=1;store.record.provision.secret[0]^=1;
    refinement_actual_tick(&store,&state,&now);
    assert(state.image_id==previous&&memory.commits==before);
    store.record.provision.secret[0]^=1;
    for(unsigned i=0;i<150;++i) {
        auto prior=state.image_id;refinement_actual_tick(&store,&state,&now);
        if(!(state.image_id<72&&state.image_id!=prior&&!state.image_due_pending))
            std::fprintf(stderr,"tick iteration=%u pending=%d changed=%d coordinator=%d storeHealthy=%d alarm=%d count=%u mismatch=%d error=%d\n",
                i,state.image_due_pending,state.image_id!=prior,katmed_mesh_is_coordinator(),
                store_get_status(&store,nullptr,nullptr,nullptr)==STORE_OK,state.alarm_active,state.image_count,state.catalog_mismatch,(int)store.last_error);
        assert(state.image_id<72&&state.image_id!=prior&&!state.image_due_pending);
        assert(store.record.history.image_id==state.image_id);
        advance_now(now.monotonic_ms+1000);
    }
    Store durable{};StoreRecovery recovery{};
    assert(store_open(&durable,backend,11,catalog,72,&recovery)==STORE_OK);
    assert(durable.record.history.image_id==state.image_id);
    auto stable=state.image_id;memory.fail=true;
    refinement_actual_tick(&store,&state,&now);
    assert(state.image_id==stable&&state.image_due_pending);
    assert(store_get_status(&store,nullptr,nullptr,nullptr)!=STORE_OK);
    for(unsigned i=0;i<100;++i)refinement_actual_tick(&store,&state,&now);
    assert(state.image_id==stable);
    puts("actual Main/Core/Store/Mesh: solo-root150durable, follower/offline/foreign/secret and Store-failure guards passed");
}
