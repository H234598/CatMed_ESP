#define katmed_images_present unused_synthetic_present
#define main prior_surface_test
#include "check_ui_surface.c"
#undef main
#undef katmed_images_present
#include "check_ui_refinement_main.h"
#include "katmed_config_bridge.h"
#include "katmed_images_internal.h"
#include "katmed_font.h"
#include "src/misc/lv_text_private.h"
#include <pthread.h>
#include <stdatomic.h>
#include <errno.h>
#include <time.h>

void wifi_render_route_register(KatmedWebWifiServices services);
int wifi_render_route_get(bool authenticated, bool *profile_present);
unsigned wifi_render_snapshot_reads(void);

static pthread_mutex_t image_gate=PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t image_changed=PTHREAD_COND_INITIALIZER;
static bool image_block_next, image_inside_jpeg, image_blocked, image_release;
static uint8_t image_present_outcome, image_jpeg_outcome;

static void image_service_trace(void *context, KatmedRenderInnerPhase phase,
                                bool begin, uint8_t outcome)
{
    (void)context;
    katmed_config_render_inner(phase,begin,outcome);
    if (!begin && phase==KATMED_RENDER_INNER_IMAGE_PRESENT)
        image_present_outcome=outcome;
    if (!begin && phase==KATMED_RENDER_INNER_JPEG_DECODE)
        image_jpeg_outcome=outcome;
    if (phase==KATMED_RENDER_INNER_JPEG_DECODE) {
        assert(pthread_mutex_lock(&image_gate)==0);
        image_inside_jpeg=begin;
        assert(pthread_mutex_unlock(&image_gate)==0);
    }
}

static void *render_owner_thread(void *unused)
{
    (void)unused;
    refinement_render_owner();
    return NULL;
}
typedef struct { atomic_bool done; int status; bool profile; } WifiRouteClient;
static void *wifi_route_thread(void *context)
{
    WifiRouteClient *client=context;
    client->status=wifi_render_route_get(true,&client->profile);
    atomic_store(&client->done,true);
    return NULL;
}

