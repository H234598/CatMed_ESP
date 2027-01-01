#define main original_surface_main
#include "check_ui_surface.c"
#undef main

static KatmedInteractionStatus interaction;
static KatmedInteractionInput inputs[128];
static unsigned input_count, consumed;
static bool fake_input(void *ctx, const KatmedInteractionInput *input, uint64_t now)
{
    (void)ctx; (void)now;
    assert(input_count < 128);
    inputs[input_count++] = *input;
    if (input->kind == KATMED_INTERACTION_ENTER) interaction.menu_entry = input->menu_entry;
    if (input->kind == KATMED_INTERACTION_DISMISS_GREETING && input->target_id == interaction.greeting_id)
        interaction.greeting_visible = false;
    if (input->kind == KATMED_INTERACTION_CONSUME_IMPULSE) {
        assert(interaction.impulse_count);
        assert(input->impulse_id == interaction.impulses[0].impulse_id);
        ++consumed;
        --interaction.impulse_count;
        memmove(interaction.impulses, interaction.impulses+1,
                interaction.impulse_count*sizeof(interaction.impulses[0]));
    }
    return true;
}
static void fake_status(void *ctx, KatmedInteractionStatus *out, uint64_t now)
{ (void)ctx; (void)now; *out = interaction; }
static void vertical(int y0, int y1, uint64_t t)
{
    ui_touch_sample(false, 0, 0, true, t);
    ui_touch_sample(true, 120, y0, true, t+10);
    ui_touch_sample(true, 120, y1, true, t+100);
    ui_touch_sample(false, 0, 0, true, t+150);
}
static void project(AppState *state, LocalSettings *local, ClockSample *clock, uint64_t at)
{ clock->monotonic_ms = at; ui_render(state, local, ui_current_view(), clock); draw(); }
static void tap(int x, int y, uint64_t at)
{
    ui_touch_sample(false, 0, 0, true, at);
    ui_touch_sample(true, x, y, true, at+10);
    ui_touch_sample(false, 0, 0, true, at+100);
}
int main(int argc, char **argv)
{
    assert(argc == 3);
    Host host = {.width = atoi(argv[1]), .height = atoi(argv[2]), .result = UI_SUBMIT_COMMITTED};
    host.frame = calloc((size_t)host.width*host.height, 2);
    size_t buffer_pixels = (size_t)(host.width == 172 ? 320 : host.width)*16u;
    uint16_t *buffer = calloc(buffer_pixels, sizeof(*buffer));
    lv_init();
    lv_display_t *display = lv_display_create(host.width, host.height);
    lv_display_set_color_format(display, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(display, buffer, NULL, buffer_pixels*sizeof(*buffer),
                           LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(display, flush);
    lv_display_set_user_data(display, &host);
    UiServices services = {.context = &host, .submit = submit,
        .interaction_input = fake_input, .interaction_status = fake_status};
    ui_set_services(&services);
    katmed_i18n_select(KATMED_LANG_DE);
    AppState state = {0};
    LocalSettings local = {.clock_style = ANALOG};
    ClockSample clock = {.domain = 1, .quality = CLOCK_UNAVAILABLE, .monotonic_ms = 1000};
    interaction = (KatmedInteractionStatus){.connected = true, .synchronized = true,
        .can_request = true, .authority_id = 9, .authority_generation = 1};
    ui_render(&state, &local, BACKGROUND, &clock);
    vertical(80, 140, 1100); /* inner vertical works on normal pages */
    assert(ui_current_view() == UI_VIEW_PLACEHOLDER);
    project(&state, &local, &clock, 1300);
    assert(find_label(lv_screen_active(), "Nur im Notfall. Drücken kostet!"));
    tap(host.width/2, host.height/2, 1400);
    assert(host.submit_calls==1 && host.last_request.kind==UI_REQUEST_EMERGENCY);
    int emergency_calls=host.submit_calls;
    // Duplicate release, long hold, movement and direct LVGL clicks are not new emergency taps.
    ui_touch_sample(false,0,0,true,1510);
    click_label(lv_screen_active(),"Alarm");
    ui_touch_sample(true,host.width/2,host.height/2,true,1520);
    ui_touch_sample(false,0,0,true,2220);
    ui_touch_sample(true,host.width/2,host.height/2,true,2230);
    ui_touch_sample(true,host.width/2+30,host.height/2,true,2280);
    ui_touch_sample(false,0,0,true,2290);
    assert(host.submit_calls==emergency_calls);
    ui_render(&state, &local, SETTINGS, &clock);
    vertical(80, 140, 1600); /* inner list scroll cannot change page */
    assert(ui_current_view() == SETTINGS);
    vertical(10, 80, 1800);
    assert(ui_current_view() == UI_VIEW_PLACEHOLDER);
    ui_render(&state, &local, SETTINGS, &clock);
    click_label(lv_screen_active(), "Morsecode");
    project(&state, &local, &clock, 2000);
    ui_touch_sample(false, 0, 0, true, 2010); /* consume menu opening release */
    lv_obj_t *send = lv_obj_get_parent(find_label(lv_screen_active(), "Senden"));
    int diameter = lv_obj_get_width(send), x = lv_obj_get_x(send), y = lv_obj_get_y(send);
    int edge = host.height/10; if (edge < 16) edge = 16; if (edge > 32) edge = 32;
    assert(y >= edge && y+diameter <= host.height-edge);
    if (host.width == 240 && host.height == 240) {
        int cx = x+diameter/2-120, cy = y+diameter/2-120;
        assert(sqrt((double)(cx*cx+cy*cy))+diameter/2 <= 120);
    }
    unsigned before = input_count;
    tap(x+diameter/2, y+diameter/2, 2100);
    assert(input_count == before+2);
    assert(inputs[before].kind == KATMED_INTERACTION_DOWN);
    assert(inputs[before+1].kind == KATMED_INTERACTION_UP);
    assert(inputs[before].contact_id == inputs[before+1].contact_id);
    tap(x+diameter/2, y+diameter/2, 2300);
    assert(inputs[before+2].contact_id != inputs[before].contact_id);
    assert(!ui_lvgl_touch_allowed(true, x+diameter/2, y+diameter/2, true, 2400));
    ui_lvgl_touch_allowed(false, 0, 0, true, 2410);
    /* A held underlying contact cannot dismiss a newly appearing greeting. */
    ui_touch_sample(true, host.width/2, 80, true, 2500);
    interaction.greeting_visible = true; interaction.greeting_id = 7;
    interaction.greeting_until_ms = 5000;
    project(&state, &local, &clock, 2550);
    before = input_count;
    ui_touch_sample(false, 0, 0, true, 2600);
    assert(input_count == before);
    assert(!ui_lvgl_touch_allowed(true, host.width/2, 10, true, 2650));
    ui_lvgl_touch_allowed(false, 0, 0, true, 2660);
    /* Even a queued Down older than the new overlay cannot acknowledge it. */
    before = input_count;
    ui_touch_sample(true, host.width/2, host.height/2, true, 2540);
    ui_touch_sample(false, 0, 0, true, 2690);
    assert(input_count == before);
    tap(host.width/2, host.height/2, 2700);
    assert(inputs[input_count-1].kind == KATMED_INTERACTION_DISMISS_GREETING);
    project(&state, &local, &clock, 2850);
    /* A greeting above Seltsam consumes its tap without the local exit. */
    ui_render(&state, &local, SETTINGS, &clock);
    click_label(lv_screen_active(), "Seltsam");
    project(&state, &local, &clock, 2870);
    ui_touch_sample(false, 0, 0, true, 2880);
    interaction.greeting_visible = true; interaction.greeting_id = 8;
    interaction.greeting_until_ms = 5000;
    project(&state, &local, &clock, 2890);
    tap(host.width/2, host.height/2, 2900);
    assert(ui_current_view() == MORSE);
    project(&state, &local, &clock, 3010);
    ui_touch_sample(true, host.width/2, host.height/2, true, 3020);
    assert(ui_current_view() == MORSE);
    ui_touch_sample(false, 0, 0, true, 3060);
    assert(ui_current_view() == BACKGROUND);
    /* Expiry consumes a held modal contact; it never turns into a swipe. */
    interaction.greeting_visible = true; interaction.greeting_id = 9;
    interaction.greeting_until_ms = 3200;
    project(&state, &local, &clock, 3100);
    ui_touch_sample(true, host.width/2, 10, true, 3110);
    project(&state, &local, &clock, 3210);
    ui_touch_sample(true, host.width/2, 80, true, 3220);
    ui_touch_sample(false, 0, 0, true, 3240);
    assert(ui_current_view() == BACKGROUND);
    interaction.greeting_visible = false;
    /* Four completed impulses survive a single 0/500ms projection gap. */
    ui_render(&state, &local, BACKGROUND, &clock);
    interaction.grant_id = 4;
    interaction.impulse_count = 4;
    for (unsigned n = 0; n < 4; ++n)
        interaction.impulses[n] = (KatmedInteractionImpulse){.grant_id = 4,
            .impulse_id = n+1, .duration_ms = 180, .valid_until_ms = 10000};
    for (unsigned n = 0; n < 4; ++n) {
        uint64_t at = 3300+n*250;
        project(&state, &local, &clock, at);
        assert(host.frame[host.width*(host.height/2)+host.width/2] == 0xffff);
        project(&state, &local, &clock, at+180);
        assert(host.frame[host.width*(host.height/2)+host.width/2] != 0xffff);
    }
    assert(consumed == 4);
    assert(ui_current_view() == BACKGROUND);
    interaction.impulse_count = 1;
    interaction.grant_id = 5;
    interaction.impulses[0] = (KatmedInteractionImpulse){.grant_id = 5,
        .impulse_id = 99, .duration_ms = 180, .valid_until_ms = 10000};
    project(&state, &local, &clock, 4400);
    assert(host.frame[host.width*(host.height/2)+host.width/2] == 0xffff);
    ++interaction.authority_generation;
    project(&state, &local, &clock, 4450);
    assert(host.frame[host.width*(host.height/2)+host.width/2] != 0xffff);
    /* Losing synchronization without disconnecting must end local replay. */
    interaction.impulse_count = 1;
    interaction.grant_id = 6;
    interaction.impulses[0] = (KatmedInteractionImpulse){.grant_id = 6,
        .impulse_id = 100, .duration_ms = 2300, .valid_until_ms = 7200};
    project(&state, &local, &clock, 4460);
    assert(host.frame[host.width*(host.height/2)+host.width/2] == 0xffff);
    const unsigned consumed_before_loss = consumed;
    interaction.synchronized = false;
    project(&state, &local, &clock, 4500);
    assert(host.frame[host.width*(host.height/2)+host.width/2] != 0xffff);
    interaction.impulse_count = 1;
    interaction.impulses[0].impulse_id = 101;
    project(&state, &local, &clock, 4510);
    assert(host.frame[host.width*(host.height/2)+host.width/2] != 0xffff);
    assert(consumed == consumed_before_loss);
    interaction.impulse_count = 0;
    interaction.synchronized = true;
    project(&state, &local, &clock, 4520);
    assert(host.frame[host.width*(host.height/2)+host.width/2] != 0xffff);
    /* The coordinator's grant change invalidates replay, even while synchronized. */
    interaction.grant_id = 7;
    interaction.impulse_count = 1;
    interaction.impulses[0] = (KatmedInteractionImpulse){.grant_id = 7,
        .impulse_id = 1, .duration_ms = 2300, .valid_until_ms = 7200};
    project(&state, &local, &clock, 4530);
    assert(host.frame[host.width*(host.height/2)+host.width/2] == 0xffff);
    interaction.grant_id = 0;
    project(&state, &local, &clock, 4550);
    assert(host.frame[host.width*(host.height/2)+host.width/2] != 0xffff);

    interaction.grant_id = 8;
    interaction.impulse_count = 1;
    interaction.impulses[0] = (KatmedInteractionImpulse){.grant_id = 8,
        .impulse_id = 1, .duration_ms = 2300, .valid_until_ms = 7200};
    project(&state, &local, &clock, 4560);
    assert(host.frame[host.width*(host.height/2)+host.width/2] == 0xffff);
    const unsigned consumed_before_grant_change = consumed;
    interaction.grant_id = 9;
    interaction.impulse_count = 1;
    interaction.impulses[0] = (KatmedInteractionImpulse){.grant_id = 9,
        .impulse_id = 1, .duration_ms = 180, .valid_until_ms = 7200};
    project(&state, &local, &clock, 4600);
    assert(consumed == consumed_before_grant_change + 1);
    assert(host.frame[host.width*(host.height/2)+host.width/2] == 0xffff);
    project(&state, &local, &clock, 4780);
    assert(host.frame[host.width*(host.height/2)+host.width/2] != 0xffff);
    /* A gap separates impulses of one grant, but must not delay a new sender. */
    const unsigned consumed_before_gap = consumed;
    interaction.impulse_count = 1;
    interaction.impulses[0].impulse_id = 2;
    project(&state, &local, &clock, 4790);
    assert(consumed == consumed_before_gap);
    assert(host.frame[host.width*(host.height/2)+host.width/2] != 0xffff);
    interaction.grant_id = 10;
    interaction.impulses[0] = (KatmedInteractionImpulse){.grant_id = 10,
        .impulse_id = 1, .duration_ms = 180, .valid_until_ms = 7200};
    project(&state, &local, &clock, 4800);
    assert(consumed == consumed_before_gap + 1);
    assert(host.frame[host.width*(host.height/2)+host.width/2] == 0xffff);
    project(&state, &local, &clock, 4980);
    assert(host.frame[host.width*(host.height/2)+host.width/2] != 0xffff);
    /* A newer live pulse may arrive before a delayed replay has finished. */
    interaction.grant_id = 11;
    interaction.impulse_count = 1;
    interaction.impulses[0] = (KatmedInteractionImpulse){.grant_id = 11,
        .impulse_id = 1, .duration_ms = 180, .valid_until_ms = 7200};
    project(&state, &local, &clock, 4981);
    assert(host.frame[host.width*(host.height/2)+host.width/2] == 0xffff);
    interaction.impulse_id = 2;
    interaction.receive_white = true;
    interaction.receive_until_ms = 5740;
    project(&state, &local, &clock, 4990);
    assert(host.frame[host.width*(host.height/2)+host.width/2] == 0xffff);
    interaction.receive_white = false;
    project(&state, &local, &clock, 4995);
    assert(host.frame[host.width*(host.height/2)+host.width/2] != 0xffff);
    /* Reception is visible on every other normal page, preserves its view. */
    UiView views[] = {CLOCK, SETTINGS, UI_VIEW_STATUS, UI_VIEW_PLACEHOLDER};
    for (unsigned n = 0; n < 4; ++n) {
        interaction.receive_white = true; interaction.receive_until_ms = 20000;
        ui_render(&state, &local, views[n], &clock); draw();
        assert(ui_current_view() == views[n]);
        assert(host.frame[host.width*(host.height/2)+host.width/2] == 0xffff);
        interaction.receive_white = false;
        project(&state, &local, &clock, 5000+n*100);
    }
    interaction.receive_white = true;
    ui_render(&state, &local, BACKGROUND, &clock); draw();
    const size_t top_pixel = host.width*5 + host.width/2;
    assert(host.frame[top_pixel] == 0xffff);
    interaction.greeting_visible = true;
    interaction.greeting_id = 10;
    interaction.greeting_until_ms = 7000;
    project(&state, &local, &clock, 5350);
    assert(host.frame[top_pixel] != 0xffff);
    const unsigned overlapping_flushes = host.flush_calls;
    project(&state, &local, &clock, 5380);
    assert(host.flush_calls == overlapping_flushes &&
           "steady reception behind a greeting must not cause another transfer");
    tap(host.width/2, host.height/2, 5390);
    project(&state, &local, &clock, 5500);
    assert(!interaction.greeting_visible && host.frame[top_pixel] == 0xffff);
    interaction.receive_white = false;
    ui_render(&state, &local, SETTINGS, &clock);
    click_label(lv_screen_active(), "Morsecode");
    project(&state, &local, &clock, 5600);
    ui_touch_sample(false, 0, 0, true, 5610);
    send = lv_obj_get_parent(find_label(lv_screen_active(), "Senden"));
    x = lv_obj_get_x(send); y = lv_obj_get_y(send); diameter = lv_obj_get_width(send);
    ui_touch_sample(true, x+diameter/2, y+diameter/2, true, 5700);
    state.alarm_active = true;
    state.round.origin = (EventId){1,1,1}; state.round.ordinal = 1;
    interaction.receive_white = true; interaction.receive_until_ms = 20000;
    project(&state, &local, &clock, 6000);
    assert(ui_current_view() == ALARM);
    assert(host.frame[host.width*5+host.width/2] != 0xffff);
    assert(host.submit_calls == emergency_calls);
    assert(inputs[input_count-1].kind == KATMED_INTERACTION_CANCEL);
    ui_touch_sample(false, 0, 0, true, 6050);
    assert(host.submit_calls == emergency_calls); /* pre-alarm Down cannot confirm */
    state.alarm_active = false;
    project(&state, &local, &clock, 6100);
    assert(ui_current_view() == UI_VIEW_INTERACTION);
    before = input_count;
    ui_touch_sample(false, 0, 0, true, 6110);
    assert(input_count == before); /* return does not resume an old transmission */
    vertical(10, 80, 6200);
    assert(ui_current_view()==UI_VIEW_PLACEHOLDER);
    vertical(80, 10, 6400);
    assert(ui_current_view()==SETTINGS); /* logical menu column survives alarm */
    interaction.overflow=true;
    project(&state, &local, &clock, 6600);
    lv_obj_t *loss=find_label(lv_screen_active(), "Impulse: Speicher voll");
    assert(loss && !lv_obj_is_hidden(loss));
    /* Local sender colour is gated by real grant/key state, not just Down. */
    interaction.overflow = interaction.receive_white = false;
    interaction.can_request = true;
    clock.monotonic_ms = 10000;
    ui_render(&state, &local, SETTINGS, &clock);
    click_label(lv_screen_active(), "Morsecode");
    project(&state, &local, &clock, 10010);
    ui_touch_sample(false, 0, 0, true, 10020);
    send = lv_obj_get_parent(find_label(lv_screen_active(), "Senden"));
    x = lv_obj_get_x(send); y = lv_obj_get_y(send); diameter = lv_obj_get_width(send);
    uint16_t normal = host.frame[12*host.width+host.width/2];
    uint16_t blue = lv_color_to_u16(lv_color_hex(0x87cefa));
    uint16_t button_normal = host.frame[(y+3*diameter/4)*host.width+x+diameter/2];
    for (unsigned n=0; n<2; ++n) {
        uint64_t at=10100+n*200;
        ui_touch_sample(true, x+diameter/2, y+diameter/2, true, at);
        if (!n) {
            project(&state, &local, &clock, at+10);
            assert(host.frame[12*host.width+host.width/2] == normal); /* waiting grant */
            interaction.owns_token = true; interaction.grant_id = 123;
            project(&state, &local, &clock, at+20);
            assert(host.frame[12*host.width+host.width/2] == normal); /* not yet key_down */
        }
        interaction.key_down = true;
        if (!n) {
            ++interaction.menu_entry;
            project(&state, &local, &clock, at+30);
            assert(host.frame[12*host.width+host.width/2] == normal); /* stale menu grant */
            --interaction.menu_entry;
        }
        project(&state, &local, &clock, at+40);
        assert(host.frame[12*host.width+host.width/2] == blue);
        assert(host.frame[(y+diameter/2)*host.width+x+diameter+4] == blue);
        assert(host.frame[(y+3*diameter/4)*host.width+x+diameter/2] == button_normal);
        ui_touch_sample(false, 0, 0, true, at+100); draw();
        assert(host.frame[12*host.width+host.width/2] == normal); /* no new snapshot */
        project(&state, &local, &clock, at+110);
        assert(host.frame[12*host.width+host.width/2] == normal); /* stale key_down */
    }
    ui_touch_sample(true, x+diameter/2, y+diameter/2, true, 10600);
    project(&state, &local, &clock, 10620);
    assert(host.frame[12*host.width+host.width/2] == blue);
    interaction.owns_token = interaction.key_down = interaction.can_request = false;
    interaction.mode = KATMED_INTERACTION_REMOTE;
    project(&state, &local, &clock, 10640);
    assert(host.frame[12*host.width+host.width/2] == normal); /* token loss */
    ui_touch_sample(false, 0, 0, true, 10660);
    before=input_count; tap(x+diameter/2, y+diameter/2, 10700);
    assert(input_count == before); /* another sender blocks the button */
    interaction.owns_token = interaction.key_down = interaction.can_request = true;
    project(&state, &local, &clock, 10820);
    ui_touch_sample(true, x+diameter/2, y+diameter/2, true, 10840);
    project(&state, &local, &clock, 10860);
    assert(host.frame[12*host.width+host.width/2] == blue);
    ui_touch_sample(false, 0, 0, false, 10880); draw();
    assert(host.frame[12*host.width+host.width/2] == normal); /* cancel */
    ui_touch_sample(false, 0, 0, true, 10900);
    ui_touch_sample(true, x+diameter/2, y+diameter/2, true, 10910);
    project(&state, &local, &clock, 10920);
    assert(host.frame[12*host.width+host.width/2] == blue);
    state.alarm_active = true; ++state.round.ordinal;
    project(&state, &local, &clock, 10940);
    assert(ui_current_view() == ALARM);
    assert(host.frame[12*host.width+host.width/2] != blue);
    ui_touch_sample(false, 0, 0, true, 10960);
    assert(host.submit_calls == emergency_calls);
    state.alarm_active = false;
    project(&state, &local, &clock, 10980);
    assert(ui_current_view() == UI_VIEW_INTERACTION);
    assert(host.frame[12*host.width+host.width/2] == normal);
    ui_touch_sample(false, 0, 0, true, 11000);
    vertical(10, 80, 11100);
    project(&state, &local, &clock, 11300);
    assert(ui_current_view() == UI_VIEW_PLACEHOLDER);
    assert(host.frame[12*host.width+host.width/2] != blue); /* exit */
    if (host.width == 172 && host.height == 320) {
        /* A C6 rebuild must cancel the old sender once and consume its held touch. */
        interaction.mode = KATMED_INTERACTION_OWNER;
        interaction.connected = interaction.synchronized = true;
        interaction.can_request = interaction.owns_token = interaction.key_down = true;
        interaction.grant_id = 388;
        ui_render(&state, &local, SETTINGS, &clock);
        click_label(lv_screen_active(), "Morsecode");
        project(&state, &local, &clock, 11700);
        assert(ui_current_view() == UI_VIEW_INTERACTION);
        ui_touch_sample(false, 0, 0, true, 11710); /* consume menu opening release */
        send = lv_obj_get_parent(find_label(lv_screen_active(), "Senden"));
        int old_x = lv_obj_get_x(send) + lv_obj_get_width(send)/2;
        int old_y = lv_obj_get_y(send) + lv_obj_get_height(send)/2;
        assert(old_x > 0 && old_x < host.width && old_y > 0 && old_y < host.height);
        before = input_count;
        ui_touch_sample(true, old_x, old_y, true, 11800);
        assert(input_count == before+1);
        assert(inputs[before].kind == KATMED_INTERACTION_DOWN);
        assert(inputs[before].contact_id != 0 && inputs[before].grant_id == 388);
        assert(inputs[before].menu_entry == interaction.menu_entry);

        /* Follow Main's C6 preparation, Board rotation and visible render path. */
        assert(ui_prepare_display_rebuild());
        lv_display_set_rotation(display, LV_DISPLAY_ROTATION_90);
        local.orientation = ORIENTATION_90;
        host.width = lv_display_get_horizontal_resolution(display);
        host.height = lv_display_get_vertical_resolution(display);
        assert(host.width == 320 && host.height == 172);
        project(&state, &local, &clock, 12810);
        assert(ui_current_view() == UI_VIEW_INTERACTION);
        assert(input_count == before+2);
        assert(inputs[before+1].kind == KATMED_INTERACTION_CANCEL);
        assert(inputs[before+1].contact_id == inputs[before].contact_id);
        assert(inputs[before+1].grant_id == inputs[before].grant_id);

        send = lv_obj_get_parent(find_label(lv_screen_active(), "Senden"));
        assert(send && !lv_obj_is_hidden(send));
        int new_x = lv_obj_get_x(send) + lv_obj_get_width(send)/2;
        int new_y = lv_obj_get_y(send) + lv_obj_get_height(send)/2;
        assert(new_x > 0 && new_x < host.width && new_y > 0 && new_y < host.height);
        ui_touch_sample(true, new_x, new_y, true, 12820);
        ui_touch_sample(true, new_x+1, new_y+1, true, 12830);
        assert(input_count == before+2);
        ui_touch_sample(false, 0, 0, true, 12840);
        assert(input_count == before+2);
        tap(new_x, new_y, 12900);
        assert(input_count == before+4);
        assert(inputs[before+2].kind == KATMED_INTERACTION_DOWN);
        assert(inputs[before+3].kind == KATMED_INTERACTION_UP);
        assert(inputs[before+2].contact_id != inputs[before].contact_id);
        assert(inputs[before+3].contact_id == inputs[before+2].contact_id);
        assert(inputs[before+2].grant_id == 388 && inputs[before+3].grant_id == 388);
    }
    lv_display_delete(display); lv_deinit(); free(buffer); free(host.frame);
    return 0;
}
