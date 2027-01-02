#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE 1
#endif
#include <assert.h>
#include <stdio.h>
#include <string.h>
#define KATMED_FULL_STACK 1
#define KATMED_WITH_CORE 1
#include "../../firmware/main/main.c"
static KatmedInteractionInput transient_inputs[40];
static uint64_t transient_times[40];
static unsigned transient_count;
#ifndef KATMED_REAL_INTERACTION_ADAPTER
bool katmed_mesh_interaction_input(const KatmedInteractionInput *input, uint64_t now) {
    assert(transient_count < 40);
    transient_inputs[transient_count] = *input;
    transient_times[transient_count++] = now;
    return true;
}
void katmed_mesh_interaction_status(KatmedInteractionStatus *out, uint64_t now) {
    (void)now;
    *out = (KatmedInteractionStatus){.menu_open=true, .menu_entry=7, .grant_id=11};
}
#endif
#ifdef KATMED_REAL_INTERACTION_ADAPTER
void main_engine_start(void);
bool main_engine_entered(void);
void main_engine_prepare_grant(void);
bool main_engine_received_180ms(void);
bool main_engine_closed(void);
#endif
static bool lock_fails;
static unsigned commits;
static AppState test_state;
static LocalSettings test_local;
static unsigned render_trace_begin[KATMED_RENDER_INNER_COUNT];
static unsigned render_trace_end[KATMED_RENDER_INNER_COUNT];
static bool render_trace_open[KATMED_RENDER_INNER_COUNT];
static uint8_t render_trace_lock_success;
static bool board_backlight_enabled = true;
static unsigned board_backlight_changes;
static int64_t touch_clock_us;
int64_t esp_timer_get_time(void) { return touch_clock_us; }
static uint8_t board_brightness;
static unsigned board_brightness_changes;
BoardResult board_set_backlight(bool enabled)
{
    assert(board_backlight_enabled != enabled);
    board_backlight_enabled = enabled;
    ++board_backlight_changes;
    return BOARD_OK;
}
BoardResult board_set_brightness(uint8_t percent)
{
    assert(percent >= 1 && percent <= 100);
    board_brightness = percent;
    ++board_brightness_changes;
    return BOARD_OK;
}
void katmed_config_render_inner(KatmedRenderInnerPhase phase, bool begin,
                                uint8_t outcome)
{
    assert(phase == KATMED_RENDER_INNER_LVGL_LOCK ||
           phase == KATMED_RENDER_INNER_UI_RENDER);
    if (begin) {
        assert(outcome == 0 && !render_trace_open[phase]);
        if (phase == KATMED_RENDER_INNER_UI_RENDER)
            assert(render_trace_lock_success == 1);
        render_trace_open[phase] = true;
        ++render_trace_begin[phase];
    } else {
        assert(render_trace_open[phase]);
        assert(outcome <= (phase == KATMED_RENDER_INNER_LVGL_LOCK ? 1 : 0));
        render_trace_open[phase] = false;
        ++render_trace_end[phase];
        if (phase == KATMED_RENDER_INNER_LVGL_LOCK)
            render_trace_lock_success = outcome;
    }
}
bool lvgl_port_lock(uint32_t timeout) {
    assert(timeout == (render_trace_open[KATMED_RENDER_INNER_LVGL_LOCK] ? 100u : 10u));
    return !lock_fails;
}
void lvgl_port_unlock(void) {}
static UiSubmitResult submit(void *ctx, const UiRequest *req) {
    (void)ctx;
    assert(req->kind == UI_REQUEST_CONFIRM);
    ++commits;
    return UI_SUBMIT_COMMITTED;
}
KatmedImageStatus katmed_images_present(lv_obj_t *image, lv_obj_t *fallback,
                                        uint32_t id, Orientation orientation) {
    (void)id; (void)orientation;
    lv_obj_set_hidden(image, true);
    lv_obj_set_hidden(fallback, false);
    return KATMED_IMAGE_OK;
}
static void dispatch(bool down, int x, bool valid, uint64_t ms,
                     bool fail, bool render_due) {
    touch_clock_us = (int64_t)ms * 1000;
    ClockSample clock = {.monotonic_ms = ms, .domain = 1};
    BoardTouch touch = {.down = down, .x = (int16_t)x, .y = 100,
                        .monotonic_ms = ms};
    lock_fails = fail;
    const unsigned lock_begin = render_trace_begin[KATMED_RENDER_INNER_LVGL_LOCK];
    const unsigned lock_end = render_trace_end[KATMED_RENDER_INNER_LVGL_LOCK];
    const unsigned ui_begin = render_trace_begin[KATMED_RENDER_INNER_UI_RENDER];
    assert(render_ui(&test_state, &test_local, &clock, &touch,
                     valid, render_due, NULL) == !fail);
    assert(render_trace_begin[KATMED_RENDER_INNER_LVGL_LOCK] == lock_begin + 1);
    assert(render_trace_end[KATMED_RENDER_INNER_LVGL_LOCK] == lock_end + 1);
    assert(!render_trace_open[KATMED_RENDER_INNER_LVGL_LOCK] &&
           !render_trace_open[KATMED_RENDER_INNER_UI_RENDER]);
    assert(render_trace_lock_success == (uint8_t)!fail);
    assert(render_trace_begin[KATMED_RENDER_INNER_UI_RENDER] ==
           render_trace_end[KATMED_RENDER_INNER_UI_RENDER]);
    if (fail)
        assert(render_trace_begin[KATMED_RENDER_INNER_UI_RENDER] == ui_begin);
}
static void night_clock_correction(void)
{
    /* 2026-11-27: 21:30 UTC = 22:30 CET, 13:00 UTC = 14:00 CET.
     * 2026-11-27 23:30 UTC = 2026-11-28 00:30 CET. */
    const int64_t utc_night = INT64_C(1795815000000);
    const int64_t utc_day = INT64_C(1795784400000);
    const int64_t utc_next_night = INT64_C(1795822200000);
    LocalDateTime local;
    assert(app_berlin_local_time(utc_night, &local) == APP_OK &&
           local.hour == 22 && local.minute == 30);
    assert(app_berlin_local_time(utc_day, &local) == APP_OK &&
           local.hour == 14 && local.minute == 0);
    assert(app_berlin_local_time(utc_next_night, &local) == APP_OK &&
           local.hour == 0 && local.minute == 30);

    runtime.store_ready = true;
    runtime.store.open = true;
    runtime.store.record.display = katmed_display_defaults();
    runtime.store.record.display.night_enabled = true;
    runtime.display_policy.awake = true;
    runtime.backlight_applied = true;
    runtime.brightness_applied = runtime.store.record.display.brightness;
    runtime.state.alarm_active = false;
    test_state.alarm_active = false;
    ClockSample clock = {.monotonic_ms = 1000, .domain = 1,
                         .utc_ms = utc_night, .utc_valid = true,
                         .quality = CLOCK_SYNCHRONIZED};
    ui_render(&test_state, &test_local, CLOCK, &clock);

    display_policy_step(&runtime, &clock);
    assert(!runtime.display_policy.awake && !runtime.backlight_applied);
    assert(!board_backlight_enabled && board_backlight_changes == 1);
    assert(runtime.display_policy.wake_until_ms == 0);

    /* A corrected clock must switch the physical light before any touch. */
    clock.monotonic_ms = 1020;
    clock.utc_ms = utc_day;
    display_policy_step(&runtime, &clock);
    assert(runtime.display_policy.awake && board_backlight_enabled);
    assert(board_backlight_changes == 2 && runtime.display_policy.wake_until_ms == 0);
    clock.monotonic_ms = 1040;
    clock.utc_ms = utc_night;
    display_policy_step(&runtime, &clock);
    assert(!runtime.display_policy.awake && !board_backlight_enabled);
    assert(board_backlight_changes == 3 && runtime.display_policy.wake_until_ms == 0);

    dispatch(true, 90, true, 1100, false, false);
    assert(runtime.display_policy.awake && runtime.display_policy.consume_contact);
    assert(runtime.display_policy.wake_until_ms == 901100);
    dispatch(false, 90, true, 1120, false, false);
    assert(!runtime.display_policy.consume_contact && !commits);
    clock.monotonic_ms = 1121;
    display_policy_step(&runtime, &clock);
    assert(runtime.backlight_applied && board_backlight_enabled);
    assert(board_backlight_changes == 4);

    /* UTC corrections change the local night decision, not the wake deadline. */
    clock.monotonic_ms = 2000;
    clock.utc_ms = utc_day;
    display_policy_step(&runtime, &clock);
    assert(runtime.display_policy.awake && board_backlight_enabled);
    assert(runtime.display_policy.wake_until_ms == 901100);
    clock.monotonic_ms = 3000;
    clock.utc_ms = utc_next_night;
    display_policy_step(&runtime, &clock);
    assert(runtime.display_policy.awake && board_backlight_enabled);
    assert(runtime.display_policy.wake_until_ms == 901100);

    clock.monotonic_ms = 4000;
    clock.utc_valid = false;
    clock.utc_ms = 0;
    clock.quality = CLOCK_UNAVAILABLE;
    display_policy_step(&runtime, &clock);
    assert(runtime.display_policy.awake && board_backlight_enabled);
    assert(runtime.display_policy.wake_until_ms == 901100);
    clock.monotonic_ms = 5000;
    clock.utc_ms = utc_next_night;
    clock.utc_valid = true;
    clock.quality = CLOCK_SYNCHRONIZED;
    display_policy_step(&runtime, &clock);
    assert(runtime.display_policy.awake && board_backlight_enabled);
    assert(runtime.display_policy.wake_until_ms == 901100);

    clock.monotonic_ms = 901099;
    display_policy_step(&runtime, &clock);
    assert(runtime.display_policy.awake && board_backlight_enabled);
    assert(runtime.display_policy.wake_until_ms == 901100);
    clock.monotonic_ms = 901100;
    display_policy_step(&runtime, &clock);
    assert(!runtime.display_policy.awake && !runtime.backlight_applied);
    assert(!board_backlight_enabled && board_backlight_changes == 5);
    assert(runtime.display_policy.wake_until_ms == 0);

    clock.monotonic_ms = 901200;
    clock.utc_valid = false;
    clock.utc_ms = 0;
    clock.quality = CLOCK_UNAVAILABLE;
    display_policy_step(&runtime, &clock);
    assert(runtime.display_policy.awake && board_backlight_enabled);
    assert(board_backlight_changes == 6 && runtime.display_policy.wake_until_ms == 0);
    clock.monotonic_ms = 901300;
    clock.utc_ms = utc_next_night;
    clock.utc_valid = true;
    clock.quality = CLOCK_SYNCHRONIZED;
    display_policy_step(&runtime, &clock);
    assert(!runtime.display_policy.awake && !board_backlight_enabled);
    assert(board_backlight_changes == 7 && runtime.display_policy.wake_until_ms == 0);
    clock.monotonic_ms = 901400;
    clock.utc_ms = utc_day;
    display_policy_step(&runtime, &clock);
    assert(runtime.display_policy.awake && board_backlight_enabled);
    assert(board_backlight_changes == 8 && runtime.display_policy.wake_until_ms == 0);
    assert(commits == 0);
    puts("night clock correction: Berlin visibility, 15-minute monotonic touch wake and board backlight PASS");
}
/* Only the storage medium is simulated. Store encodes and commits its record. */
static struct {
    uint8_t bytes[KATMED_STORE_BLOB_MAX];
    size_t length;
    unsigned writes;
} night_blob;

