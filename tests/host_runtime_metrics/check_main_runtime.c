#include <setjmp.h>

/* Reuse the same typed SDK, AP and Store fixture as the other Main host tests.
 * The old selectors remain linked only when their own runner calls them. */
#define KATMED_TEST_REAL_PAIRING_UI
#define main main_submit_selectors
#include "../host_store/check_main_submit.c"
#undef main

static jmp_buf stop_loop;
static unsigned ticks;
static unsigned metric_collections;
static uint64_t metric_sample_ms[3];

const UiServices *main_runtime_services(void);
unsigned main_runtime_renders(void);
void main_runtime_check_boundaries(unsigned iterations);

StoreResult store_idf_open_backend(StoreIdfNvs *nvs, StoreBackend *backend)
{
    assert(nvs && backend && committed_length == 0 && writes == 0);
    nvs->opened = true;
    *backend = (StoreBackend){NULL, test_read, test_write};
    return STORE_OK;
}

void vTaskDelay(unsigned wait)
{
    assert(wait == 25);
    if (++ticks > 801) longjmp(stop_loop, 1);
    fake_microseconds += 25000;
}

/* The collector reads physical SDK data. Its cadence and logging are real. */
void __wrap_katmed_runtime_metrics_collect(uint64_t now_ms, KatmedRuntimeMetricInput *out)
{
    assert(metric_collections < 3 && out);
    metric_sample_ms[metric_collections++] = now_ms;
    *out = (KatmedRuntimeMetricInput){.uptime_ms = now_ms};
}

static void check_display_dispatch(void)
{
    const UiServices *installed = main_runtime_services();
    assert(installed->context == &runtime && installed->submit == submit_ui_dispatch);

    // Take the queued intent without running its owner, leaving the alarm active.
    const UiRequest dismiss = {.kind = UI_REQUEST_DISMISS_BOOT};
    UiRequest queued = {0};
    uint32_t sequence = 0;
    assert(!display_mb_take(&display_mailbox, &queued, &sequence));
    assert(installed->submit(installed->context, &dismiss) == UI_SUBMIT_QUEUED);
    assert(display_mb_take(&display_mailbox, &queued, &sequence));
    assert(queued.kind == dismiss.kind && sequence != 0);
    assert(writes == 1 && runtime.store.record.pending_count == 0);
    assert(!runtime.state.has_last_confirmation && runtime.state.alarm_active);
}

int main(void)
{
    if (setjmp(stop_loop) == 0) app_main();
    assert(ticks == 802);
    assert(metric_collections == 3);
    assert(metric_sample_ms[0] == 25 && metric_sample_ms[1] == 10025 &&
           metric_sample_ms[2] == 20025);
    const unsigned render_calls = main_runtime_renders();
    assert(render_calls > 300);
    assert(writes == 1 && committed_length != 0);
    assert(runtime.store_ready && runtime.store.record.pending_count == 0);
    assert(!runtime.state.has_last_confirmation && runtime.state.alarm_active &&
           runtime.state.start_reason == START_BOOT);

    assert(setup_config_calls == 1 && runtime.setup_ap);
    assert(fake_web_policy_calls == 1 && fake_web_enabled);
    assert(fake_mesh_start_calls == 0 && !runtime.mesh_started &&
           !runtime.store.record.provision.configured);
    main_runtime_check_boundaries(801);
    assert(display_short_lock_attempts==0);
    check_display_dispatch();
    assert(runtime.store.external_group_state == names_idf_group_state);
    assert(runtime.store.external_group_state_context == &runtime.names_nvs &&
           runtime.names_nvs.nvs == &runtime.nvs);
    StoreProvision first_setup = {
        .configured = true, .network_mode = STORE_NETWORK_MESH_ONLY,
        .group = {1}, .secret = {1}
    };
    assert(store_save_setup(&runtime.store, &first_setup) == STORE_IO);
    assert(writes == 1 && !runtime.store.record.provision.configured);
    printf("main runtime: 802 ticks, samples 25/10025/20025 ms, renders=%u, one boot write, "
           "boot alarm without dose, UI mailbox PASS\n", render_calls);
    return 0;
}
