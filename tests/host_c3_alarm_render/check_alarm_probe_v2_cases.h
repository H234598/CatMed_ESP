/* Each selector starts in a fresh process, like the original 414 cases. */
static const lvgl_c3_alarm_probe_frame_t yellow_frame = {
    .boot_domain = 17, .monotonic_ms = 1801131, .utc_ms = 123,
    .color = LVGL_C3_ALARM_PROBE_YELLOW,
};
static const lvgl_c3_alarm_probe_frame_t red_frame = {
    .boot_domain = 17, .monotonic_ms = 3601614, .utc_ms = INT64_C(1700003601614),
    .color = LVGL_C3_ALARM_PROBE_RED, .utc_valid = true,
};

static void arm_frame(const lvgl_c3_alarm_probe_frame_t *frame)
{
    const uint16_t rgb565 = frame->color == LVGL_C3_ALARM_PROBE_RED ? 0xd000u : 0xfe00u;
    lvgl_port_c3_alarm_probe_render_frame(&display, frame, 3832u, rgb565);
}

static void expect_no_frame(lvgl_c3_alarm_probe_color_t color)
{
    lvgl_c3_alarm_probe_record_t record;
    assert(!lvgl_port_c3_alarm_probe_snapshot_v2(color, &record));
}

static lvgl_c3_alarm_probe_result_t expect_frame(const lvgl_c3_alarm_probe_frame_t *frame,
    lvgl_c3_alarm_probe_state_t state, bool phase_valid, bool sample_valid)
{
    lvgl_c3_alarm_probe_record_t record;
    assert(lvgl_port_c3_alarm_probe_snapshot_v2(frame->color, &record));
    assert(record.frame.color == frame->color);
    assert(record.frame.boot_domain == frame->boot_domain);
    assert(record.frame.monotonic_ms == frame->monotonic_ms);
    assert(record.frame.utc_valid == frame->utc_valid);
    assert(record.frame.utc_ms == (frame->utc_valid ? frame->utc_ms : 0));
    assert(record.result.state == state);
    assert(record.result.phase_valid == phase_valid);
    if (phase_valid) assert(record.result.phase_permyriad == 3832u);
    assert(record.result.sample_valid == sample_valid);
    if (sample_valid) assert(record.result.pixel_class == LVGL_C3_ALARM_PIXEL_OUTSIDE_FILL_HULL);
    assert(record.result.completion_valid == (state == LVGL_C3_ALARM_PROBE_COMPLETED));
    return record.result;
}

static void expect_legacy(lvgl_c3_alarm_probe_result_t expected)
{
    lvgl_c3_alarm_probe_result_t current;
    assert(lvgl_port_c3_alarm_probe_snapshot(&current));
    assert(current.state == expected.state && current.phase_valid == expected.phase_valid);
    assert(current.phase_permyriad == expected.phase_permyriad);
    assert(current.sample_valid == expected.sample_valid && current.pixel_class == expected.pixel_class);
    assert(current.completion_valid == expected.completion_valid);
}

static void check_v2_probe(const char *scenario)
{
    expect_no_frame(LVGL_C3_ALARM_PROBE_YELLOW);
    expect_no_frame(LVGL_C3_ALARM_PROBE_RED);
    if (!strcmp(scenario, "red-first")) {
        arm_frame(&red_frame);
        start_flush(88, DEFERRED);
        finish_flush();
        expect_legacy(expect_frame(&red_frame, LVGL_C3_ALARM_PROBE_COMPLETED, true, true));
        expect_no_frame(LVGL_C3_ALARM_PROBE_YELLOW);
    } else {
        lvgl_c3_alarm_probe_frame_t input = yellow_frame;
        arm_frame(&input);
        input = red_frame;
        input.color = LVGL_C3_ALARM_PROBE_YELLOW;
        expect_frame(&yellow_frame, LVGL_C3_ALARM_PROBE_ARMED, true, false);
        bool red_allowed = true;
        lvgl_c3_alarm_probe_state_t yellow_state = LVGL_C3_ALARM_PROBE_UNKNOWN;
        if (!strcmp(scenario, "same-boot")) {
            start_flush(88, DEFERRED);
            finish_flush();
            arm_frame(&input);
            start_flush(0, DEFERRED);
            finish_flush();
            yellow_state = LVGL_C3_ALARM_PROBE_COMPLETED;
        } else if (!strcmp(scenario, "early")) {
            start_flush(88, EARLY);
            assert(display.ready == 1);
        } else if (!strcmp(scenario, "duplicate")) {
            start_flush(88, DEFERRED);
            finish_flush();
            inject_completion(&display, &io);
            red_allowed = false;
        } else if (!strcmp(scenario, "drain")) {
            start_flush(88, REJECT_SPLIT);
            assert(io.drains == 1 && io.pending == 0 && display.ready == 1);
        } else if (!strcmp(scenario, "drain-failure")) {
            io.drain_error = 1;
            start_flush(88, DRAIN_FAIL);
            assert(io.drains == 1 && io.pending == 1 && display.ready == 0);
            red_allowed = false;
        } else {
            start_flush(88, DEFERRED);
            expect_frame(&yellow_frame, LVGL_C3_ALARM_PROBE_PENDING, true, true);
            arm_frame(&red_frame);
            expect_no_frame(LVGL_C3_ALARM_PROBE_RED);
            if (!strcmp(scenario, "missing")) {
                assert(display.flushing && io.pending == 1);
                puts("c3_probe_v2 missing PASS");
                return;
            }
            if (!strcmp(scenario, "overlap")) {
                lvgl_port_c3_alarm_probe_before_draw(&display, &io, 0, 0, 240, 8,
                                                    pixels, false, true);
                red_allowed = false;
            } else {
                struct Io foreign_io = {0};
                struct Display foreign_display = {0};
                if (!strcmp(scenario, "foreign")) {
                    inject_completion(&display, &foreign_io);
                    /* The fixture released LVGL, while the real owner is still pending. */
                    display.flushing = 1;
                } else {
                    assert(!strcmp(scenario, "foreign-display"));
                    inject_completion(&foreign_display, &io);
                }
                arm_frame(&red_frame);
                expect_no_frame(LVGL_C3_ALARM_PROBE_RED);
            }
            finish_flush();
        }
        expect_legacy(expect_frame(&yellow_frame, yellow_state, true, true));
        arm_frame(&red_frame);
        if (red_allowed) {
            expect_frame(&red_frame, LVGL_C3_ALARM_PROBE_ARMED, true, false);
            start_flush(88, DEFERRED);
            finish_flush();
            start_flush(0, DEFERRED);
            finish_flush();
            expect_frame(&red_frame, LVGL_C3_ALARM_PROBE_COMPLETED, true, true);
        } else {
            expect_no_frame(LVGL_C3_ALARM_PROBE_RED);
        }
        expect_legacy(expect_frame(&yellow_frame, yellow_state, true, true));
    }
    printf("c3_probe_v2 %s PASS\n", scenario);
}