static StoreResult night_blob_read(void *context, uint8_t *out, size_t *length)
{
    (void)context;
    if (!night_blob.length) return STORE_NOT_FOUND;
    assert(*length >= night_blob.length);
    memcpy(out, night_blob.bytes, night_blob.length);
    *length = night_blob.length;
    return STORE_OK;
}

static StoreResult night_blob_write(void *context, const uint8_t *data, size_t length)
{
    (void)context;
    assert(length > 0 && length <= sizeof(night_blob.bytes));
    memcpy(night_blob.bytes, data, length);
    night_blob.length = length;
    ++night_blob.writes;
    return STORE_OK;
}

static void night_copy_display(void)
{
    const StoreBackend backend = {NULL, night_blob_read, night_blob_write};
    const uint8_t catalog[KATMED_CATALOG_BYTES] = {1};
    StoreRecovery recovery;
    assert(store_open(&runtime.store, backend, 1, catalog, 0, &recovery) == STORE_OK);
    const KatmedDisplaySettings local = {37, true, 23 * 60, 7 * 60};
    assert(store_set_display(&runtime.store, &local) == STORE_OK);
    runtime.store_ready = true;
    runtime.backlight_applied = true;
    test_state.alarm_active = false;

    /* 2026-11-27 21:30 UTC = 22:30 Berlin. The local schedule starts at 23:00. */
    ClockSample clock = {.domain = 1, .monotonic_ms = 100,
                         .utc_ms = INT64_C(1795815000000), .utc_valid = true,
                         .quality = CLOCK_SYNCHRONIZED};
    ui_render(&test_state, &test_local, CLOCK, &clock);
    display_policy_step(&runtime, &clock);
    assert(board_backlight_enabled && board_backlight_changes == 0);
    assert(board_brightness == local.brightness && board_brightness_changes == 1);

    /* The accepted copy moves 22:30 into the night window. The next step
     * must see the committed interval on the same Store used by Main. */
    const KatmedDisplaySettings first = {81, true, 22 * 60, 6 * 60};
    const unsigned writes = night_blob.writes;
    assert(store_apply_night_copy(&runtime.store, &first, (EventId){2, 1, 1}) == STORE_OK);
    assert(night_blob.writes == writes + 1 && board_backlight_enabled);
    clock.monotonic_ms = 120;
    clock.utc_ms += 20;
    display_policy_step(&runtime, &clock);
    assert(!board_backlight_enabled && board_backlight_changes == 1);
    assert(runtime.store.record.display.brightness == local.brightness);
    assert(board_brightness == local.brightness && board_brightness_changes == 1);

    dispatch(true, 90, true, 200, false, false);
    const uint64_t deadline = 900200;
    assert(runtime.display_policy.consume_contact &&
           runtime.display_policy.wake_until_ms == deadline);
    dispatch(false, 90, true, 220, false, false);
    clock.monotonic_ms = 240;
    clock.utc_ms += 120;
    display_policy_step(&runtime, &clock);
    assert(board_backlight_enabled && board_backlight_changes == 2);

    /* Both intervals include the whole remaining wake window (22:30 to 22:45). */
    const KatmedDisplaySettings second = {92, true, 21 * 60, 5 * 60};
    assert(store_apply_night_copy(&runtime.store, &second, (EventId){2, 1, 2}) == STORE_OK);
    assert(night_blob.writes == writes + 2);
    assert(runtime.store.record.display.night_enabled &&
           runtime.store.record.display.night_start == second.night_start &&
           runtime.store.record.display.night_end == second.night_end);
    clock.monotonic_ms = 260;
    clock.utc_ms += 20;
    display_policy_step(&runtime, &clock);
    assert(board_backlight_enabled && board_backlight_changes == 2);
    assert(runtime.display_policy.wake_until_ms == deadline);

    clock.utc_ms += (int64_t)(deadline - 1 - clock.monotonic_ms);
    clock.monotonic_ms = deadline - 1;
    display_policy_step(&runtime, &clock);
    assert(board_backlight_enabled && board_backlight_changes == 2);
    assert(runtime.display_policy.wake_until_ms == deadline);
    ++clock.utc_ms;
    ++clock.monotonic_ms;
    display_policy_step(&runtime, &clock);
    assert(!board_backlight_enabled && board_backlight_changes == 3);
    assert(runtime.display_policy.wake_until_ms == 0 && commits == 0);
    assert(runtime.store.record.display.brightness == local.brightness);
    assert(board_brightness == local.brightness && board_brightness_changes == 1);
    puts("night_copy_display: Store commits, next-step backlight, local brightness and original touch deadline PASS");
}