static uint64_t reads;
static KatmedInteractionStatus interaction_model;
static KatmedInteractionInput interaction_inputs[32];
static unsigned interaction_input_count;
static bool interaction_capture(void *context,const KatmedInteractionInput *input,uint64_t now)
{
    (void)context;(void)now;assert(interaction_input_count<32);
    interaction_inputs[interaction_input_count++]=*input;
    if(input->kind==KATMED_INTERACTION_ENTER) {
        interaction_model.menu_entry=input->menu_entry;interaction_model.menu_open=true;
    }
    if(input->kind==KATMED_INTERACTION_DOWN) interaction_model.key_down=true;
    if(input->kind==KATMED_INTERACTION_UP || input->kind==KATMED_INTERACTION_CANCEL)
        interaction_model.key_down=false;
    if(input->kind==KATMED_INTERACTION_LEAVE) {
        interaction_model.menu_open=interaction_model.owns_token=interaction_model.key_down=false;
        interaction_model.finish_prompt=false;
    }
    return true;
}
static void interaction_project(void *context,KatmedInteractionStatus *out,uint64_t now)
{(void)context;(void)now;*out=interaction_model;}
static bool pack_read(void *context,uint32_t offset,uint8_t *out,size_t wanted,size_t *actual)
{
    assert(pthread_mutex_lock(&image_gate)==0);
    if (image_block_next && image_inside_jpeg && !image_blocked) {
        image_blocked=true;
        assert(pthread_cond_signal(&image_changed)==0);
        while (!image_release)
            assert(pthread_cond_wait(&image_changed,&image_gate)==0);
    }
    assert(pthread_mutex_unlock(&image_gate)==0);
    ++reads; FILE *file=context; *actual=0;
    if (offset>katmed_generated_catalog.pack_bytes || wanted>katmed_generated_catalog.pack_bytes-offset || fseek(file,offset,SEEK_SET)) return false;
    *actual=fread(out,1,wanted,file); return *actual==wanted;
}
static void refresh(void)
{
    ClockSample now=refinement_clock();
    ui_render(refinement_state(),refinement_local(),ui_current_view(),&now);
}
static void right_swipe(void)
{
    static uint64_t tick=10000;
    tick+=1000;
    ui_touch_sample(false,0,0,true,tick);
    ui_touch_sample(true,35,115,true,tick+50);
    ui_touch_sample(true,185,115,true,tick+150);
    ui_touch_sample(false,0,0,true,tick+250);
}
static void grid_swipe(bool vertical,bool positive)
{
    static uint64_t tick=500000;
    tick+=1000;
    int x0=vertical?120:positive?185:35;
    int x1=vertical?120:positive?35:185;
    int y0=vertical?(positive?238:1):110;
    int y1=vertical?(positive?110:130):110;
    ui_touch_sample(false,0,0,true,tick);
    ui_touch_sample(true,x0,y0,true,tick+50);
    ui_touch_sample(true,x1,y1,true,tick+150);
    ui_touch_sample(false,0,0,true,tick+250);
}
static void clock_glyphs(lv_obj_t *label,const lv_font_t *reference,unsigned numerator,unsigned denominator)
{
    const lv_font_t *font=lv_obj_get_style_text_font(label,0);
    const char *text=lv_label_get_text(label);
    lv_font_glyph_dsc_t old_glyph,new_glyph;
    for(const unsigned char *p=(const unsigned char *)text;*p;++p) {
        if(*p=='\n')continue;
        assert(*p<128);
        assert(lv_font_get_glyph_dsc(reference,&old_glyph,*p,0));
        assert(font->get_glyph_dsc(font,&new_glyph,*p,0));
        assert(lv_font_get_glyph_dsc(font,&new_glyph,*p,0));
        assert(!new_glyph.is_placeholder&&new_glyph.box_h*denominator>=old_glyph.box_h*numerator);
    }
}
static void clock_visible(lv_obj_t *label,lv_obj_t *plate,int width,int height)
{
    lv_area_t area,plate_area;
    lv_obj_get_coords(label,&area);lv_obj_get_coords(plate,&plate_area);
    assert(area.x1>=0&&area.x2<width&&area.y1>=0&&area.y2<height);
    assert(area.x1>=plate_area.x1&&area.x2<=plate_area.x2&&
           area.y1>=plate_area.y1&&area.y2<=plate_area.y2);
    lv_point_t extent;
    lv_text_get_size(&extent,lv_label_get_text(label),lv_obj_get_style_text_font(label,0),
                     0,0,10000,LV_TEXT_FLAG_NONE);
    assert(extent.x<=lv_obj_get_width(label)&&extent.y<=lv_obj_get_height(label));
}
#ifndef UI_REFINEMENT_ENTRYPOINT
#define UI_REFINEMENT_ENTRYPOINT main
#endif
int UI_REFINEMENT_ENTRYPOINT(int argc,char **argv)
{
    assert(argc==3||argc==5);
    Host host={.width=argc==5?atoi(argv[3]):240,.height=argc==5?atoi(argv[4]):240};
    host.frame=calloc((size_t)host.width*host.height,2);uint16_t *buffer=calloc((size_t)host.width*16,2);
    assert(host.frame&&buffer);lv_init();
    lv_display_t *display=lv_display_create(host.width,host.height);
    lv_display_set_color_format(display,LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(display,buffer,NULL,(uint32_t)host.width*16*2,LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(display,flush);lv_display_set_user_data(display,&host);
    katmed_images_register_lvgl_fs();FILE *pack=fopen(argv[2],"rb");assert(pack);
    KatmedStorage storage={pack,katmed_generated_catalog.pack_bytes,pack_read,NULL};
    assert(katmed_images_mount_storage(storage)==KATMED_IMAGE_OK);
    refinement_init(katmed_images_catalog_sha256(),katmed_images_count());
    UiServices services=refinement_services();ui_set_services(&services);
    katmed_i18n_select(KATMED_LANG_DE); /* Keep the German label assertions explicit. */
    if (!strcmp(argv[1],"wifi_render_service"))
        assert(refinement_image(50u%katmed_images_count())==APP_OK);
    ClockSample now=refinement_clock();
    ui_render(refinement_state(),refinement_local(),
              !strcmp(argv[1],"wifi_render_service")?BACKGROUND:SETTINGS,&now);draw();
    lv_obj_t *screen=lv_screen_active();
    if (!strcmp(argv[1],"wifi_render_service")) {
        KatmedImageTimingSample initial=katmed_images_jpeg_decode_timing();
        assert(katmed_images_last_error()==KATMED_IMAGE_OK);
        assert(initial.status==KATMED_IMAGE_OK && initial.decoded_areas>0);
        refinement_wifi_prepare();
        services.render_trace=image_service_trace;
        ui_set_services(&services);
        katmed_images_set_render_trace(image_service_trace,NULL);
        KatmedWebWifiServices wifi=refinement_wifi_services();
        wifi_render_route_register(wifi);
        assert(wifi_render_route_get(false,NULL)==401);
        assert(wifi_render_snapshot_reads()==0);
        assert(refinement_image(51u%katmed_images_count())==APP_OK);
        refinement_language_commit(KATMED_LANG_FR);
        assert(pthread_mutex_lock(&image_gate)==0);
        image_block_next=true;
        assert(pthread_mutex_unlock(&image_gate)==0);
        pthread_t owner;
        assert(pthread_create(&owner,NULL,render_owner_thread,NULL)==0);
        assert(pthread_mutex_lock(&image_gate)==0);
        struct timespec deadline;
        assert(clock_gettime(CLOCK_REALTIME,&deadline)==0);
        deadline.tv_sec+=5;
        while (!image_blocked) {
            const int result=pthread_cond_timedwait(&image_changed,&image_gate,&deadline);
            assert(result==0 || (result==ETIMEDOUT && image_blocked));
        }
        assert(image_inside_jpeg);
        assert(pthread_mutex_unlock(&image_gate)==0);
        bool profile=false;
        const int status=wifi_render_route_get(true,&profile);
        fprintf(stderr,"render_wifi_status=%d profile_present=%u jpeg_open=%u\n",
                status,(unsigned)profile,(unsigned)image_inside_jpeg);
        assert(status==200 && profile && "real authenticated WiFi GET must finish during valid JPEG work");
#ifdef KATMED_WEB_WIFI_RENDER_SNAPSHOT
        assert(wifi_render_snapshot_reads()==1);
#endif
        assert(pthread_mutex_lock(&image_gate)==0);
        image_release=true;
        assert(pthread_cond_signal(&image_changed)==0);
        assert(pthread_mutex_unlock(&image_gate)==0);
        assert(pthread_join(owner,NULL)==0);
        KatmedImageTimingSample final=katmed_images_jpeg_decode_timing();
        assert(katmed_images_last_error()==KATMED_IMAGE_OK &&
               final.status==KATMED_IMAGE_OK && final.decoded_areas>0 &&
               image_present_outcome==KATMED_IMAGE_OK &&
               image_jpeg_outcome==KATMED_IMAGE_OK);
        assert(refinement_state()->image_id==51u%katmed_images_count());
        draw();
        assert(katmed_i18n_selected()==KATMED_LANG_FR);
        grid_swipe(false,true);
        assert(ui_current_view()==SETTINGS && find_label(screen,"Paramètres"));
        WifiRouteClient outside={0};
        pthread_t client;
        assert(pthread_create(&client,NULL,wifi_route_thread,&outside)==0);
        while (!atomic_load(&outside.done)) {
            refinement_poll_owner();
            const struct timespec pause={0,1000000};
            nanosleep(&pause,NULL);
        }
        assert(pthread_join(client,NULL)==0);
        assert(outside.status==200 && outside.profile);
        refinement_wifi_snapshot_contract();
        puts("real Main/Store/Bridge/Web/UI/JPEG owner service PASS");
    }
    if (!strcmp(argv[1],"clock-menu")) {
        ui_render(refinement_state(),refinement_local(),CLOCK,&now);draw();
        grid_swipe(false,true);assert(ui_current_view()==BACKGROUND);
        grid_swipe(false,true);assert(ui_current_view()==SETTINGS);
        assert(find_label(screen,"Einstellungen"));
    }
    if (!strcmp(argv[1],"tick")) refinement_tick_contract();
    if (!strcmp(argv[1],"indices")) refinement_index_contract();
    if (!strcmp(argv[1],"random")) {
        click_label(screen,"Diashow / Abspielreienfolge");
        const uint32_t medication=refinement_state()->settings.medication_seconds;
        const int64_t deadline=refinement_state()->deadline.effective_utc.ms;
        /* Realize the image provider with the image selected by the final
         * callback. Comparing different active images also compares TLSF's
         * layout-dependent allocation slack in LVGL's retained source string.
         * Keep both live-count and payload checks strict across the following
         * 150 callbacks / 50 decodes. */
        assert(refinement_image((150u/3u)%katmed_images_count())==APP_OK);
        now=refinement_clock();
        ui_render(refinement_state(),refinement_local(),BACKGROUND,&now);draw();
        ui_render(refinement_state(),refinement_local(),SETTINGS,&now);draw();
        lv_mem_monitor_t before,after;lv_mem_monitor(&before);
        unsigned real_decodes=0;
        for(unsigned i=0;i<150;++i) {
            click_label(screen,i%3==0?"Zufall":i%3==1?"Aus":"Nach Namen");
            refresh();draw();
            assert(refinement_state()->settings.medication_seconds==medication);
            assert(refinement_state()->deadline.effective_utc.ms==deadline);
            assert(!refinement_state()->alarm_active);
            if(i%3==2) {
                const uint64_t before_selection=reads;
                assert(refinement_image((i/3+1)%katmed_images_count())==APP_OK);
                refresh();draw();
                assert(reads==before_selection && "opaque settings must not read the image pack");
                now=refinement_clock();
                ui_render(refinement_state(),refinement_local(),BACKGROUND,&now);draw();
                const KatmedImageTimingSample timing=katmed_images_jpeg_decode_timing();
                assert(reads>before_selection && timing.status==KATMED_IMAGE_OK &&
                       timing.decoded_areas>0 && katmed_images_last_error()==KATMED_IMAGE_OK);
                ++real_decodes;
                ui_render(refinement_state(),refinement_local(),SETTINGS,&now);draw();
            }
        }
        lv_mem_monitor(&after);
        assert(real_decodes==50);
        printf("original_catalog_count=%u random_callbacks=150 real_decodes=%u free_before=%zu free_after=%zu reads=%llu\n",
               katmed_images_count(),real_decodes,before.free_size,after.free_size,(unsigned long long)reads);
        printf("heap_counts before_free=%zu after_free=%zu before_used=%zu after_used=%zu\n",before.free_cnt,after.free_cnt,before.used_cnt,after.used_cnt);fflush(stdout);
        /* LVGL builtin TLSF: each free-block header consumes sizeof(size_t).
         * Equal live allocation count plus equal free payload+headers proves
         * no retained allocation, even when a new layout splits a free block. */
        assert(after.used_cnt<=before.used_cnt);
        assert(after.free_size+after.free_cnt*sizeof(size_t)>=before.free_size+before.free_cnt*sizeof(size_t));
    }
    if (!strcmp(argv[1],"save")) {
        click_label(screen,"Zeiten");
        click_label(screen,"Nächste Fälligkeit HH:MM");
        enter_keys(screen,"1111");click_label(screen,"Speichern");
        assert(refinement_state()->deadline.effective_utc.valid);
        LocalDateTime expected;
        assert(app_berlin_local_time(refinement_state()->deadline.effective_utc.ms,&expected)==APP_OK);
        assert(expected.hour==11&&expected.minute==11);
        /* Critical check: no model refresh or state replacement before Status. */
        click_label(screen,"Status");
        lv_obj_t *row=find_label_prefix(screen,"Nächster Alarm:");assert(row);
        assert(strstr(lv_label_get_text(row),"11:11")&&"first committed time must be shown before periodic refresh");
        refresh();
        row=find_label_prefix(screen,"Nächster Alarm:");assert(strstr(lv_label_get_text(row),"11:11"));
        click_label(screen,"Zurück");
        click_label(screen,"Nächste Fälligkeit HH:MM");
        enter_keys(screen,"1222");click_label(screen,"Speichern");
        click_label(screen,"Status");
        row=find_label_prefix(screen,"Nächster Alarm:");assert(strstr(lv_label_get_text(row),"12:22"));
        const AppState committed=*refinement_state();
        click_label(screen,"Zurück");click_label(screen,"Medikamente: Stunden");
        enter_keys(screen,"5");refinement_fail_commit(true);click_label(screen,"Speichern");
        assert(find_label(screen,"Speichern derzeit nicht verfügbar"));
        assert(refinement_state()->deadline.effective_utc.ms==committed.deadline.effective_utc.ms);
        assert(refinement_state()->settings.medication_seconds==committed.settings.medication_seconds);
        right_swipe();click_label(screen,"Status");
        row=find_label_prefix(screen,"Nächster Alarm:");assert(strstr(lv_label_get_text(row),"12:22"));
        refresh();
        row=find_label_prefix(screen,"Nächster Alarm:");assert(strstr(lv_label_get_text(row),"12:22"));
    }
    if (!strcmp(argv[1],"nav")) {
        lv_obj_t *menu=lv_obj_get_parent(find_label(screen,"Einstellungen"));
        lv_obj_update_layout(menu);lv_obj_scroll_to_y(menu,140,LV_ANIM_OFF);
        const int saved=lv_obj_get_scroll_y(menu);
        unsigned writes=refinement_writes();
        click_label(screen,"Zeiten");
        click_label(screen,"Bilder: Stunden");
        click_label(screen,"3");
        right_swipe();
        assert(!find_matrix_with_first_button(screen,"1")&&
               "right swipe must dismiss the Advanced editor keypad");
        assert(find_label(screen,"Bilder: Stunden"));
        right_swipe();
        menu=lv_obj_get_parent(find_label(screen,"Einstellungen"));
        assert(menu&&"submenu right swipe must return to settings");
        lv_obj_update_layout(menu);
        assert(lv_obj_get_scroll_y(menu)==saved);
        assert(refinement_writes()==writes);
        assert(!find_label(menu,"Status")&&!find_label(menu,"Zurück"));
        const char *details[]={"Medikamente: Stunden","Nächste Fälligkeit HH:MM","Uhrdesign"};
        for(unsigned i=0;i<3;++i) {
            if(i<2) click_label(screen,"Zeiten");
            click_label(screen,details[i]);right_swipe();
            if(i<2) right_swipe();
            assert(!find_matrix_with_first_button(screen,"1")&&
                   "detail right swipe must dismiss its keypad");
            menu=lv_obj_get_parent(find_label(screen,"Einstellungen"));assert(menu);
            assert(lv_obj_get_scroll_y(menu)==saved&&refinement_writes()==writes);
        }
        grid_swipe(false,false);assert(ui_current_view()==BACKGROUND);
        grid_swipe(false,true);assert(ui_current_view()==SETTINGS);
        menu=lv_obj_get_parent(find_label(screen,"Einstellungen"));assert(lv_obj_get_scroll_y(menu)==saved);
        grid_swipe(true,true);assert(ui_current_view()==UI_VIEW_STATUS);
        lv_obj_t *panel=lv_obj_get_parent(find_label(screen,"Status"));
        lv_obj_scroll_to_y(panel,80,LV_ANIM_OFF);
        for(int pos=40;pos>=0;pos-=20) {
            grid_swipe(false,false);assert(ui_current_view()==UI_VIEW_STATUS);
            panel=lv_obj_get_parent(find_label(screen,"Status"));
            if(pos)lv_obj_scroll_to_y(panel,pos,LV_ANIM_OFF);
        }
        panel=lv_obj_get_parent(find_label(screen,"Status"));assert(lv_obj_get_scroll_y(panel)==80);
        grid_swipe(true,false);assert(ui_current_view()==SETTINGS);
        menu=lv_obj_get_parent(find_label(screen,"Einstellungen"));assert(lv_obj_get_scroll_y(menu)==saved);
        services.interaction_input=interaction_capture;services.interaction_status=interaction_project;
        ui_set_services(&services);
        interaction_model=(KatmedInteractionStatus){.connected=true,.synchronized=true,
            .menu_open=true,.can_request=true,.authority_id=1,.authority_generation=1};
        click_label(screen,"Morsecode");refresh();right_swipe();
        assert(ui_current_view()==SETTINGS);
        assert(interaction_inputs[interaction_input_count-1].kind==KATMED_INTERACTION_LEAVE);
        assert(!interaction_model.menu_open);
        click_label(screen,"Morsecode");refresh();
        ui_touch_sample(false,0,0,true,700000);
        lv_obj_t *send=lv_obj_get_parent(find_label(screen,"Senden"));
        lv_obj_update_layout(send);
        interaction_model.owns_token=true;interaction_model.grant_id=11;
        refresh();draw();
        const unsigned idle_flushes=host.flush_calls;
        refresh();draw();
        assert(host.flush_calls==idle_flushes && "idle Morse screen must not flush again");
        ui_touch_sample(true,lv_obj_get_x(send)+lv_obj_get_width(send)/2,
                        lv_obj_get_y(send)+lv_obj_get_height(send)/2,true,700100);
        refresh();draw();
        assert(interaction_model.key_down&&host.frame[100*240+10]==0x867f);
        const unsigned held_flushes=host.flush_calls;
        refresh();draw();
        assert(host.flush_calls==held_flushes && "held Morse transmission must not flush again");
        puts("Morse display: idle and held transmission had zero redundant transfers");
        ui_touch_sample(false,0,0,false,700200); /* Cancel an interrupted held signal. */
        assert(interaction_inputs[interaction_input_count-1].kind==KATMED_INTERACTION_CANCEL);
        refresh();draw();assert(host.frame[100*240+10]!=0x867f);
        ui_touch_sample(false,0,0,true,700300);
        right_swipe();assert(ui_current_view()==SETTINGS);
        assert(interaction_inputs[interaction_input_count-1].kind==KATMED_INTERACTION_LEAVE);
        click_label(screen,"Morsecode");refresh();
        interaction_model.finish_prompt=true;interaction_model.prompt_id=7;
        refresh();assert(find_label(screen,"Fertig?"));right_swipe();
        assert(ui_current_view()==SETTINGS&&!find_label(screen,"Fertig?"));
        assert(!interaction_model.finish_prompt);
        click_label(screen,"Seltsam");
        ui_touch_sample(false,0,0,true,800000);
        ui_touch_sample(true,35,115,true,800050);
        ui_touch_sample(true,185,115,false,800100);
        ui_touch_sample(false,0,0,true,800200);
        assert(ui_current_view()==MORSE); /* Interrupted input is never an exit. */
        right_swipe();
        assert(ui_current_view()==SETTINGS);
        assert(lv_obj_get_scroll_y(lv_obj_get_parent(find_label(screen,"Einstellungen")))==saved);
    }
    if (!strncmp(argv[1],"scroll",6)) {
        lv_obj_t *panel;
        if (!strcmp(argv[1],"scroll-status")) {
            click_label(screen,"Status");panel=lv_obj_get_parent(find_label(screen,"Status"));
        } else panel=lv_obj_get_parent(find_label(screen,"Einstellungen"));
        lv_obj_update_layout(panel);
        lv_indev_t *indev=lv_indev_create();lv_indev_set_type(indev,LV_INDEV_TYPE_POINTER);
        lv_indev_set_display(indev,display);lv_indev_set_read_cb(indev,pointer_read);
        const uint64_t before_scroll_reads=reads;
        pointer_point=(lv_point_t){120,170};pointer_down=true;
        for(int y=170;y>=65;y-=15) {
            pointer_point.y=y;lv_tick_inc(25);lv_indev_read(indev);
        }
        const int before_reverse=lv_obj_get_scroll_y(panel);
        pointer_point.y=105;lv_tick_inc(25);lv_indev_read(indev);
        const int after_reverse=lv_obj_get_scroll_y(panel);
        pointer_down=false;lv_tick_inc(25);lv_indev_read(indev);
        const int released=lv_obj_get_scroll_y(panel);
        draw();draw();
        const int settled=lv_obj_get_scroll_y(panel);
        printf("scroll_before_reverse=%d after_reverse=%d release=%d settled=%d tail=%d\n",before_reverse,after_reverse,released,settled,abs(settled-released));fflush(stdout);
        printf("scroll_background_pack_reads=%llu\n",(unsigned long long)(reads-before_scroll_reads));fflush(stdout);
        assert(after_reverse<before_reverse&&"direction reversal must follow the finger");
        assert(abs(settled-released)<=1&&"release must not produce inertial tail");
        assert(reads==before_scroll_reads&&"opaque list must not repeatedly decode hidden background");
        lv_indev_delete(indev);
    }
    if (!strcmp(argv[1],"clock")) {
        ClockSample future=now;future.utc_ms=INT64_C(4102441140000);
        LocalSettings local=*refinement_local();
        lv_font_glyph_dsc_t old_glyph,new_glyph;
        assert(lv_font_get_glyph_dsc(&katmed_font_26,&old_glyph,'8',0)&&old_glyph.box_h==20);
        assert(lv_font_get_glyph_dsc(&katmed_font_14,&old_glyph,'8',0)&&old_glyph.box_h==10);
        const uint8_t languages[]={KATMED_LANG_DE,KATMED_LANG_EN,KATMED_LANG_FR,
                                   KATMED_LANG_AR,KATMED_LANG_ZH_HANS,KATMED_LANG_JA};
        for(int style=DIGITAL_LARGE;style<=DIGITAL_DATE;++style) {
            local.clock_style=(ClockStyle)style;
            for(unsigned i=0;i<sizeof(languages)/sizeof(languages[0]);++i) {
                katmed_i18n_select(languages[i]);
                ui_render(refinement_state(),&local,CLOCK,&future);draw();
                lv_obj_t *time=find_label(screen,host.width==172?"23:\n59":"23:59");
                assert(time);
                lv_obj_t *plate=lv_obj_get_parent(time);
                lv_obj_t *view=lv_obj_get_parent(plate);assert(view);
                lv_obj_t *date=lv_obj_get_child(plate,1);
                assert(time&&date);
                assert(strcmp(lv_label_get_text(time),host.width==172?"23:\n59":"23:59")==0);
                assert(lv_obj_get_style_text_font(time,0)==&katmed_font_68);
                clock_glyphs(time,&katmed_font_26,5,2);
                clock_visible(time,plate,host.width,host.height);
                if(style==DIGITAL_DATE) {
                    char expected[32];
                    katmed_i18n_format_date(expected,sizeof(expected),2099,12,31);
                    char actual[32];snprintf(actual,sizeof(actual),"%s",lv_label_get_text(date));
                    char *newline=strchr(actual,'\n');
                    if(host.width==172)assert(newline);
                    else assert(!newline);
                    if(newline)memmove(newline,newline+1,strlen(newline+1)+1);
                    assert(strcmp(actual,expected)==0);
                    assert(!lv_obj_is_hidden(date));
                    assert(lv_obj_get_style_text_font(date,0)==&katmed_font_30);
                    clock_glyphs(date,&katmed_font_14,2,1);
                    clock_visible(date,plate,host.width,host.height);
                    assert(lv_font_get_glyph_dsc(&katmed_font_30,&new_glyph,expected[4]=='-'?'-':'/',0));
                    assert(lv_font_get_glyph_dsc(&katmed_font_68,&new_glyph,'8',0));
                    unsigned time_height=new_glyph.box_h;
                    assert(lv_font_get_glyph_dsc(&katmed_font_30,&new_glyph,'8',0));
                    printf("clock=%dx%d style=%d lang=%u time=%s date=%s glyph8=%u date8=%u timebox=%dx%d datebox=%dx%d\n",
                           host.width,host.height,style,languages[i],lv_label_get_text(time),
                           lv_label_get_text(date),time_height,new_glyph.box_h,
                           (int)lv_obj_get_width(time),(int)lv_obj_get_height(time),
                           (int)lv_obj_get_width(date),(int)lv_obj_get_height(date));
                    ClockSample holdover=future;holdover.quality=CLOCK_HOLDOVER;
                    ui_render(refinement_state(),&local,CLOCK,&holdover);draw();
                    lv_obj_t *quality=lv_obj_get_child(plate,2);assert(quality);
                    const char *quality_expected=katmed_i18n_text("Zeit nicht synchronisiert");
                    char shaped[128];
                    if(languages[i]==KATMED_LANG_AR) {
                        lv_text_ap_proc(quality_expected,shaped);
                        quality_expected=shaped;
                    }
                    assert(strcmp(lv_label_get_text(quality),quality_expected)==0);
                    lv_area_t quality_area,plate_area;
                    lv_obj_get_coords(quality,&quality_area);lv_obj_get_coords(plate,&plate_area);
                    assert(quality_area.x1>=0&&quality_area.x2<host.width&&
                           quality_area.y1>=0&&quality_area.y2<host.height&&
                           quality_area.x1>=plate_area.x1&&quality_area.x2<=plate_area.x2&&
                           quality_area.y1>=plate_area.y1&&quality_area.y2<=plate_area.y2);
                    lv_point_t quality_extent;
                    lv_text_get_size(&quality_extent,lv_label_get_text(quality),
                                     lv_obj_get_style_text_font(quality,0),0,0,
                                     lv_obj_get_width(quality),LV_TEXT_FLAG_NONE);
                    assert(quality_extent.x<=lv_obj_get_width(quality)&&
                           quality_extent.y<=lv_obj_get_height(quality));
                    const char *quality_text=lv_label_get_text(quality);
                    uint32_t byte_offset=0;
                    unsigned nonlatin=0;
                    while(quality_text[byte_offset]) {
                        uint32_t point=lv_text_encoded_next(quality_text,&byte_offset);
                        if(point==' '||point=='\n')continue;
                        assert(lv_font_get_glyph_dsc(lv_obj_get_style_text_font(quality,0),
                                                     &new_glyph,point,0));
                        assert(!new_glyph.is_placeholder&&new_glyph.box_h>0);
                        if(point>127)++nonlatin;
                    }
                    if(languages[i]==KATMED_LANG_AR||languages[i]==KATMED_LANG_ZH_HANS||
                       languages[i]==KATMED_LANG_JA) {
                        assert(nonlatin>0);
                        uint32_t codepoint=languages[i]==KATMED_LANG_AR?0xfe8d:
                                           languages[i]==KATMED_LANG_ZH_HANS?0x65f6:0x6642;
                        assert(!katmed_font_14.get_glyph_dsc(&katmed_font_14,&new_glyph,codepoint,0));
                        assert(lv_font_get_glyph_dsc(&katmed_font_14,&new_glyph,codepoint,0));
                        assert(!new_glyph.is_placeholder&&new_glyph.box_h>0);
                        printf("fallback lang=%u U+%04x height=%u\n",languages[i],
                               (unsigned)codepoint,new_glyph.box_h);
                    }
                }
            }
        }
        katmed_i18n_select(KATMED_LANG_DE);
    }
    fclose(pack);lv_display_delete(display);lv_deinit();free(buffer);free(host.frame);
    return 0;
}
