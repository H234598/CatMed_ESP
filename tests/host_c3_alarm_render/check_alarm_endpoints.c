/* Fixed unfavorable request grids through the actual UI and partial raster.
 * Observe completed framebuffer content, never requested widget geometry. */
#define KATMED_PANEL_TRANSPORT_TEST 1
#include "check_alarm_panel_transfer.c"

int main(int argc, char **argv)
{
    (void)run_alarm_panel_test; /* Shared fixture entry is intentionally unused here. */
    assert(argc == 4);
    const unsigned stage = (unsigned)strtoul(argv[1], NULL, 10);
    const unsigned offset = (unsigned)strtoul(argv[2], NULL, 10);
    const unsigned coalesce = (unsigned)strtoul(argv[3], NULL, 10);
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
