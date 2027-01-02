/* Fixed unfavorable request grids through the actual UI and partial raster.
 * Observe completed framebuffer content, never requested widget geometry. */
#define KATMED_PANEL_TRANSPORT_TEST 1
#include "check_alarm_panel_transfer.c"

int main(int argc, char **argv)
{
    (void)run_alarm_panel_test; /* Shared fixture entry is intentionally unused here. */
    const bool extra_refresh = argc == 2 && !strcmp(argv[1], "debt");
    const bool long_gap = argc == 2 && !strcmp(argv[1], "long-gap");
    const bool touch_round = argc == 2 && !strcmp(argv[1], "touch-round");
    const bool special = extra_refresh || long_gap || touch_round;
    assert(argc == 4 || special);
    const unsigned stage = special ? 3 : (unsigned)strtoul(argv[1], NULL, 10);
    const unsigned offset = special ? 0 : (unsigned)strtoul(argv[2], NULL, 10);
    const unsigned coalesce = special ? 3 : (unsigned)strtoul(argv[3], NULL, 10);
    assert(stage < 4 && offset < 50 && (coalesce == 1 || coalesce == 3));
    const uint64_t ages[] = {0, 1800000, 3600000, 7200000};
    const unsigned windows[] = {8000, 5400, 3200, 1700};
    Host host = {.width = 240, .height = 240, .result = UI_SUBMIT_COMMITTED};
    host.frame = calloc(240u * 240u, sizeof(*host.frame));
    uint16_t *first = calloc(240u * 8u, sizeof(*first));
    uint16_t *second = calloc(240u * 8u, sizeof(*second));
    assert(host.frame && first && second);
    lv_init();
    lv_display_t *display = lv_display_create(240, 240);
    lv_display_set_color_format(display, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(display, first, second, 240u * 8u * sizeof(*first),
                           LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(display, panel_flush);
    lv_display_set_user_data(display, &host);
    UiServices services = {.context = &host, .submit = submit, .connected = connected};
    ui_set_services(&services);
    ClockSample clock = {.monotonic_ms = 1000, .domain = 17,
                         .quality = CLOCK_UNAVAILABLE};
    SharedSettings settings = app_default_settings();
    const uint8_t catalog[KATMED_CATALOG_BYTES] = {1};
    AppState state = {0};
    assert(app_init(&state, &settings, &clock, (EventId){1, 17, 1},
                    1, catalog) == APP_OK);
    LocalSettings local = {.clock_style = DIGITAL_LARGE, .orientation = ORIENTATION_0};
    AppState quiet = state;
    quiet.alarm_active = false;
    ui_render(&quiet, &local, BACKGROUND, &clock);
    draw();
    uint16_t background[2][240];
    const unsigned xs[] = {18, 221};
    for (unsigned col = 0; col < 2; ++col)
        for (unsigned y = 0; y < 240; ++y)
            background[col][y] = host.frame[y * 240 + xs[col]];
    if (touch_round) {
        /* Let the owner advance to the next due round between a displayed
         * touch-down and its release. A completed settings request reads the
         * latest owner model before the main loop renders that new round. */
        const UiServices model_services = {
            .context = &host, .submit = submit, .connected = connected,
            .read_model = read_option_model,
        };
        ui_set_services(&model_services);
        assert(app_dismiss_boot_alarm(&state, &clock, NULL) == APP_OK);
        const AppEvent interval = {
            .kind = EVENT_SET_MEDICATION_INTERVAL, .id = {1, 17, 2},
            .sender = 1, .round = state.round, .parent_revision = state.revision,
            .occurred_at = clock, .coordinator_accepted = true, .value.interval_seconds = 1,
        };
        assert(app_apply_event(&state, &interval, &clock, NULL) == APP_OK);
        clock.monotonic_ms = 2000;
        assert(app_tick(&state, &clock, NULL) == APP_OK && state.alarm_active);

        option_model = state;
        option_local = local;
        option_clock = clock;
        option_clock.monotonic_ms = 2100;
        const AppEvent confirmation = {
            .kind = EVENT_CONFIRM, .id = {1, 17, 3}, .sender = 1,
            .round = state.round, .parent_revision = state.revision,
            .occurred_at = option_clock, .coordinator_accepted = true,
        };
        assert(app_apply_event(&option_model, &confirmation, &option_clock, NULL) == APP_OK);
        option_clock.monotonic_ms = 3100;
        assert(app_tick(&option_model, &option_clock, NULL) == APP_OK && option_model.alarm_active);
        assert(state.round.ordinal != option_model.round.ordinal);

        clock.monotonic_ms = 3050;
        ui_render(&state, &local, ALARM, &clock);
        draw();
        ui_touch_sample(false, 120, 120, true, 3050);
        ui_touch_sample(true, 120, 120, true, 3051);
        const UiRequest saved = {.kind = UI_REQUEST_SET_BRIGHTNESS};
        ui_deferred_result(&saved, UI_SUBMIT_COMMITTED);
        ui_render(&option_model, &local, ALARM, &option_clock);
        draw();
        ui_touch_sample(false, 120, 120, true, 3150);
        const int stale_confirms = host.store_calls;

        ui_touch_sample(true, 120, 120, true, 3200);
        ui_deferred_result(&saved, UI_SUBMIT_COMMITTED); /* Same round is still usable. */
        ui_touch_sample(false, 120, 120, true, 3300);
        const int fresh_confirms = host.store_calls - stale_confirms;
        printf("alarm_touch_round stale=%d fresh=%d\n", stale_confirms, fresh_confirms);
        lv_display_delete(display);
        lv_deinit();
        free(second);
        free(first);
        free(host.frame);
        return stale_confirms == 0 && fresh_confirms == 1 ? 0 : 1;
    }
    if (long_gap) {
        /* At 2 Hz, the second sample is in the same half of a later
         * cycle. Its larger modulo phase alone hides both endpoints. */
        const uint64_t initial_offsets[] = {7200250, 7200050};
        const unsigned first_boundary[] = {180, 0};
        bool passed = true;
        for (unsigned scenario = 0; scenario < 2; ++scenario) {
            const uint64_t origin = clock.monotonic_ms;
            assert(app_init(&state, &settings, &clock, (EventId){1, 17, 2 + scenario},
                            1, catalog) == APP_OK);
            const uint64_t first = origin + initial_offsets[scenario];
            const uint64_t requests[] = {first, first + 550, first + 575};
            unsigned coverage[3] = {0};
            for (unsigned i = 0; i < 3; ++i) {
                clock.monotonic_ms = requests[i];
                ui_render(&state, &local, ALARM, &clock);
                draw();
                for (unsigned y = 30; y < 210; ++y)
                    coverage[i] += host.frame[y * 240 + 18] != background[0][y];
            }
            printf("endpoint_long_gap order=%u first=%u next=%u following=%u\n",
                   scenario, coverage[0], coverage[1], coverage[2]);
            passed &= coverage[0] > 0 && coverage[0] < 180 &&
                      coverage[1] == first_boundary[scenario] &&
                      coverage[2] == 180 - first_boundary[scenario];
        }
        lv_display_delete(display);
        lv_deinit();
        free(second);
        free(first);
        free(host.frame);
        return passed ? 0 : 1;
    }
    if (extra_refresh) {
        const uint64_t requests[] = {7200300, 7200400, 7200650};
        for (unsigned i = 0; i < 3; ++i) {
            clock.monotonic_ms = 1000 + requests[i];
            ui_render(&state, &local, ALARM, &clock);
        }
        draw();
        unsigned coverage[3] = {0};
        for (unsigned y = 30; y < 210; ++y)
            coverage[0] += host.frame[y * 240 + 18] != background[0][y];
        const lv_area_t retry = {18, 30, 221, 209};
        lv_obj_invalidate_area(lv_screen_active(), &retry);
        draw(); /* An ordinary refresh, deliberately no new model selection. */
        for (unsigned y = 30; y < 210; ++y)
            coverage[1] += host.frame[y * 240 + 18] != background[0][y];
        clock.monotonic_ms = 1000 + 7200700;
        ui_render(&state, &local, ALARM, &clock);
        draw();
        for (unsigned y = 30; y < 210; ++y)
            coverage[2] += host.frame[y * 240 + 18] != background[0][y];
        printf("endpoint_debt full=%u extra_refresh_no_model=%u next_selected=%u\n",
               coverage[0], coverage[1], coverage[2]);
        if (coverage[0] != 180 || coverage[1] != 180 || coverage[2] != 0) return 1;
        /* Cancel open debt, then start a fresh ordinary alarm. */
        const uint64_t later[] = {7200850, 7200900, 7201150};
        for (unsigned i = 0; i < 3; ++i) {
            clock.monotonic_ms = 1000 + later[i];
            ui_render(&state, &local, ALARM, &clock);
        }
        quiet = state; quiet.alarm_active = false;
        ui_render(&quiet, &local, BACKGROUND, &clock); draw();
        assert(app_init(&state, &settings, &clock, (EventId){1, 17, 2}, 1, catalog) == APP_OK);
        ui_render(&state, &local, ALARM, &clock); draw();
        for (unsigned y = 30; y < 210; ++y) assert(host.frame[y * 240 + 18] == background[0][y]);
        /* A round change with open debt also resets it, even at same color. */
        const uint64_t origin = clock.monotonic_ms;
        for (unsigned i = 0; i < 3; ++i) {
            const unsigned steps[] = {1000, 1500, 2800};
            clock.monotonic_ms = origin + steps[i];
            ui_render(&state, &local, ALARM, &clock);
        }
        assert(app_init(&state, &settings, &clock, (EventId){1, 17, 3}, 1, catalog) == APP_OK);
        ui_render(&state, &local, ALARM, &clock); draw();
        for (unsigned y = 30; y < 210; ++y) assert(host.frame[y * 240 + 18] == background[0][y]);
        puts("endpoint_debt cancel_and_same_color_round_change PASS");
        lv_display_delete(display); lv_deinit(); free(second); free(first); free(host.frame);
        return 0;
    }
    unsigned full = 0, empty = 0, presentations = 0;
    bool first_full = false, first_empty = false;
    for (unsigned tick = 0; tick < windows[stage] / 50; ++tick) {
        clock.monotonic_ms = 1000 + ages[stage] + offset + tick * 50;
        ui_render(&state, &local, ALARM, &clock);
        if ((tick + 1) % coalesce) continue;
        draw();
        ++presentations;
        unsigned coverage[2] = {0};
        for (unsigned col = 0; col < 2; ++col) {
            for (unsigned y = 0; y < 240; ++y) {
                bool filled = host.frame[y * 240 + xs[col]] != background[col][y];
                if (y >= 30 && y < 210) coverage[col] += filled;
                else assert(!filled); /* Preserved exterior and text margins. */
            }
        }
        assert(coverage[0] == coverage[1]);
        for (unsigned col = 0; col < 2; ++col) {
            unsigned changes = 0;
            bool previous = false;
            for (unsigned y = 30; y < 210; ++y) {
                bool filled = host.frame[y * 240 + xs[col]] != background[col][y];
                changes += filled != previous;
                previous = filled;
            }
            /* Both directions are a single contiguous edge interval. */
            assert(changes <= 2);
        }
        if (coverage[0] == 180) { ++full; first_full = true; }
        if (coverage[0] == 0) { ++empty; first_empty = true; }
    }
    printf("endpoint_grid stage=%u offset=%u coalesced=%u presentations=%u full=%u empty=%u\n",
           stage, offset, coalesce, presentations, full, empty);
    lv_display_delete(display);
    lv_deinit();
    free(second); free(first); free(host.frame);
    return first_full && first_empty && full >= 2 && empty >= 2 ? 0 : 1;
}
