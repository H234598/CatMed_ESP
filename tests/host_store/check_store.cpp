#include "katmed_store.h"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>
#include <zlib.h>

namespace {
constexpr uint64_t kDevice=UINT64_C(0xAC276E46BC2C);
uint8_t catalog[KATMED_CATALOG_BYTES]{};
enum Fault { NONE, BEFORE, DURING, AFTER };
struct Fake {
    uint8_t bytes[KATMED_STORE_BLOB_MAX]{};
    size_t length=0;
    unsigned writes=0;
    Fault fault=NONE;
};
StoreResult fake_read(void *context,uint8_t *out,size_t *length) {
    Fake &f=*static_cast<Fake *>(context);
    if (!f.length) return STORE_NOT_FOUND;
    if (f.length>*length) return STORE_CORRUPT;
    std::memcpy(out,f.bytes,f.length); *length=f.length; return STORE_OK;
}
StoreResult fake_write(void *context,const uint8_t *data,size_t length) {
    Fake &f=*static_cast<Fake *>(context); ++f.writes;
    if (f.fault==BEFORE) return STORE_IO;
    if (f.fault==DURING) return STORE_COMMIT_UNKNOWN;
    assert(length<=sizeof(f.bytes));
    std::memcpy(f.bytes,data,length); f.length=length;
    if (f.fault==AFTER) return STORE_COMMIT_UNKNOWN;
    return STORE_OK;
}
StoreBackend backend(Fake &f) { return {&f,fake_read,fake_write}; }
void repair_crc(Fake &f) {
    f.bytes[6]=static_cast<uint8_t>(f.length);
    f.bytes[7]=static_cast<uint8_t>(f.length>>8);
    uint32_t crc=static_cast<uint32_t>(crc32(0,f.bytes+12,f.length-12));
    for (unsigned i=0;i<4;++i) f.bytes[8+i]=static_cast<uint8_t>(crc>>(8*i));
}
void remove_v9_names(Fake &f) {
    constexpr size_t mesh_name_suffix=1+17+2+1+KATMED_MESH_NAME_MAX_ENTRIES*10+4;
    assert(f.bytes[4]==9 && f.length>mesh_name_suffix);
    f.length-=mesh_name_suffix; // v9 widens the bounded registry and exhaustion cursor.
    f.bytes[4]=7;
    repair_crc(f);
}
void remove_v10_wifi_profiles(Fake &f);
void remove_v12_mode(Fake &f) {
    if(f.bytes[4]==16) {f.bytes[4]=15;repair_crc(f);}
    if(f.bytes[4]==15) {f.bytes[4]=14;repair_crc(f);}
    if(f.bytes[4]==14) {f.length-=28;f.bytes[4]=13;repair_crc(f);}
    if(f.bytes[4]==13) {--f.length;f.bytes[4]=12;repair_crc(f);}
    if(f.bytes[4]==12) {f.length-=2;f.bytes[4]=11;repair_crc(f);}
}
void remove_v11_language(Fake &f) {
    remove_v12_mode(f);
    assert(f.bytes[4]==11 && f.length>12);
    --f.length; f.bytes[4]=10; repair_crc(f);
}
void downgrade_names_to_v8(Fake &f) {
    constexpr size_t v9_suffix=1+17+2+1+KATMED_MESH_NAME_MAX_ENTRIES*10+4;
    constexpr size_t v8_suffix=1+17+2+1+9*10+2;
    remove_v12_mode(f);
    if (f.bytes[4]==11) remove_v11_language(f);
    if (f.bytes[4]==10) remove_v10_wifi_profiles(f);
    assert(f.bytes[4]==9 && f.length>v9_suffix);
    const size_t suffix=f.length-v9_suffix;
    const size_t old_cursor=suffix+1+17+2+1+9*10;
    const size_t current_cursor=f.length-4;
    std::memmove(f.bytes+old_cursor,f.bytes+current_cursor,2);
    f.length=suffix+v8_suffix;
    f.bytes[4]=8;
    repair_crc(f);
}
void remove_v10_wifi_profiles(Fake &f) {
    remove_v12_mode(f);
    if (f.bytes[4]==11) remove_v11_language(f);
    assert(f.bytes[4]==10 && f.length>=17);
    size_t suffix=0; unsigned matches=0;
    for (unsigned count=0;count<=KATMED_STORE_WIFI_PROFILE_MAX;++count) {
        const size_t candidate=5u+static_cast<size_t>(count)*103u;
        if (f.length>candidate && f.bytes[f.length-candidate]==count) {
            suffix=candidate; ++matches;
        }
    }
    assert(matches==1 && f.length>suffix);
    f.length-=suffix; f.bytes[4]=9; repair_crc(f);
}
void remove_v7_manual(Fake &f) {
    remove_v12_mode(f);
    if (f.bytes[4]==11) remove_v11_language(f);
    if (f.bytes[4]==10) remove_v10_wifi_profiles(f);
    if (f.bytes[4]==9) remove_v9_names(f);
    assert(f.bytes[4]==7 && f.length>77);
    f.length-=77; // v7 appends one bounded manual-deadline projection.
    f.bytes[4]=6;
    repair_crc(f);
}
void remove_v6_empty_conflicts(Fake &f) {
    remove_v7_manual(f);
    assert(f.bytes[4]==6 && f.length>310);
    --f.length; // v6 appends one origin byte; older blobs cannot prove it.
    constexpr size_t suffix=210+16+83; // Provision, v4 provenance, v3 confirmation.
    const size_t at=f.length-suffix-2;
    assert(f.bytes[at]==0 && f.bytes[at+1]==0);
    std::memmove(f.bytes+at,f.bytes+at+2,f.length-at-2);
    f.length-=2;
    f.bytes[4]=4;
    repair_crc(f);
}
Store *fresh_store() { static Store stores[2]; static unsigned index=0; return &stores[(index++)%2]; }
StoreRecovery open(Fake &f,Store *s) {
    StoreRecovery r{};
    assert(store_open(s,backend(f),kDevice,catalog,75,&r)==STORE_OK);
    return r;
}
ClockSample clock(uint64_t epoch,uint64_t ms) { return {ms,epoch,0,false,CLOCK_UNAVAILABLE}; }
AppState boot_state(const StoreRecovery &r,uint64_t ms=1000) {
    AppState state{};
    const ClockSample now=clock(r.boot_identity.epoch,ms);
    assert(app_init(&state,&r.shared,&now,r.boot_identity,75,catalog)==APP_OK);
    assert(state.alarm_active && state.start_reason==START_BOOT);
    return state;
}
AppState due_state(const StoreRecovery &r,uint64_t ms=1000) {
    AppState state=boot_state(r,ms);
    const ClockSample started=clock(r.boot_identity.epoch,ms);
    AppEffects effects{};
    assert(app_dismiss_boot_alarm(&state,&started,&effects)==APP_OK);
    assert(!effects.persistence_required&&!effects.broadcast_required);
    AppEvent settings{};
    settings.kind=EVENT_SET_MEDICATION_INTERVAL;
    settings.id={99,r.boot_identity.epoch,1};settings.sender=settings.id.device;
    settings.round=state.round;settings.parent_revision=state.revision;
    settings.occurred_at=started;settings.coordinator_accepted=true;
    settings.value.interval_seconds=1;
    assert(app_apply_event(&state,&settings,&started,&effects)==APP_OK);
    const ClockSample due=clock(r.boot_identity.epoch,ms+1000);
    assert(app_tick(&state,&due,&effects)==APP_OK);
    assert(state.start_reason==START_SETTINGS&&state.alarm_active&&
           !state.has_last_confirmation);
    return state;
}
AppEvent confirmation(Store *s,const AppState &state,const ClockSample &now) {
    AppEvent e{};
    assert(store_next_event_id(s,&e.id)==STORE_OK);
    e.kind=EVENT_CONFIRM; e.sender=e.id.device; e.round=state.round;
    e.parent_revision=state.revision; e.occurred_at=now;
    e.coordinator_accepted=false;
    return e;
}
void test_missing_and_local() {
    Fake f{}; Store *s=fresh_store(); const StoreRecovery r=open(f,s);
    assert(f.writes==1 && r.local.orientation==ORIENTATION_0 && r.local.clock_style==DIGITAL_LARGE);
    assert(r.boot_identity.epoch==1 && r.boot_identity.sequence==1 && !r.has_last_confirmation);
    LocalSettings active=r.local, requested=active;
    requested.orientation=ORIENTATION_270; requested.clock_style=ANALOG;
    assert(store_set_local(s,&active,&requested)==STORE_OK);
    assert(active.orientation==ORIENTATION_270 && active.clock_style==ANALOG && f.writes==2);
    assert(store_set_local(s,&active,&requested)==STORE_DUPLICATE && f.writes==2);
    StoreRecovery reboot=open(f,fresh_store());
    assert(reboot.boot_identity.epoch==2 && reboot.local.orientation==ORIENTATION_270 &&
           reboot.local.clock_style==ANALOG && !reboot.has_last_confirmation);
    AppState boot=boot_state(reboot);
    assert(boot.alarm_active);
}
void test_full_record_reopens() {
    Fake disk{};
    Store *store=fresh_store();
    const auto recovery=open(disk,store);
    auto &record=store->record;
    record.history=boot_state(recovery);
    record.has_history=true;
    record.history.recent_event_count=KATMED_RECENT_EVENTS;
    for (unsigned i=0;i<KATMED_RECENT_EVENTS;++i)
        record.history.recent_events[i]={200+i,1,i+1};

    const StorePendingConfirm first={{kDevice,1,20},kDevice,{{kDevice,1,1},2},
                                     {1,kDevice},clock(1,2000)};
    record.pending_count=KATMED_STORE_PENDING_MAX;
    for (unsigned i=0;i<record.pending_count;++i) {
        record.pending[i]=first;
        record.pending[i].id.sequence+=i;
    }
    record.conflict_count=KATMED_STORE_CONFLICT_MAX;
    record.group_divergent=true;
    for (unsigned i=0;i<record.conflict_count;++i) {
        record.conflicts[i]=first;
        record.conflicts[i].id.sequence+=100+i;
    }
    record.mesh_name_count=KATMED_MESH_NAME_MAX_ENTRIES;
    record.mesh_name_next_index=record.mesh_name_count+1;
    for (unsigned i=0;i<record.mesh_name_count;++i)
        record.mesh_names[i]={kDevice+1+i,static_cast<uint16_t>(i+1)};

    record.wifi_profile_count=KATMED_STORE_WIFI_PROFILE_MAX;
    record.next_wifi_profile_id=record.wifi_profile_count+1;
    for (unsigned i=0;i<record.wifi_profile_count;++i) {
        auto &profile=record.wifi_profiles[i];
        profile.id=i+1;
        profile.priority=i+1;
        profile.ssid_length=sizeof(profile.ssid);
        profile.password_length=sizeof(profile.password);
        profile.secured=true;
        std::memset(profile.ssid,'A'+i,sizeof(profile.ssid));
        std::memset(profile.password,'a'+i,sizeof(profile.password));
    }

    auto night=katmed_display_defaults();
    night.night_enabled=true;
    const EventId operation={kDevice,1,99};
    assert(store_apply_night_copy(store,&night,operation)==STORE_OK);
    assert(disk.length<=KATMED_STORE_BLOB_MAX && store_import_blob_valid(disk.bytes,disk.length));
    const auto before=disk.writes;
    Store *reopened=fresh_store();
    open(disk,reopened);
    const auto &saved=reopened->record;
    assert(saved.history.recent_event_count==KATMED_RECENT_EVENTS);
    for (unsigned i=0;i<saved.history.recent_event_count;++i)
        assert(saved.history.recent_events[i].sequence==record.history.recent_events[i].sequence);
    assert(saved.pending_count==KATMED_STORE_PENDING_MAX);
    for (unsigned i=0;i<saved.pending_count;++i)
        assert(saved.pending[i].id.sequence==record.pending[i].id.sequence);
    assert(saved.conflict_count==KATMED_STORE_CONFLICT_MAX && saved.group_divergent);
    for (unsigned i=0;i<saved.conflict_count;++i)
        assert(saved.conflicts[i].id.sequence==record.conflicts[i].id.sequence);
    assert(saved.mesh_name_count==KATMED_MESH_NAME_MAX_ENTRIES);
    for (unsigned i=0;i<saved.mesh_name_count;++i)
        assert(saved.mesh_names[i].device==record.mesh_names[i].device &&
               saved.mesh_names[i].index==record.mesh_names[i].index);
    assert(saved.wifi_profile_count==KATMED_STORE_WIFI_PROFILE_MAX);
    for (unsigned i=0;i<saved.wifi_profile_count;++i) {
        const auto &entry=saved.wifi_profiles[i];
        const auto &expected=record.wifi_profiles[i];
        assert(entry.ssid_length==sizeof(entry.ssid) && entry.password_length==sizeof(entry.password));
        assert(std::memcmp(entry.ssid,expected.ssid,sizeof(entry.ssid))==0);
        assert(std::memcmp(entry.password,expected.password,sizeof(entry.password))==0);
    }
    assert(saved.display.night_enabled);
    assert(store_apply_night_copy(reopened,&night,operation)==STORE_DUPLICATE);
    assert(disk.writes==before+1);
    std::printf("Full Store record survives durable reopen (%zu of %u bytes)\n",
                disk.length,KATMED_STORE_BLOB_MAX);
}
void test_v8_mesh_name_migration_past_999() {
    Fake fixture;
    Store initial{}; StoreRecovery recovery{};
    assert(store_open(&initial,backend(fixture),kDevice,catalog,75,&recovery)==STORE_OK);
    const StoreMeshNameEntry legacy_last[]={{kDevice,999}};
    assert(store_mesh_name_merge(&initial,nullptr,legacy_last,1)==STORE_OK);
    assert(store_mesh_name_next_index(&initial)==1000);
    downgrade_names_to_v8(fixture);
    assert(fixture.bytes[4]==8);
    Store migrated{};
    assert(store_open(&migrated,backend(fixture),kDevice,catalog,75,&recovery)==STORE_OK);
    assert(std::strcmp(store_mesh_name(&migrated),"KatmedESP-999")==0);
    assert(store_mesh_name_next_index(&migrated)==1000);
    assert(store_mesh_name_assign(&migrated,UINT64_C(0xAC276E46BC2D),1000)==STORE_OK);
    assert(fixture.bytes[4]==16 && store_mesh_name_next_index(&migrated)==1001);
}
void test_corrupt_legacy_future() {
    Fake original{}; Store *s=fresh_store(); StoreRecovery r=open(original,s);
    AppState state=due_state(r);
    ClockSample at=clock(r.boot_identity.epoch,2000);
    AppEvent e=confirmation(s,state,at);
    AppEffects fx{}; AppResult core=APP_INVALID;
    assert(store_apply_event(s,&state,&e,&at,true,&fx,&core)==STORE_OK);
    assert(!state.alarm_active && fx.persistence_required && original.writes==3);
    {
        Fake f=original; f.bytes[20]^=1; const unsigned before=f.writes;
        StoreRecovery x{}; Store *t=fresh_store();
        assert(store_open(t,backend(f),kDevice,catalog,75,&x)==STORE_CORRUPT);
        assert(f.writes==before && !t->open);
    }
    {
        Fake f=original; --f.length; const unsigned before=f.writes;
        StoreRecovery x{};
        assert(store_open(fresh_store(),backend(f),kDevice,catalog,75,&x)==STORE_CORRUPT);
        assert(f.writes==before);
    }
    {
        Fake f=original; f.bytes[4]=99; const unsigned before=f.writes;
        StoreRecovery x{};
        assert(store_open(fresh_store(),backend(f),kDevice,catalog,75,&x)==STORE_UNSUPPORTED);
        assert(f.writes==before);
    }
    {
        Fake f=original;
        remove_v7_manual(f);
        f.bytes[f.length-78]=3; // v6 origin before the v7 manual projection.
        repair_crc(f);
        StoreRecovery x{}; const unsigned before=f.writes;
        Store *t=fresh_store();
        assert(store_open(t,backend(f),kDevice,catalog,75,&x)==STORE_CORRUPT);
        assert(f.writes==before && !t->open &&
               t->staged.group_origin==STORE_GROUP_ORIGIN_UNKNOWN);
    }
    {
        Fake f=original;
        remove_v7_manual(f);
        --f.length; f.bytes[4]=5; f.bytes[5]=0; repair_crc(f);
        Store *t=fresh_store(); const StoreRecovery x=open(f,t);
        assert(x.pending_count==1 &&
               t->record.group_origin==STORE_GROUP_ORIGIN_UNKNOWN);
        Store *again=fresh_store(); open(f,again);
        assert(again->record.group_origin==STORE_GROUP_ORIGIN_UNKNOWN);
    }
    {
        Fake f=original; f.bytes[97]=255; repair_crc(f);
        StoreRecovery x{}; const unsigned before=f.writes;
        Store *t=fresh_store();
        assert(store_open(t,backend(f),kDevice,catalog,75,&x)==STORE_CORRUPT);
        assert(f.writes==before && !t->open && t->record.device==0);
        // CRC passes, so the decoder reached a partially populated staged
        // record before semantic validation rejected the orientation.
        assert(t->staged.device==0 && t->staged.pending_count==0 &&
               !t->staged.has_history && !t->staged.provision.configured);
        for (uint8_t byte : t->staged.provision.secret) assert(byte==0);
    }
    {
        Fake f=original; std::memset(f.bytes+72,0,4); repair_crc(f);
        StoreRecovery x{}; const unsigned before=f.writes;
        assert(store_open(fresh_store(),backend(f),kDevice,catalog,75,&x)==STORE_CORRUPT);
        assert(f.writes==before);
    }
    {
        Fake f=original; std::memset(f.bytes+108,0,4); repair_crc(f);
        StoreRecovery x{}; const unsigned before=f.writes;
        assert(store_open(fresh_store(),backend(f),kDevice,catalog,75,&x)==STORE_CORRUPT);
        assert(f.writes==before);
    }
    {
        Fake f=original;
        remove_v6_empty_conflicts(f);
        // Version 1 is the same bounded field codec before clock_style existed.
        // Remove exactly that field, keeping medication/image history untouched.
        constexpr size_t clock_style_offset=98;
        constexpr size_t confirmation_suffix=83+16; // v4 bound_group plus v3 confirmation.
        f.length-=confirmation_suffix;
        std::memmove(f.bytes+clock_style_offset,f.bytes+clock_style_offset+1,
                     f.length-clock_style_offset-1);
        --f.length; f.bytes[4]=1; f.bytes[5]=0; repair_crc(f);
        StoreRecovery migrated=open(f,fresh_store());
        assert(migrated.local.clock_style==DIGITAL_LARGE);
        assert(migrated.has_last_confirmation && migrated.pending_count==1);
        assert(migrated.last_confirmation_id.sequence==e.id.sequence);
    }
    {
        Fake f=original; f.bytes[98]=255; repair_crc(f);
        StoreRecovery migrated=open(f,fresh_store());
        assert(migrated.local.clock_style==DIGITAL_LARGE &&
               migrated.has_last_confirmation && migrated.pending_count==1);
    }
    {
        Fake f=original;
        remove_v6_empty_conflicts(f);
        f.length-=83+16; f.bytes[4]=2; f.bytes[5]=0; repair_crc(f);
        StoreRecovery migrated=open(f,fresh_store());
        assert(migrated.has_last_confirmation && migrated.pending_count==1 &&
               migrated.last_confirmation_id.sequence==e.id.sequence);
    }
    {
        Fake f=original; StoreRecovery x{};
        uint8_t other_catalog[32]{}; other_catalog[0]=0xee;
        Store *t=fresh_store();
        assert(store_open(t,backend(f),kDevice,other_catalog,0,&x)==STORE_OK);
        assert(x.catalog_mismatch && x.has_last_confirmation && x.pending_count==1);
        AppState neutral{}; ClockSample now=clock(x.boot_identity.epoch,1000);
        assert(app_init(&neutral,&x.shared,&now,x.boot_identity,0,other_catalog)==APP_OK);
        assert(neutral.alarm_active && neutral.image_count==0 && neutral.catalog_mismatch);
    }
}
void test_commit_matrix() {
    for (Fault fault : {BEFORE,DURING,AFTER}) {
        Fake f{}; Store *s=fresh_store(); StoreRecovery r=open(f,s);
        AppState state=due_state(r); ClockSample at=clock(r.boot_identity.epoch,2000);
        AppEvent e=confirmation(s,state,at);
        const AppState old=state;
        f.fault=fault;
        AppEffects fx{}; AppResult core=APP_INVALID;
        assert(store_apply_event(s,&state,&e,&at,true,&fx,&core)!=STORE_OK);
        assert(state.alarm_active==old.alarm_active && state.round.ordinal==old.round.ordinal &&
               !fx.state_changed && s->uncertain);
        f.fault=NONE;
        StoreRecovery reboot=open(f,fresh_store());
        assert(reboot.pending_count==(fault==AFTER ? 1 : 0));
        assert(reboot.has_last_confirmation==(fault==AFTER));
        AppState boot=boot_state(reboot);
        assert(boot.alarm_active); // Neither old monotonic deadline is restarted.
    }
    {
        Fake f{}; Store *s=fresh_store(); StoreRecovery r=open(f,s);
        AppState state=due_state(r); ClockSample at=clock(r.boot_identity.epoch,2000);
        AppEvent e=confirmation(s,state,at); AppEffects fx{}; AppResult core{};
        assert(store_apply_event(s,&state,&e,&at,true,&fx,&core)==STORE_OK);
        assert(!state.alarm_active && state.confirmation_pending_sync && s->record.pending_count==1);
        assert(store_apply_event(s,&state,&e,&at,true,&fx,&core)==STORE_DUPLICATE);
        assert(s->record.pending_count==1);
        f.fault=AFTER;
        assert(store_ack_pending(s,&state,e.id,true)==STORE_COMMIT_UNKNOWN);
        assert(state.confirmation_pending_sync);
        f.fault=NONE;
        StoreRecovery reboot=open(f,fresh_store());
        assert(reboot.pending_count==0 && reboot.has_last_confirmation);
    }
    for (Fault fault : {BEFORE,DURING,AFTER}) {
        Fake f{}; Store *s=fresh_store(); StoreRecovery r=open(f,s);
        LocalSettings active=r.local, requested=active;
        requested.orientation=ORIENTATION_90;
        f.fault=fault;
        assert(store_set_local(s,&active,&requested)!=STORE_OK);
        assert(active.orientation==ORIENTATION_0 && s->uncertain);
        f.fault=NONE;
        StoreRecovery reboot=open(f,fresh_store());
        assert(reboot.local.orientation==(fault==AFTER ? ORIENTATION_90 : ORIENTATION_0));
    }
    for (Fault fault : {BEFORE,DURING,AFTER}) {
        Fake f{}; Store *first=fresh_store(); StoreRecovery r=open(f,first);
        AppState active=due_state(r); const ClockSample at=clock(r.boot_identity.epoch,2000);
        const AppEvent e=confirmation(first,active,at);
        AppEffects fx{}; AppResult core{};
        assert(store_apply_event(first,&active,&e,&at,true,&fx,&core)==STORE_OK);
        Store *durable=fresh_store(); open(f,durable);
        assert(durable->record.group_origin==STORE_GROUP_ORIGIN_FRESH_UNBOUND &&
               durable->record.pending_count==1);
        const std::string cmd="KM1 PROVISION group="+std::string(32,'1')+
            " secret="+std::string(64,'2')+
            " ssid=486f6d65 password=3132333435363738 time=706f6f6c2e6e74702e6f7267\n";
        char reply[256]{};
        f.fault=fault;
        assert(store_usb_handle_line(durable,cmd.c_str(),cmd.size(),nullptr,
                                     reply,sizeof(reply))==
               (fault==BEFORE ? STORE_IO : STORE_COMMIT_UNKNOWN));
        assert(std::strcmp(reply,"KM1 ERR COMMIT\n")==0 && durable->uncertain &&
               durable->record.group_origin==STORE_GROUP_ORIGIN_FRESH_UNBOUND &&
               durable->record.pending_count==1 && !durable->record.provision.configured);
        f.fault=NONE;
        Store *reopened=fresh_store(); const StoreRecovery recovered=open(f,reopened);
        assert(recovered.pending_count==1 && reopened->record.pending[0].id.device==e.id.device &&
               reopened->record.pending[0].id.epoch==e.id.epoch &&
               reopened->record.pending[0].id.sequence==e.id.sequence &&
               reopened->record.group_origin==(fault==AFTER ?
                   STORE_GROUP_ORIGIN_FIRST_BOUND : STORE_GROUP_ORIGIN_FRESH_UNBOUND));
        assert(recovered.configured==(fault==AFTER));
    }
}
void test_history_survives_later_boot_state_commit() {
    Fake f{}; Store *first=fresh_store(); StoreRecovery recovery=open(f,first);
    AppState first_state=due_state(recovery);
    const ClockSample confirmed_at=clock(recovery.boot_identity.epoch,2000);
    const AppEvent confirm=confirmation(first,first_state,confirmed_at);
    AppEffects effects{}; AppResult core{};
    assert(store_apply_event(first,&first_state,&confirm,&confirmed_at,true,&effects,&core)==STORE_OK);
    assert(first->record.pending_count==1);

    Store *second=fresh_store(); recovery=open(f,second);
    assert(recovery.has_last_confirmation && recovery.pending_count==1);
    assert(recovery.last_confirmation_id.sequence==confirm.id.sequence);
    AppState second_state=boot_state(recovery);
    const ClockSample changed_at=clock(recovery.boot_identity.epoch,2000);
    AppEvent change{};
    assert(store_next_event_id(second,&change.id)==STORE_OK);
    change.kind=EVENT_SET_IMAGE_INTERVAL;
    change.sender=change.id.device;
    change.round=second_state.round;
    change.parent_revision=second_state.revision;
    change.occurred_at=changed_at;
    change.coordinator_accepted=true;
    change.value.interval_seconds=3600;
    assert(store_apply_event(second,&second_state,&change,&changed_at,false,&effects,&core)==STORE_OK);
    assert(second_state.alarm_active && !second_state.has_last_confirmation);
    assert(second->record.pending_count==1 && second->record.last_confirmation.valid);

    // A v2 record written after the same reboot transition has no separate
    // history field. Its still-pending original event permits a bounded salvage.
    Fake legacy=f;
    remove_v6_empty_conflicts(legacy);
    legacy.length-=83+16;
    legacy.bytes[4]=2; legacy.bytes[5]=0; repair_crc(legacy);
    Store *migrated=fresh_store();
    StoreRecovery migrated_recovery=open(legacy,migrated);
    assert(migrated_recovery.has_last_confirmation && migrated_recovery.pending_count==1);
    assert(migrated_recovery.last_confirmation_id.sequence==confirm.id.sequence);

    Store *third=fresh_store(); recovery=open(f,third);
    assert(recovery.has_last_confirmation && recovery.pending_count==1);
    assert(recovery.last_confirmation_id.device==confirm.id.device &&
           recovery.last_confirmation_id.epoch==confirm.id.epoch &&
           recovery.last_confirmation_id.sequence==confirm.id.sequence);
    assert(recovery.shared.image_seconds==3600);
    assert(recovery.last_confirmation.domain!=recovery.boot_identity.epoch);
    assert(boot_state(recovery).alarm_active);
}
void test_manual_intent_migration_and_clear() {
    Fake f{}; Store *first=fresh_store(); StoreRecovery recovery=open(f,first);
    AppState state=due_state(recovery);
    const ClockSample confirmation_at=clock(recovery.boot_identity.epoch,2000);
    AppEvent confirm=confirmation(first,state,confirmation_at);
    confirm.coordinator_accepted=true;
    AppEffects effects{}; AppResult core{};
    assert(store_apply_event(first,&state,&confirm,&confirmation_at,false,
                             &effects,&core)==STORE_OK);
    ClockSample now{2001,recovery.boot_identity.epoch,INT64_C(1792400400000),
                    true,CLOCK_HOLDOVER};
    ManualTimePreview preview{};
    assert(app_preview_local_time(&now,14,30,&preview)==APP_OK);
    AppEvent next{};
    assert(store_next_event_id(first,&next.id)==STORE_OK);
    next.kind=EVENT_SET_NEXT_LOCAL_TIME; next.sender=next.id.device;
    next.round=state.round; next.parent_revision=state.revision;
    next.occurred_at=now; next.coordinator_accepted=true;
    next.value.local_time={14,30,preview.regular_utc,preview.effective_utc};
    assert(store_apply_event(first,&state,&next,&now,false,&effects,&core)==STORE_OK);
    assert(first->record.manual_intent.pending &&
           first->record.manual_intent.source.sequence==next.id.sequence &&
           first->record.manual_intent.regular_utc.ms==preview.regular_utc.ms);

    Store *reopened=fresh_store(); recovery=open(f,reopened);
    assert(recovery.manual_intent.pending && recovery.manual_intent.hour==14 &&
           recovery.manual_intent.minute==30 &&
           recovery.manual_intent.effective_utc.ms==preview.effective_utc.ms);
    Fake v6=f; remove_v7_manual(v6);
    Store *legacy=fresh_store(); StoreRecovery migrated=open(v6,legacy);
    assert(migrated.manual_intent.pending && migrated.manual_intent.hour==14 &&
           migrated.manual_intent.regular_utc.ms==preview.regular_utc.ms);

    for (Fault fault : {BEFORE,AFTER}) {
        Fake candidate=f; Store *s=fresh_store(); open(candidate,s);
        candidate.fault=fault;
        assert(store_clear_manual_intent(s)==
               (fault==BEFORE ? STORE_IO : STORE_COMMIT_UNKNOWN));
        assert(s->uncertain && s->record.manual_intent.pending);
        candidate.fault=NONE;
        Store *after=fresh_store(); const StoreRecovery result=open(candidate,after);
        assert(result.manual_intent.pending==(fault==BEFORE));
    }
    Store *clear=fresh_store(); open(f,clear);
    assert(store_clear_manual_intent(clear)==STORE_OK);
    assert(!clear->record.manual_intent.pending);
    assert(store_clear_manual_intent(clear)==STORE_DUPLICATE);
    Store *after=fresh_store(); recovery=open(f,after);
    assert(!recovery.manual_intent.pending);
}

void test_offline_manual_intent_codec() {
    Fake disk{};
    Store store{};
    const StoreRecovery recovered=open(disk,&store);
    const ClockSample now{1000,recovered.boot_identity.epoch,INT64_C(1792400400000),
                          true,CLOCK_HOLDOVER};
    AppState state=boot_state(recovered);
    AppEffects effects{};
    assert(app_dismiss_boot_alarm(&state,&now,&effects)==APP_OK);
    ManualTimePreview preview{};
    assert(app_preview_local_time(&now,14,30,&preview)==APP_OK);
    AppEvent due{};
    assert(store_next_event_id(&store,&due.id)==STORE_OK);
    due.kind=EVENT_SET_NEXT_LOCAL_TIME; due.sender=due.id.device;
    due.round=state.round; due.parent_revision=state.revision;
    due.occurred_at=now; due.coordinator_accepted=true;
    due.value.local_time={14,30,preview.regular_utc,preview.effective_utc};
    AppResult core=APP_INVALID;
    const unsigned before=disk.writes;
    assert(store_apply_offline_manual_due(&store,&state,&due,&now,&effects,&core)==STORE_INVALID &&
           disk.writes==before);
    StoreProvision offline{};
    offline.configured=true; offline.network_mode=STORE_NETWORK_OFFLINE;
    assert(store_save_setup(&store,&offline)==STORE_OK);
    assert(store_apply_offline_manual_due(&store,&state,&due,&now,&effects,&core)==STORE_OK && core==APP_OK);
    assert(disk.bytes[4]==16 && store.record.manual_intent.offline_local);

    /* No WLAN rows. v16 kept the existing v15 manual-intent byte address. */
    constexpr size_t intent_tail=77+(1+17+2+1+KATMED_MESH_NAME_MAX_ENTRIES*10+4)+5+1+2+1+28;
    assert(disk.length>intent_tail);
    const size_t marker=disk.length-intent_tail;
    assert(disk.bytes[marker]==2);
    Fake unknown=disk;
    unknown.bytes[marker]=1;
    repair_crc(unknown);
    Store reloaded{};
    assert(!open(unknown,&reloaded).manual_intent.offline_local && reloaded.record.manual_intent.pending);
    Fake legacy=unknown;
    legacy.bytes[4]=15;
    repair_crc(legacy);
    assert(open(legacy,&reloaded).manual_intent.offline_local && legacy.bytes[4]==16 &&
           legacy.bytes[marker]==2 && legacy.length==disk.length);
    for (unsigned version : {15u,16u}) {
        Fake invalid=disk;
        invalid.bytes[4]=static_cast<uint8_t>(version);
        invalid.bytes[marker]=version==15 ? 2u : 3u;
        repair_crc(invalid);
        StoreRecovery ignored{};
        const unsigned unchanged=invalid.writes;
        assert(store_open(&reloaded,backend(invalid),kDevice,catalog,75,&ignored)==STORE_CORRUPT &&
               invalid.writes==unchanged);
    }

    Fake first_binding=disk;
    assert(open(first_binding,&reloaded).manual_intent.offline_local);
    StoreProvision mesh{};
    mesh.configured=true; mesh.network_mode=STORE_NETWORK_MESH_ONLY;
    mesh.group[0]=1; mesh.secret[0]=2;
    assert(store_save_setup(&reloaded,&mesh)==STORE_OK &&
           !open(first_binding,&reloaded).manual_intent.pending && reloaded.record.has_history);

    char reply[KATMED_STORE_USB_REPLY_MAX]{};
    const char reset_config[]="KM1 RESET CONFIG\n";
    assert(store_usb_handle_line(&store,reset_config,sizeof(reset_config)-1,nullptr,reply,sizeof(reply))==STORE_OK);
    assert(!open(disk,&reloaded).manual_intent.pending && !reloaded.record.provision.configured &&
           reloaded.record.has_history && reloaded.record.history.deadline.effective_utc.ms==preview.effective_utc.ms &&
           !reloaded.record.last_confirmation.valid);
    puts("Offline manual intent codec: v16 local/unknown, strict old format, retained history on deprovision PASS");
}
void test_boundaries_and_no_tick_writes() {
    Fake f{}; Store *s=fresh_store(); StoreRecovery r=open(f,s);
    AppState state=boot_state(r); ClockSample now=clock(r.boot_identity.epoch,2000);
    const unsigned writes=f.writes;
    for (unsigned i=0;i<100;++i) {
        AppEffects fx{};
        assert(app_tick(&state,&now,&fx)==APP_OK);
        assert(!fx.persistence_required);
        now.monotonic_ms+=25;
    }
    // Clock overlay, blink and transient navigation have no Store call.
    assert(f.writes==writes);
    state=due_state(r,now.monotonic_ms-1000);
    s->record.next_sequence=UINT64_MAX;
    EventId id{};
    assert(store_next_event_id(s,&id)==STORE_FULL && f.writes==writes);
    s->record.next_sequence=2; // Only the boundary is injected; queue entries use real commits.
    AppEvent first{};
    for (unsigned i=0;i<KATMED_STORE_PENDING_MAX;++i) {
        if (i>0) {
            now.monotonic_ms=state.deadline.effective_monotonic_ms+1;
            AppEffects tick_fx{};
            assert(app_tick(&state,&now,&tick_fx)==APP_OK && state.alarm_active);
        }
        AppEvent e=confirmation(s,state,now);
        if (i==0) first=e;
        AppEffects fx{}; AppResult core{};
        assert(store_apply_event(s,&state,&e,&now,true,&fx,&core)==STORE_OK);
        assert(!state.alarm_active && s->record.pending_count==i+1);
    }
    AppEffects fx{}; AppResult core{};
    assert(store_apply_event(s,&state,&first,&now,true,&fx,&core)==STORE_STALE);
    AppEvent latest{};
    latest.id=state.last_confirmation_id;
    latest.kind=EVENT_CONFIRM; latest.sender=latest.id.device;
    latest.round=state.last_confirmed_round; latest.parent_revision=state.revision;
    latest.occurred_at=state.last_confirmation;
    assert(store_apply_event(s,&state,&latest,&now,true,&fx,&core)==STORE_DUPLICATE);
    now.monotonic_ms=state.deadline.effective_monotonic_ms+1;
    assert(app_tick(&state,&now,&fx)==APP_OK && state.alarm_active);
    AppEvent e=confirmation(s,state,now);
    const unsigned full_writes=f.writes;
    assert(store_apply_event(s,&state,&e,&now,true,&fx,&core)==STORE_FULL);
    assert(state.alarm_active && s->record.pending_count==KATMED_STORE_PENDING_MAX && f.writes==full_writes);
}
std::string hex(const uint8_t *data,size_t count) {
    static const char d[]="0123456789abcdef";
    std::string out;
    for (size_t i=0;i<count;++i) { out+=d[data[i]>>4]; out+=d[data[i]&15]; }
    return out;
}
void test_usb() {
    Fake f{}; Store *s=fresh_store(); open(f,s);
    StoreUsbStatusInfo info{"1.0.0","0123456789abcdef01234567",kDevice,CLOCK_UNAVAILABLE,{},false,0};
    char reply[256]{};
    const char status[]="KM1 STATUS\n";
    assert(store_usb_handle_line(s,status,sizeof(status)-1,&info,reply,sizeof(reply))==STORE_OK);
    assert(std::strstr(reply,"configured=0 durable=1 pending=0 clock=0") &&
           std::strstr(reply,"catalog=") && std::strstr(reply,"build=0123456789abcdef01234567"));
    uint8_t group[16]{}, secret[32]{}, ssid[32]{}, pw[63]{}, time[63]{};
    std::memset(group,1,sizeof(group)); std::memset(secret,2,sizeof(secret));
    std::memset(ssid,'s',sizeof(ssid)); std::memset(pw,'p',sizeof(pw));
    std::memset(time,'a',sizeof(time));
    std::string cmd="KM1 PROVISION group="+hex(group,16)+" secret="+hex(secret,32)+
        " ssid="+hex(ssid,32)+" password="+hex(pw,63)+" time="+hex(time,63)+"\n";
    assert(cmd.size()<=512);
    const unsigned before=f.writes;
    assert(store_usb_handle_line(s,cmd.data(),cmd.size(),&info,reply,sizeof(reply))==STORE_OK);
    assert(std::strcmp(reply,"KM1 OK PROVISION\n")==0 && f.writes==before+1);
    Fake legacy_v7=f; remove_v7_manual(legacy_v7);
    Store migrated_v7_storage{}; Store *migrated_v7=&migrated_v7_storage;
    StoreRecovery migrated_recovery{};
    assert(store_open(migrated_v7,backend(legacy_v7),kDevice,catalog,75,
                      &migrated_recovery)==STORE_OK);
    StoreWifiProfile migrated_profiles[KATMED_STORE_WIFI_PROFILE_MAX]{};
    size_t migrated_count=0;
    assert(store_wifi_profiles_load(migrated_v7,migrated_profiles,
                                    KATMED_STORE_WIFI_PROFILE_MAX,
                                    &migrated_count)==STORE_OK);
    assert(migrated_count==1 && migrated_profiles[0].id==1 &&
           migrated_profiles[0].priority==1 &&
           migrated_profiles[0].ssid_length==sizeof(ssid) &&
           std::memcmp(migrated_profiles[0].ssid,ssid,sizeof(ssid))==0 &&
           migrated_profiles[0].password_length==sizeof(pw) &&
           std::memcmp(migrated_profiles[0].password,pw,sizeof(pw))==0);
    {
        Fake forged=f;
        constexpr size_t mesh_name_suffix=1+17+2+1+KATMED_MESH_NAME_MAX_ENTRIES*10+4;
        constexpr size_t wifi_suffix=5u+103u;
        forged.bytes[forged.length-32-wifi_suffix-mesh_name_suffix]=9; // Invalid mesh-name state.
        repair_crc(forged);
        StoreRecovery x{}; const unsigned before_forged=forged.writes;
        Store forged_store{};
        assert(store_open(&forged_store,backend(forged),kDevice,catalog,75,&x)==STORE_CORRUPT);
        assert(forged.writes==before_forged);
    }
    assert(store_usb_handle_line(s,status,sizeof(status)-1,&info,reply,sizeof(reply))==STORE_OK);
    assert(std::strstr(reply,"configured=1"));
    std::string bad=cmd;
    const size_t ssid_at=bad.find("ssid=")+5;
    assert(ssid_at>=5);
    bad.replace(ssid_at,2,"00");
    const unsigned unchanged=f.writes;
    assert(store_usb_handle_line(s,bad.data(),bad.size(),&info,reply,sizeof(reply))==STORE_INVALID);
    assert(std::strcmp(reply,"KM1 ERR CONFIG\n")==0 && f.writes==unchanged);
    bad=cmd;
    bad.replace(ssid_at,4,"c080"); // Overlong UTF-8 sequence.
    assert(store_usb_handle_line(s,bad.data(),bad.size(),&info,reply,sizeof(reply))==STORE_INVALID);
    assert(f.writes==unchanged);
    assert(store_usb_handle_line(s,"KM1 RESET CONFIG\n",17,&info,reply,sizeof(reply))==STORE_OK);
    assert(std::strcmp(reply,"KM1 OK RESET_CONFIG\n")==0 && !s->record.provision.configured);
    for (uint8_t b : s->record.provision.secret) assert(b==0);
    cmd.append(100,'x');
    assert(store_usb_handle_line(s,cmd.data(),cmd.size(),&info,reply,sizeof(reply))==STORE_INVALID);
    assert(std::strcmp(reply,"KM1 ERR LENGTH\n")==0);
    info.device=UINT64_MAX;
    assert(store_usb_handle_line(s,status,sizeof(status)-1,&info,reply,sizeof(reply))==STORE_INVALID);
    assert(std::strcmp(reply,"KM1 ERR STATUS\n")==0);
    Fake damaged=f; damaged.bytes[20]^=1; Store *t=fresh_store(); StoreRecovery x{};
    assert(store_open(t,backend(damaged),kDevice,catalog,75,&x)==STORE_CORRUPT);
    info.device=kDevice;
    assert(store_usb_handle_line(t,status,sizeof(status)-1,&info,reply,sizeof(reply))==STORE_OK);
    assert(std::strstr(reply,"durable=0") && std::strstr(reply,"error=CORRUPT"));
    assert(store_usb_handle_line(t,"KM1 RESET CONFIG\n",17,&info,reply,sizeof(reply))==STORE_UNAVAILABLE);
}
void test_orientation_override_migration() {
    Fake disk{}; Store store{}; StoreRecovery recovery{};
    assert(store_open(&store,backend(disk),kDevice,catalog,75,&recovery)==STORE_OK);
    assert(!store.record.orientation_manual);
    LocalSettings local=recovery.local;
    const unsigned before=disk.writes;
    // Same-angle manual choice must commit the mode change, once.
    assert(store_set_orientation(&store,&local,ORIENTATION_0,true)==STORE_OK);
    assert(disk.writes==before+1 && store.record.orientation_manual);
    assert(store_set_orientation(&store,&local,ORIENTATION_0,true)==STORE_DUPLICATE);
    assert(disk.writes==before+1);
    Store reboot{};
    assert(store_open(&reboot,backend(disk),kDevice,catalog,75,&recovery)==STORE_OK);
    assert(reboot.record.orientation_manual && recovery.local.orientation==ORIENTATION_0);
    local=recovery.local;
    disk.fault=BEFORE;
    assert(store_set_orientation(&reboot,&local,ORIENTATION_90,false)==STORE_IO);
    assert(local.orientation==ORIENTATION_0 && reboot.record.orientation_manual);
    disk.fault=NONE;
    Store retry{};
    assert(store_open(&retry,backend(disk),kDevice,catalog,75,&recovery)==STORE_OK);
    local=recovery.local;
    assert(store_set_orientation(&retry,&local,ORIENTATION_90,false)==STORE_OK);
    assert(!retry.record.orientation_manual);
    // A canonical old v12 record retains local angle, interval 8 and history.
    retry.record.shared.image_seconds=8u*3600u;
    LocalSettings requested=local; requested.clock_style=ANALOG;
    assert(store_set_local(&retry,&local,&requested)==STORE_OK);
    Fake legacy=disk; legacy.length-=29; legacy.bytes[4]=12; repair_crc(legacy);
    Store migrated{};
    assert(store_open(&migrated,backend(legacy),kDevice,catalog,75,&recovery)==STORE_OK);
    assert(legacy.bytes[4]==16 && !migrated.record.orientation_manual);
    assert(recovery.local.orientation==ORIENTATION_90 && recovery.local.clock_style==ANALOG);
    assert(migrated.record.shared.image_seconds==8u*3600u);
    assert(migrated.record.has_history==retry.record.has_history);
    assert(memcmp(migrated.record.bound_group,retry.record.bound_group,16)==0);
    Fake empty{}; Store reset{};
    assert(store_open(&reset,backend(empty),kDevice,catalog,75,&recovery)==STORE_OK);
    assert(!reset.record.orientation_manual);
}
void test_language_reboot_and_factory_default() {
    Fake disk{};
    Store first{};
    StoreRecovery initial{};
    assert(store_open(&first,backend(disk),kDevice,catalog,75,&initial)==STORE_OK);
    assert(initial.language==KATMED_LANG_EN && first.record.language==KATMED_LANG_EN);
    for (uint8_t language=1; language<KATMED_LANGUAGE_COUNT; ++language) {
        assert(store_set_language(&first,language)==STORE_OK);
        assert(disk.length>12 && disk.bytes[4]==16 && first.record.language==language);
        assert(store_set_language(&first,language)==STORE_DUPLICATE);
        Store reboot{};
        StoreRecovery restored{};
        assert(store_open(&reboot,backend(disk),kDevice,catalog,75,&restored)==STORE_OK);
        assert(restored.language==language && reboot.record.language==language);
    }
    assert(store_set_language(&first,KATMED_LANGUAGE_COUNT)==STORE_INVALID);
    assert(store_set_language(&first,KATMED_LANG_EN)==STORE_OK);
    Store reboot{};
    StoreRecovery restored{};
    assert(store_open(&reboot,backend(disk),kDevice,catalog,75,&restored)==STORE_OK);
    assert(restored.language==KATMED_LANG_EN && reboot.record.language==KATMED_LANG_EN);
    Fake wiped{}; /* Synthetic empty backend after a full factory wipe. */
    Store reset{};
    StoreRecovery fresh{};
    assert(store_open(&reset,backend(wiped),kDevice,catalog,75,&fresh)==STORE_OK);
    assert(fresh.language==KATMED_LANG_EN && reset.record.language==KATMED_LANG_EN);
}
void test_explicit_network_modes() {
    Fake disk{}; Store store{}; StoreRecovery recovery{};
    assert(store_open(&store,backend(disk),kDevice,catalog,75,&recovery)==STORE_OK);
    const unsigned before=disk.writes;
    StoreProvision setup{}; setup.configured=true; setup.network_mode=STORE_NETWORK_OFFLINE;
    assert(store.record.provision.configured==false && disk.writes==before);
    assert(store_exit_setup(&store)==STORE_OK && disk.writes==before+1);
    assert(store.record.setup_dismissed && !store.record.setup_requested);
    Store exited{};
    assert(store_open(&exited,backend(disk),kDevice,catalog,75,&recovery)==STORE_OK);
    assert(exited.record.setup_dismissed && !exited.record.provision.configured);
    assert(store_request_setup(&exited)==STORE_OK && exited.record.setup_requested &&
           !exited.record.setup_dismissed);
    assert(store_exit_setup(&exited)==STORE_OK && exited.record.setup_dismissed);
    store.record.shared.image_seconds=8u*3600u;
    assert(store_save_setup(&store,&setup)==STORE_OK);
    assert(store.record.shared.image_seconds==8u*3600u && !store.record.setup_dismissed);
    Store again{};
    assert(store_open(&again,backend(disk),kDevice,catalog,75,&recovery)==STORE_OK);
    assert(again.record.provision.configured && again.record.provision.network_mode==STORE_NETWORK_OFFLINE);
    setup.network_mode=STORE_NETWORK_MESH_ONLY; setup.group[0]=1; setup.secret[0]=2;
    assert(store_save_setup(&again,&setup)==STORE_OK); // still genuinely first binding
    const unsigned saved=disk.writes;
    setup.group[0]=3;
    assert(store_save_setup(&again,&setup)==STORE_STALE);
    assert(disk.writes==saved && again.record.provision.group[0]==1);
    setup=again.record.provision; setup.network_mode=STORE_NETWORK_OFFLINE;
    assert(store_save_setup(&again,&setup)==STORE_OK);
    assert(again.record.bound_group[0]==1 && again.record.provision.network_mode==STORE_NETWORK_OFFLINE);
    setup.network_mode=STORE_NETWORK_ONLINE; // absent WLAN is not an online setup
    assert(store_save_setup(&again,&setup)==STORE_INVALID);
    assert(store_request_setup(&again)==STORE_OK && again.record.setup_requested);
    const StoreProvision preserved=again.record.provision;
    assert(store_exit_setup(&again)==STORE_OK && !again.record.setup_requested && again.record.setup_dismissed);
    assert(std::memcmp(&again.record.provision,&preserved,sizeof(preserved))==0);
    assert(store_request_setup(&again)==STORE_OK && again.record.setup_requested);
    Store rebooted{};
    assert(store_open(&rebooted,backend(disk),kDevice,catalog,75,&recovery)==STORE_OK);
    assert(rebooted.record.setup_requested && !rebooted.record.setup_dismissed);
    assert(store_exit_setup(&rebooted)==STORE_OK && !rebooted.record.setup_requested);
    assert(std::memcmp(&rebooted.record.provision,&preserved,sizeof(preserved))==0);
    assert(store_request_setup(&rebooted)==STORE_OK && rebooted.record.setup_requested);
    setup=rebooted.record.provision;
    assert(store_save_setup(&rebooted,&setup)==STORE_OK && !rebooted.record.setup_requested && !rebooted.record.setup_dismissed);
    setup=rebooted.record.provision; disk.fault=BEFORE;
    setup.network_mode=STORE_NETWORK_MESH_ONLY;
    assert(store_save_setup(&rebooted,&setup)==STORE_IO);
    assert(rebooted.record.provision.network_mode==STORE_NETWORK_OFFLINE && rebooted.uncertain);
}

void test_setup_exit_intent_codec() {
    Fake disk{};Store store{};StoreRecovery recovery{};
    assert(store_open(&store,backend(disk),kDevice,catalog,75,&recovery)==STORE_OK);
    assert(!store.record.setup_requested && !store.record.setup_dismissed);
    assert(store_request_setup(&store)==STORE_OK && store.record.setup_requested);
    Fake legacy=disk;legacy.bytes[4]=14;repair_crc(legacy);
    Store migrated{};
    assert(store_open(&migrated,backend(legacy),kDevice,catalog,75,&recovery)==STORE_OK);
    assert(legacy.bytes[4]==16 && migrated.record.setup_requested &&
           !migrated.record.setup_dismissed && legacy.length==disk.length);
    assert(store_exit_setup(&store)==STORE_OK && !store.record.setup_requested &&
           store.record.setup_dismissed);
    Store reboot{};
    assert(store_open(&reboot,backend(disk),kDevice,catalog,75,&recovery)==STORE_OK);
    assert(reboot.record.setup_dismissed && !reboot.record.provision.configured);
    const uint8_t invalid_flags[]={3,4};
    for (uint8_t invalid : invalid_flags) {
        Fake bad=disk;bad.bytes[bad.length-30]=invalid;repair_crc(bad);
        Store rejected{};
        assert(store_open(&rejected,backend(bad),kDevice,catalog,75,&recovery)==STORE_CORRUPT);
    }
    StoreProvision online{};online.configured=true;online.network_mode=STORE_NETWORK_ONLINE;
    online.group[0]=1;online.secret[0]=2;
    const char ssid[]="synthetic";online.ssid_length=sizeof(ssid)-1;
    std::memcpy(online.ssid,ssid,online.ssid_length);
    const char password[]="test-only";online.password_length=sizeof(password)-1;
    std::memcpy(online.password,password,online.password_length);
    const char time_source[]="time.test";online.time_source_length=sizeof(time_source)-1;
    std::memcpy(online.time_source,time_source,online.time_source_length);
    assert(store_save_setup(&store,&online)==STORE_OK && store.record.wifi_profile_count==1);
    const StoreProvision preserved=store.record.provision;
    const StoreWifiProfile profile=store.record.wifi_profiles[0];
    assert(store_request_setup(&store)==STORE_OK);
    assert(store_exit_setup(&store)==STORE_OK &&
           std::memcmp(&store.record.provision,&preserved,sizeof(preserved))==0 &&
           std::memcmp(&store.record.wifi_profiles[0],&profile,sizeof(profile))==0);

    assert(store_wifi_profile_delete_atomic(&store,profile.id)==STORE_OK);
    Store reopened{};
    assert(store_open(&reopened,backend(disk),kDevice,catalog,75,&recovery)==STORE_OK);
    const uint32_t next_id=reopened.record.next_wifi_profile_id;
    assert(next_id>profile.id && reopened.record.wifi_profile_count==0);
    online.ssid[0]='N';
    assert(store_save_setup(&reopened,&online)==STORE_OK && reopened.record.wifi_profile_count==1);
    assert(reopened.record.wifi_profiles[0].id==next_id &&
           reopened.record.next_wifi_profile_id==next_id+1);

    StoreWifiProfileUpdate stale{};
    stale.id=profile.id;
    stale.priority=1;
    stale.ssid_length=profile.ssid_length;
    std::memcpy(stale.ssid,profile.ssid,stale.ssid_length);
    stale.credential_action=STORE_WIFI_CREDENTIAL_OPEN;
    const unsigned writes=disk.writes;
    assert(store_wifi_profiles_save_atomic(&reopened,&stale,1)==STORE_NOT_FOUND);
    assert(disk.writes==writes && reopened.record.wifi_profiles[0].id==next_id);
    std::puts("WLAN profile IDs survive deletion, restart and re-setup; stale edits make no write");
}

void test_night_policy_contacts() {
    auto s=katmed_display_defaults(); s.night_enabled=true;
    assert(!katmed_display_night(s,false,1320));
    assert(!katmed_display_night(s,true,1319));
    assert(katmed_display_night(s,true,1320) && katmed_display_night(s,true,419));
    assert(!katmed_display_night(s,true,420));
    s.night_start=600;s.night_end=900;
    assert(katmed_display_night(s,true,600) && !katmed_display_night(s,true,900));
    KatmedDisplayPolicy p{};
    assert(!katmed_display_evaluate(&p,s,true,700,false,100));
    assert(!katmed_display_touch(&p,true,true,false,101));
    assert(p.awake && p.wake_until_ms==900101);
    assert(!katmed_display_touch(&p,true,true,false,201)); // hold cannot renew
    assert(p.wake_until_ms==900101);
    assert(!katmed_display_touch(&p,true,false,false,202)); // complete first contact consumed
    assert(katmed_display_touch(&p,true,true,false,303));
    assert(p.wake_until_ms==900303);
    assert(katmed_display_touch(&p,true,false,false,304));
    assert(!katmed_display_evaluate(&p,s,true,700,false,900303));
    assert(katmed_display_evaluate(&p,s,true,700,true,900304));
    assert(katmed_display_touch(&p,true,true,true,900305)); // alarm ACK does not wake for 15min
    assert(!p.wake_until_ms);
    assert(!katmed_display_evaluate(&p,s,true,700,false,900306));
    assert(katmed_display_evaluate(&p,s,false,700,false,900307));
    s.night_end=s.night_start; assert(!katmed_display_valid(s));
}
void test_display_local_copy_and_v13() {
    Fake disk{}; Store store{}; StoreRecovery recovery{};
    assert(store_open(&store,backend(disk),kDevice,catalog,75,&recovery)==STORE_OK);
    assert(store.record.display.brightness==100 && !store.record.display.night_enabled);
    auto settings=katmed_display_defaults(); settings.brightness=31; settings.night_enabled=true;
    store.record.shared.image_seconds=8*3600;
    assert(store_set_display(&store,&settings)==STORE_OK);
    const auto shared=store.record.shared;
    EventId id{kDevice,8,9};
    auto copied=settings; copied.brightness=99; copied.night_start=1200;
    assert(store_apply_night_copy(&store,&copied,id)==STORE_OK);
    assert(store.record.display.brightness==31 && store.record.display.night_start==1200);
    settings.night_start=1100;
    assert(store_set_display(&store,&settings)==STORE_OK);
    unsigned writes=disk.writes;
    assert(store_apply_night_copy(&store,&copied,id)==STORE_DUPLICATE);
    assert(disk.writes==writes && store.record.display.night_start==1100);
    assert(store.record.shared.image_seconds==shared.image_seconds);
    Store reboot{};
    assert(store_open(&reboot,backend(disk),kDevice,catalog,75,&recovery)==STORE_OK);
    assert(reboot.record.display.brightness==31 && reboot.record.display.night_start==1100);
    writes=disk.writes;
    auto invalid=settings; invalid.night_end=invalid.night_start;
    assert(store_set_display(&reboot,&invalid)==STORE_INVALID && disk.writes==writes);
    Fake old=disk; old.length-=28; old.bytes[4]=13; repair_crc(old);
    Store migrated{};
    assert(store_open(&migrated,backend(old),kDevice,catalog,75,&recovery)==STORE_OK);
    assert(migrated.record.display.brightness==100 && !migrated.record.display.night_enabled);
    assert(migrated.record.shared.image_seconds==8*3600 && old.bytes[4]==16);
    disk.fault=BEFORE;
    settings.brightness=45;
    assert(store_set_display(&reboot,&settings)==STORE_IO);
    assert(reboot.record.display.brightness==31 && reboot.uncertain);
}

}
void test_usb_c3_probe_status() {
    Fake f{}; Store *s=fresh_store(); open(f,s);
    StoreUsbStatusInfo info{"511293c-dirty","29e7836a3afc62aadfd6ecb7",kDevice,
                            CLOCK_UNAVAILABLE,{},false,0};
    char reply[KATMED_STORE_USB_REPLY_MAX]{};
    const char request[]="KM1 STATUS\n";
    assert(store_usb_handle_line(s,request,sizeof(request)-1,&info,reply,sizeof(reply))==STORE_OK);
    const std::string legacy=reply;
    const unsigned writes=f.writes;
    const uint32_t valid[]={0u,0x00086710u,0x001a84d2u,0x001ac4d2u,0x003d09c4u,0x00134000u};
    for (uint32_t word : valid) {
        info.c3_probe_present=true; info.c3_probe_word=word;
        assert(store_usb_handle_line(s,request,sizeof(request)-1,&info,reply,sizeof(reply))==STORE_OK);
        char suffix[16]{};
        std::snprintf(suffix,sizeof(suffix)," c3p1=%08x\n",static_cast<unsigned>(word));
        assert(std::string(reply)==legacy.substr(0,legacy.size()-1)+suffix);
        assert(std::strlen(reply)<=256 && f.writes==writes);
    }
    const uint32_t invalid[]={0x00400000u,0x00018000u,0x00060000u,0x00082711u,
                              1u,0x00020000u,0x00100000u,0x00200000u,0x00004000u,0x00080000u};
    for (uint32_t word : invalid) {
        info.c3_probe_word=word;
        assert(store_usb_handle_line(s,request,sizeof(request)-1,&info,reply,sizeof(reply))==STORE_INVALID);
        assert(std::strcmp(reply,"KM1 ERR STATUS\n")==0 && f.writes==writes);
    }
    info.c3_probe_present=false; info.c3_probe_word=UINT32_MAX;
    assert(store_usb_handle_line(s,request,sizeof(request)-1,&info,reply,sizeof(reply))==STORE_OK);
    assert(std::string(reply)==legacy);
    const std::string firmware(24,'f'), build(24,'b');
    info.firmware_version=firmware.c_str(); info.build_id=build.c_str();
    info.clock_quality=CLOCK_SYNCHRONIZED;
    s->record.pending_count=255; s->last_error=STORE_COMMIT_UNKNOWN;
    info.c3_probe_present=true; info.c3_probe_word=0x003d09c4u;
    assert(store_usb_handle_line(s,request,sizeof(request)-1,&info,reply,sizeof(reply))==STORE_OK);
    assert(std::strlen(reply)==250 && f.writes==writes);
}

