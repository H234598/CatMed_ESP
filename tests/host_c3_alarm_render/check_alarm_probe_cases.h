/* Runs once per process because the production measurement is one-shot. */
#include <stdlib.h>

enum { PROBE_TEST_PHASE = 2500 };

static void expect_probe(const char *step, lvgl_c3_alarm_probe_state_t state,
                         bool phase_valid, bool sample_valid)
{
    lvgl_c3_alarm_probe_result_t result;
    assert(lvgl_port_c3_alarm_probe_snapshot(&result));
    if (result.state != state || result.phase_valid != phase_valid ||
        result.sample_valid != sample_valid ||
        result.completion_valid != (state == LVGL_C3_ALARM_PROBE_COMPLETED)) {
        fprintf(stderr, "%s: state=%d (expected %d), phase=%d, sample=%d, completion=%d\n",
                step, result.state, state, result.phase_valid,
                result.sample_valid, result.completion_valid);
        exit(EXIT_FAILURE);
    }
    if (phase_valid) assert(result.phase_permyriad == PROBE_TEST_PHASE);
    if (sample_valid) assert(result.pixel_class == LVGL_C3_ALARM_PIXEL_OUTSIDE_FILL_HULL);
}

static void start_flush(int y, int selected)
{
    assert(!display.flushing && io.pending == 0);
    mode = selected;
    start_y = y;
    rows = selected == SPLIT_OK ? 80 : 8;
    display.flushing = 1;
    const lv_area_t area = {0, y, display.width - 1, y + rows - 1};
    lvgl_port_flush_callback(&display, &area, pixels);
}

static void finish_flush(void)
{
    assert(display.flushing && io.pending == (mode == SPLIT_OK ? 2 : 1));
    const int ready = display.ready;
    io.pending = 0;
    assert(!lvgl_port_flush_io_ready_callback(&io, NULL, &display));
    assert(display.ready == ready + 1 && !display.flushing);
}

static void inject_completion(struct Display *drv, struct Io *handle)
{
    /* No matching transfer was retired by the fake IO. Still exercise the
     * real port callback, which forwards this event before releasing LVGL. */
    unexpected_ready = true;
    assert(!lvgl_port_flush_io_ready_callback(handle, NULL, drv));
    unexpected_ready = false;
}

#include "check_alarm_probe_v2_cases.h"

int main(int argc, char **argv)
{
    assert(argc == 2);
    const char *scenario = argv[1];
    struct Io wrong_io = {0};
    struct Display wrong_display = {0};
    context.disp_type = LVGL_PORT_DISP_TYPE_OTHER;
    context.io_handle = &io;
    context.panel_handle = &panel;
    context.flags.spi_flush_recovery = 1;
    display.driver_data = &context;
    display.width = display.height = 240;

    if (!strncmp(scenario, "v2-", 3)) {
        check_v2_probe(scenario + 3);
        return 0;
    }

    /* Black RGB565 pixels against a white intended fill, with the probe point
     * (5, 90) covered by a flush starting at row 88. */
    lvgl_port_c3_alarm_probe_render_step(&display, true, PROBE_TEST_PHASE, 0xffff);
    expect_probe("armed", LVGL_C3_ALARM_PROBE_ARMED, true, false);
    if (!strcmp(scenario, "second-render")) {
        lvgl_port_c3_alarm_probe_render_step(&display, true, 7500, 0xffff);
        expect_probe(scenario, LVGL_C3_ALARM_PROBE_UNKNOWN, false, false);
    } else if (!strcmp(scenario, "early-sample")) {
        start_flush(88, EARLY);
        expect_probe(scenario, LVGL_C3_ALARM_PROBE_UNKNOWN, true, true);
    } else if (!strcmp(scenario, "rejected-sample")) {
        start_flush(88, REJECT);
        assert(display.ready == 1 && io.drains == 1);
        expect_probe(scenario, LVGL_C3_ALARM_PROBE_UNKNOWN, true, true);
    } else {
        start_flush(88, DEFERRED);
        expect_probe("sample queued", LVGL_C3_ALARM_PROBE_PENDING, true, true);
        if (!strcmp(scenario, "wrong-sample-io")) {
            inject_completion(&display, &wrong_io);
            expect_probe(scenario, LVGL_C3_ALARM_PROBE_UNKNOWN, true, true);
        } else if (!strcmp(scenario, "overlap-sample")) {
            lvgl_port_c3_alarm_probe_before_draw(&display, &io, 0, 0, 240, 8,
                                                pixels, false, true);
            finish_flush();
            expect_probe(scenario, LVGL_C3_ALARM_PROBE_UNKNOWN, true, true);
        } else {
            finish_flush();
            expect_probe("sample completed", LVGL_C3_ALARM_PROBE_COMPLETED, true, true);
            if (!strcmp(scenario, "successor")) {
                start_flush(0, DEFERRED);
                finish_flush();
                expect_probe("first regular successor", LVGL_C3_ALARM_PROBE_COMPLETED, true, true);
                start_flush(88, SPLIT_OK);
                finish_flush();
                expect_probe("split successor covering the probe point",
                             LVGL_C3_ALARM_PROBE_COMPLETED, true, true);
            } else if (!strcmp(scenario, "duplicate-sample")) {
                inject_completion(&display, &io);
                expect_probe(scenario, LVGL_C3_ALARM_PROBE_UNKNOWN, true, true);
            } else if (!strcmp(scenario, "removed-display")) {
                lvgl_port_c3_alarm_probe_display_removed(&display);
                expect_probe(scenario, LVGL_C3_ALARM_PROBE_UNKNOWN, false, true);
            } else if (!strcmp(scenario, "early-successor")) {
                start_flush(0, EARLY);
                expect_probe(scenario, LVGL_C3_ALARM_PROBE_UNKNOWN, true, true);
            } else if (!strcmp(scenario, "rejected-successor") ||
                       !strcmp(scenario, "recover-successor")) {
                start_flush(0, REJECT);
                assert(display.ready == 2 && io.drains == 1);
                expect_probe("no callback for rejected successor",
                             LVGL_C3_ALARM_PROBE_COMPLETED, true, true);
                if (!strcmp(scenario, "recover-successor")) {
                    start_flush(0, DEFERRED);
                    finish_flush();
                    expect_probe(scenario, LVGL_C3_ALARM_PROBE_COMPLETED, true, true);
                } else {
                    inject_completion(&display, &io);
                    expect_probe(scenario, LVGL_C3_ALARM_PROBE_UNKNOWN, true, true);
                }
            } else {
                start_flush(0, DEFERRED);
                if (!strcmp(scenario, "wrong-successor-io")) {
                    inject_completion(&display, &wrong_io);
                } else if (!strcmp(scenario, "wrong-successor-display")) {
                    inject_completion(&wrong_display, &io);
                } else if (!strcmp(scenario, "overlap-successor")) {
                    lvgl_port_c3_alarm_probe_before_draw(&display, &io, 0, 0, 240, 8,
                                                        pixels, false, true);
                    finish_flush();
                } else {
                    assert(!strcmp(scenario, "duplicate-successor"));
                    finish_flush();
                    expect_probe("successor completion consumed",
                                 LVGL_C3_ALARM_PROBE_COMPLETED, true, true);
                    inject_completion(&display, &io);
                }
                expect_probe(scenario, LVGL_C3_ALARM_PROBE_UNKNOWN, true, true);
            }
        }
    }
    printf("prepared_c3_alarm_probe: %s OK\n", scenario);
}