int main(int argc, char **argv) {
    assert(argc == 2);
    runtime.backlight_applied = true;
#ifdef KATMED_REAL_INTERACTION_ADAPTER
    if (strcmp(argv[1], "interaction_real_overflow") == 0) {
        main_engine_start();
        KatmedInteractionInput input={.kind=KATMED_INTERACTION_ENTER,.menu_entry=7};
        assert(interaction_submit(NULL,&input,190));
        interaction_drain(500);
        assert(main_engine_entered());
        main_engine_prepare_grant();
        input.kind=KATMED_INTERACTION_ACK_FINISHED;
        for(unsigned n=0;n<31;++n)assert(interaction_submit(NULL,&input,3150+n));
        input.kind=KATMED_INTERACTION_DOWN;input.contact_id=2;
        assert(interaction_submit(NULL,&input,3200));
        input.kind=KATMED_INTERACTION_UP;
        assert(!interaction_submit(NULL,&input,3380));
        interaction_drain(3500);
        assert(main_engine_closed());
        input.kind=KATMED_INTERACTION_DOWN;input.contact_id=3;
        assert(!interaction_submit(NULL,&input,3510));
        KatmedInteractionStatus status;
        interaction_status(NULL,&status,3525);assert(status.overflow);
        puts("interaction_real_overflow: actual engine closed; poisoned Down blocked; visible loss");
        return 0;
    }
    if (strcmp(argv[1], "interaction_real_adapter") == 0) {
        main_engine_start();
        KatmedInteractionInput input={.kind=KATMED_INTERACTION_ENTER,.menu_entry=7};
        assert(interaction_submit(NULL,&input,190));
        interaction_drain(500);
        assert(main_engine_entered());
        main_engine_prepare_grant();
        input.kind=KATMED_INTERACTION_DOWN;input.contact_id=2;
        assert(interaction_submit(NULL,&input,3200));
        input.kind=KATMED_INTERACTION_UP;
        assert(interaction_submit(NULL,&input,3380));
        interaction_drain(3500);
        assert(main_engine_received_180ms());
        puts("interaction_real_adapter: old queued ENTER accepted at current time; original 180ms delivered");
        return 0;
    }
#endif
    if (strcmp(argv[1], "interaction_overflow") == 0) {
        KatmedInteractionInput enter = {.kind=KATMED_INTERACTION_ENTER, .menu_entry=7};
        assert(interaction_submit(NULL, &enter, 10));
        for (unsigned n=0; n<30; ++n) {
            KatmedInteractionInput ack = {.kind=KATMED_INTERACTION_ACK_FINISHED, .menu_entry=7};
            assert(interaction_submit(NULL, &ack, 20+n));
        }
        KatmedInteractionInput down = {.kind=KATMED_INTERACTION_DOWN, .menu_entry=7, .contact_id=1};
        assert(interaction_submit(NULL, &down, 100));
        KatmedInteractionInput up = down; up.kind=KATMED_INTERACTION_UP;
        assert(!interaction_submit(NULL, &up, 280));
        assert(!interaction_submit(NULL, &down, 290)); /* poisoned old entry stays closed */
        interaction_drain(500);
        assert(transient_count==1);
        assert(transient_inputs[0].kind==KATMED_INTERACTION_LEAVE);
        assert(transient_inputs[0].menu_entry==7);
        KatmedInteractionStatus status;
        runtime.state.alarm_active=true;
        /* Host callbacks use the published Mesh/UI snapshot, not Runtime. */
        interaction_snapshot.alarm_active=runtime.state.alarm_active;
        interaction_status(NULL, &status, 500);
        assert(status.overflow);
        runtime.state.alarm_active=false;
        interaction_snapshot.alarm_active=runtime.state.alarm_active;
        interaction_status(NULL, &status, 500);
        assert(status.overflow); /* retained until a genuine non-alarm UI projection */
        interaction_status(NULL, &status, 500);
        assert(!status.overflow);
        enter.menu_entry=8;
        assert(interaction_submit(NULL, &enter, 510));
        interaction_drain(525);
        assert(transient_count==2 && transient_inputs[1].kind==KATMED_INTERACTION_ENTER);
        puts("interaction_overflow: lost Up closes entry; old Down discarded; visible loss; fresh entry recovers");
        return 0;
    }
    if (strcmp(argv[1], "interaction_queue") == 0) {
        const uint64_t edges[] = {10,190,210,240,260,300,330,350};
        for (unsigned n = 0; n < 8; ++n) {
            KatmedInteractionInput input = {.kind = n%2 ?
                KATMED_INTERACTION_UP : KATMED_INTERACTION_DOWN,
                .menu_entry = 7, .contact_id = n/2+1};
            assert(interaction_submit(NULL, &input, edges[n]));
        }
        assert(transient_count == 0); /* LVGL callbacks never invoke Mesh. */
        interaction_drain(500);
        assert(transient_count == 8);
        for (unsigned n = 0; n < 8; ++n) {
            assert(transient_times[n] == 500);
            assert(transient_inputs[n].contact_time_valid);
            assert(transient_inputs[n].contact_time_ms == edges[n]);
            assert(transient_inputs[n].contact_id == n/2+1);
        }
        KatmedInteractionInput down = {.kind = KATMED_INTERACTION_DOWN,
            .menu_entry = 7, .contact_id = 5};
        assert(interaction_submit(NULL, &down, 600));
        runtime.state.alarm_active = true;
        interaction_drain(625);
        assert(transient_count == 9);
        assert(transient_inputs[8].kind == KATMED_INTERACTION_ALARM);
        assert(transient_inputs[8].active);
        puts("interaction_queue: four contacts/eight edges retained; application-loop-only; alarm before old Down");
        return 0;
    }
    bool night = strcmp(argv[1],"night_wake") == 0;
    bool night_held_alarm_end = strcmp(argv[1], "night_held_alarm_end") == 0;
    bool night_clock = strcmp(argv[1], "night_clock_correction") == 0;
    bool night_copy = strcmp(argv[1], "night_copy_display") == 0;
    bool movement = strcmp(argv[1], "lost_move") == 0;
    bool round_switch = strcmp(argv[1], "round_switch") == 0;
    bool round_switch_due = strcmp(argv[1], "round_switch_due") == 0;
    assert(night || night_held_alarm_end || night_clock || night_copy ||
           movement || round_switch || round_switch_due ||
           strcmp(argv[1], "lost_error") == 0);
    lv_init();
    lv_display_t *display = lv_display_create(240, 240);
    assert(display);
    UiServices services = {.submit = submit};
    ui_set_services(&services);
    test_state.alarm_active = true;
    test_state.start_reason = START_SETTINGS;
    test_state.round.origin = (EventId){1, 1, 1};
    test_state.round.ordinal = 1;
    test_local.clock_style = DIGITAL_LARGE;
    ClockSample clock = {.domain = 1};
    ui_render(&test_state, &test_local, ALARM, &clock);
    if (night_clock || night_copy) {
        if (night_clock) night_clock_correction();
        else night_copy_display();
        lv_display_delete(display);
        lv_deinit();
        return 0;
    }
    if (night_held_alarm_end) {
        KatmedDisplaySettings settings = katmed_display_defaults();
        settings.night_enabled = true;
        assert(katmed_display_night(settings, true, 1320));
        assert(katmed_display_evaluate(&runtime.display_policy, settings, true, 1320,
                                       true, 100));
        assert(runtime.display_policy.awake && runtime.display_policy.wake_until_ms == 0);

        dispatch(false, 90, true, 100, false, true);
        dispatch(true, 90, true, 150, false, false);
        assert(runtime.display_policy.contact_down && !runtime.display_policy.consume_contact);
        assert(runtime.display_policy.wake_until_ms == 0 && commits == 0);

        test_state.alarm_active = false;
        assert(!katmed_display_evaluate(&runtime.display_policy, settings, true, 1320,
                                        false, 200));
        dispatch(true, 170, true, 250, false, true);
        assert(runtime.display_policy.contact_down && !runtime.display_policy.awake);
        assert(runtime.display_policy.wake_until_ms == 0 && commits == 0);
        dispatch(false, 170, true, 300, false, true);
        assert(!runtime.display_policy.contact_down && !runtime.display_policy.awake);
        assert(!runtime.display_policy.consume_contact);
        assert(runtime.display_policy.wake_until_ms == 0 && commits == 0);
        assert(ui_current_view() == ALARM);

        dispatch(true, 90, true, 400, false, true);
        assert(runtime.display_policy.awake && runtime.display_policy.consume_contact);
        assert(runtime.display_policy.wake_until_ms == 900400 && commits == 0);
        const UiView wake_view = ui_current_view();
        assert(wake_view == BACKGROUND);
        dispatch(true, 170, true, 450, false, false);
        assert(runtime.display_policy.consume_contact && ui_current_view() == wake_view);
        dispatch(false, 170, true, 500, false, false);
        assert(!runtime.display_policy.consume_contact && !runtime.display_policy.contact_down);
        assert(runtime.display_policy.wake_until_ms == 900400);
        assert(commits == 0 && ui_current_view() == wake_view);
        assert(!katmed_display_evaluate(&runtime.display_policy, settings, true, 1320,
                                        false, 900400));
        puts("night held alarm end: old Down/Up cannot wake, fresh Down wakes and entire contact is consumed");
        lv_display_delete(display);
        lv_deinit();
        return 0;
    }
    if(night){
        test_state.alarm_active=false;ui_render(&test_state,&test_local,CLOCK,&clock);
        const UiView before=ui_current_view();
        KatmedDisplaySettings settings=katmed_display_defaults();settings.night_enabled=true;
        assert(!katmed_display_evaluate(&runtime.display_policy,settings,true,1320,false,0));
        ui_set_display_awake(false);
        dispatch(true,90,true,100,false,false);
        assert(runtime.display_policy.awake && runtime.display_policy.wake_until_ms==900100 && !commits);
        dispatch(true,90,true,150,false,false);dispatch(false,90,true,200,false,false);
        assert(!commits && ui_current_view()==before && runtime.display_policy.wake_until_ms==900100);
        test_state.alarm_active=true;
        assert(katmed_display_evaluate(&runtime.display_policy,settings,true,1320,true,300));
        dispatch(false,90,true,300,false,true);dispatch(true,90,true,400,false,false);
        dispatch(false,90,true,500,false,false);
        assert(commits==1 && runtime.display_policy.wake_until_ms==900100);
        assert(!katmed_display_evaluate(&runtime.display_policy,settings,true,1320,false,900100));
        puts("night real Main touch dispatch: full first-contact consumption, later alarm ACK and no window renewal PASS");
        lv_display_delete(display);lv_deinit();return 0;
    }
    dispatch(false, 90, true, 0, false, false);
    dispatch(true, 90, true, 10, false, false);
    if (round_switch || round_switch_due) {
        test_state.round.ordinal = 2;
        dispatch(false, 90, true, 110, false, round_switch_due);
        assert(commits == 0);
        dispatch(true, 90, true, 200, false, false);
        dispatch(false, 90, true, 300, false, false);
        assert(commits == 1);
        if (round_switch_due) {
            /* The alarm projection already supplies this scheduled frame
             * when no touch has been handled since the projection. */
            test_state.round.ordinal = 3;
            clock.monotonic_ms = 350;
            const unsigned before = render_trace_begin[KATMED_RENDER_INNER_UI_RENDER];
            assert(render_ui(&test_state, &test_local, &clock, NULL, false, true, NULL));
            const unsigned renders = render_trace_begin[KATMED_RENDER_INNER_UI_RENDER] - before;
            printf("scheduled alarm projection without touch: %u render(s)\n", renders);
            fflush(stdout);
            assert(renders == 1 && commits == 1);
        }
        printf("%s: old_round=0 fresh_round=1\n", argv[1]);
        lv_display_delete(display);
        lv_deinit();
        return 0;
    }
    dispatch(movement, 170, movement, 50, true, false);
    dispatch(true, 90, true, 80, false, false);
    dispatch(false, 90, true, 110, false, false);
    assert(commits == 0);
    dispatch(true, 90, true, 200, false, false);
    dispatch(false, 90, true, 300, false, false);
    assert(commits == 1);
    dispatch(true, 90, true, 400, false, false);
    dispatch(false, 90, true, 500, false, false);
    assert(commits == 1);
    printf("%s: old_contact=0 fresh_contact=1 repeated_contact=1\n", argv[1]);
    lv_display_delete(display);
    lv_deinit();
    return 0;
}