void test_legacy_local_images_normalized_with_history() {
    Fake disk{};
    Store old{};
    const StoreRecovery first = open(disk, &old); /* Previous format: 75 total. */
    AppState active = due_state(first);
    const ClockSample at = active.clock;
    const AppEvent dose = confirmation(&old, active, at);
    AppEffects effects{};
    AppResult core = APP_INVALID;
    assert(store_apply_event(&old, &active, &dose, &at, true, &effects, &core) == STORE_OK);
    AppEvent photo{};
    assert(store_next_event_id(&old, &photo.id) == STORE_OK);
    photo.kind = EVENT_SET_IMAGE;
    photo.sender = photo.id.device;
    photo.round = active.round;
    photo.parent_revision = active.revision;
    photo.occurred_at = at;
    photo.coordinator_accepted = true;
    photo.value.image_id = 74;
    assert(store_apply_event(&old, &active, &photo, &at, false, &effects, &core) == STORE_OK);
    assert(old.record.image_count == 75 && old.record.history.image_id == 74);
    Store reopened{};
    StoreRecovery recovery{};
    for (unsigned i = 0; i < 2; ++i) {
        assert(store_open(&reopened, backend(disk), kDevice, catalog,
                          KATMED_STANDARD_IMAGE_COUNT, &recovery) == STORE_OK);
        assert(!recovery.catalog_mismatch && recovery.pending_count == 1);
        assert(recovery.has_last_confirmation && recovery.last_confirmation_id.sequence == dose.id.sequence);
    }
    assert(reopened.record.image_count == KATMED_STANDARD_IMAGE_COUNT);
    AppState resumed = reopened.record.history;
    assert(resumed.image_count == KATMED_STANDARD_IMAGE_COUNT && resumed.image_id == 0);
    assert(resumed.settings.image_seconds == active.settings.image_seconds &&
           resumed.settings.medication_seconds == active.settings.medication_seconds &&
           resumed.settings.rotation == active.settings.rotation &&
           resumed.revision.number == active.revision.number);
    assert(store_next_event_id(&reopened, &photo.id) == STORE_OK);
    photo.sender = photo.id.device;
    photo.parent_revision = resumed.revision;
    photo.value.image_id = 1;
    assert(store_apply_event(&reopened, &resumed, &photo, &at, false, &effects, &core) == STORE_OK);
    assert(reopened.record.history.image_count == reopened.record.image_count &&
           reopened.record.history.image_id == 1 && reopened.record.pending_count == 1);
    assert(reopened.record.last_confirmation.id.sequence == dose.id.sequence);
    std::puts("Legacy local image count: two opens and a durable event preserve history and pending dose PASS");
}

int main(int argc, char **argv) {
    for (unsigned i=0;i<sizeof(catalog);++i) catalog[i]=static_cast<uint8_t>(i+1);
    if (argc == 2 && !std::strcmp(argv[1], "legacy-local-images")) {
        test_legacy_local_images_normalized_with_history();
        return 0;
    }
    if (argc == 2 && !std::strcmp(argv[1], "offline-manual-codec")) {
        test_offline_manual_intent_codec();
        return 0;
    }
    assert(argc == 1);
    test_night_policy_contacts();
    test_display_local_copy_and_v13();
    test_explicit_network_modes();
    test_setup_exit_intent_codec();
    test_missing_and_local();
    test_legacy_local_images_normalized_with_history();
    test_orientation_override_migration();
    test_language_reboot_and_factory_default();
    test_v8_mesh_name_migration_past_999();
    test_corrupt_legacy_future();
    test_commit_matrix();
    test_history_survives_later_boot_state_commit();
    test_manual_intent_migration_and_clear();
    test_offline_manual_intent_codec();
    test_boundaries_and_no_tick_writes();
    test_full_record_reopens();
    test_usb();
    test_usb_c3_probe_status();
    std::puts("store host matrix passed");
}
