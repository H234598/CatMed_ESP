#include "katmed_store.h"

#include <cstdio>
#include <cstring>
#include <new>
#include <inttypes.h>

#ifdef ESP_PLATFORM
#include "esp_rom_crc.h"
#else
#include <zlib.h>
#endif

namespace {
constexpr uint8_t kMagic[4] = {'K', 'M', 'S', 'T'};
/* v11 appends one local language byte after the unchanged v10 payload.
 * Versions 8 and 9 were never an on-device release. */
constexpr uint16_t kCurrentVersion = 16;
constexpr size_t kHeaderSize = 12;

uint32_t checksum(const uint8_t *data, size_t length) {
#ifdef ESP_PLATFORM
    return esp_rom_crc32_le(0, data, length);
#else
    return static_cast<uint32_t>(crc32(0, data, length));
#endif
}

struct Writer {
    uint8_t *data;
    size_t capacity;
    size_t position = 0;
    bool good = true;
    void u8(uint8_t value) { if (position >= capacity) { good = false; return; } data[position++] = value; }
    void u16(uint16_t value) { u8(static_cast<uint8_t>(value)); u8(static_cast<uint8_t>(value >> 8)); }
    void u32(uint32_t value) { for (unsigned i = 0; i < 4; ++i) u8(static_cast<uint8_t>(value >> (8 * i))); }
    void u64(uint64_t value) { for (unsigned i = 0; i < 8; ++i) u8(static_cast<uint8_t>(value >> (8 * i))); }
    void i64(int64_t value) { u64(static_cast<uint64_t>(value)); }
    void boolean(bool value) { u8(value ? 1 : 0); }
    void bytes(const uint8_t *value, size_t length) { for (size_t i = 0; i < length; ++i) u8(value[i]); }
};

struct Reader {
    const uint8_t *data;
    size_t length;
    size_t position = 0;
    bool good = true;
    uint8_t u8() { if (position >= length) { good = false; return 0; } return data[position++]; }
    uint16_t u16() { uint16_t v = 0; for (unsigned i = 0; i < 2; ++i) v |= uint16_t(u8()) << (8 * i); return v; }
    uint32_t u32() { uint32_t v = 0; for (unsigned i = 0; i < 4; ++i) v |= uint32_t(u8()) << (8 * i); return v; }
    uint64_t u64() { uint64_t v = 0; for (unsigned i = 0; i < 8; ++i) v |= uint64_t(u8()) << (8 * i); return v; }
    int64_t i64() { return static_cast<int64_t>(u64()); }
    bool boolean() { const uint8_t v = u8(); if (v > 1) good = false; return v == 1; }
    void bytes(uint8_t *value, size_t count) { for (size_t i = 0; i < count; ++i) value[i] = u8(); }
};

void put_id(Writer &w, EventId v) { w.u64(v.device); w.u64(v.epoch); w.u64(v.sequence); }
EventId get_id(Reader &r) { EventId v{}; v.device=r.u64(); v.epoch=r.u64(); v.sequence=r.u64(); return v; }
void put_round(Writer &w, AlarmRoundId v) { put_id(w,v.origin); w.u64(v.ordinal); }
AlarmRoundId get_round(Reader &r) { AlarmRoundId v{}; v.origin=get_id(r); v.ordinal=r.u64(); return v; }
void put_revision(Writer &w, StateRevision v) { w.u64(v.number); w.u64(v.coordinator); }
StateRevision get_revision(Reader &r) { StateRevision v{}; v.number=r.u64(); v.coordinator=r.u64(); return v; }
void put_clock(Writer &w, ClockSample v) {
    w.u64(v.monotonic_ms); w.u64(v.domain); w.i64(v.utc_ms); w.boolean(v.utc_valid); w.u8(static_cast<uint8_t>(v.quality));
}
ClockSample get_clock(Reader &r) {
    ClockSample v{}; v.monotonic_ms=r.u64(); v.domain=r.u64(); v.utc_ms=r.i64(); v.utc_valid=r.boolean();
    v.quality=static_cast<ClockQuality>(r.u8()); return v;
}
void put_instant(Writer &w, UtcInstant v) { w.boolean(v.valid); w.i64(v.ms); }
UtcInstant get_instant(Reader &r) { UtcInstant v{}; v.valid=r.boolean(); v.ms=r.i64(); return v; }
void put_settings(Writer &w, SharedSettings v) {
    w.u32(v.medication_seconds); w.u32(v.image_seconds); w.u8(static_cast<uint8_t>(v.rotation)); put_revision(w,v.revision);
}
SharedSettings get_settings(Reader &r) {
    SharedSettings v{}; v.medication_seconds=r.u32(); v.image_seconds=r.u32();
    v.rotation=static_cast<RotationMode>(r.u8()); v.revision=get_revision(r); return v;
}
void put_state(Writer &w, const AppState &s) {
    w.u32(s.schema_version); put_settings(w,s.settings); put_revision(w,s.revision);
    put_round(w,s.round); w.boolean(s.alarm_active); w.u8(static_cast<uint8_t>(s.start_reason));
    put_clock(w,s.clock); put_clock(w,s.countdown_started); put_id(w,s.countdown_origin);
    w.boolean(s.has_time_sync); put_clock(w,s.last_time_sync); put_id(w,s.last_time_sync_id);
    w.u64(s.deadline.regular_monotonic_ms); w.u64(s.deadline.effective_monotonic_ms);
    put_instant(w,s.deadline.regular_utc); put_instant(w,s.deadline.effective_utc); w.boolean(s.deadline.night_advanced);
    w.boolean(s.has_last_confirmation); put_id(w,s.last_confirmation_id);
    put_round(w,s.last_confirmed_round); put_clock(w,s.last_confirmation); put_clock(w,s.last_settings_change);
    w.u32(s.image_id); w.u32(s.image_count); w.u64(s.image_remaining_ms);
    w.boolean(s.image_due_pending); w.boolean(s.confirmation_pending_sync);
    w.boolean(s.divergent); w.boolean(s.catalog_mismatch); w.bytes(s.catalog_id,KATMED_CATALOG_BYTES);
    for (EventId id : s.recent_events) put_id(w,id);
    w.u8(s.recent_event_count); w.u8(s.recent_event_next);
}
AppState get_state(Reader &r) {
    AppState s{};
    s.schema_version=r.u32(); s.settings=get_settings(r); s.revision=get_revision(r);
    s.round=get_round(r); s.alarm_active=r.boolean(); s.start_reason=static_cast<StartReason>(r.u8());
    s.clock=get_clock(r); s.countdown_started=get_clock(r); s.countdown_origin=get_id(r);
    s.has_time_sync=r.boolean(); s.last_time_sync=get_clock(r); s.last_time_sync_id=get_id(r);
    s.deadline.regular_monotonic_ms=r.u64(); s.deadline.effective_monotonic_ms=r.u64();
    s.deadline.regular_utc=get_instant(r); s.deadline.effective_utc=get_instant(r); s.deadline.night_advanced=r.boolean();
    s.has_last_confirmation=r.boolean(); s.last_confirmation_id=get_id(r);
    s.last_confirmed_round=get_round(r); s.last_confirmation=get_clock(r); s.last_settings_change=get_clock(r);
    s.image_id=r.u32(); s.image_count=r.u32(); s.image_remaining_ms=r.u64();
    s.image_due_pending=r.boolean(); s.confirmation_pending_sync=r.boolean();
    s.divergent=r.boolean(); s.catalog_mismatch=r.boolean(); r.bytes(s.catalog_id,KATMED_CATALOG_BYTES);
    for (EventId &id : s.recent_events) id=get_id(r);
    s.recent_event_count=r.u8(); s.recent_event_next=r.u8();
    return s;
}
void put_pending(Writer &w, StorePendingConfirm p) {
    put_id(w,p.id); w.u64(p.sender); put_round(w,p.round);
    put_revision(w,p.parent_revision); put_clock(w,p.occurred_at);
}
StorePendingConfirm get_pending(Reader &r) {
    StorePendingConfirm p{}; p.id=get_id(r); p.sender=r.u64(); p.round=get_round(r);
    p.parent_revision=get_revision(r); p.occurred_at=get_clock(r); return p;
}
void put_confirmation(Writer &w, const StoreConfirmationHistory &h) {
    w.boolean(h.valid); put_id(w,h.id); put_round(w,h.round); put_clock(w,h.occurred_at);
}
StoreConfirmationHistory get_confirmation(Reader &r) {
    StoreConfirmationHistory h{};
    h.valid=r.boolean(); h.id=get_id(r); h.round=get_round(r); h.occurred_at=get_clock(r);
    return h;
}
void put_manual_intent(Writer &w, const StoreManualIntent &v, uint16_t version) {
    /* v16 uses the existing Boolean byte, so provenance costs no flash bytes. */
    w.u8(v.pending ? (version >= 16 && v.offline_local ? 2u : 1u) : 0u);
    w.u8(v.hour); w.u8(v.minute);
    put_instant(w,v.regular_utc); put_instant(w,v.effective_utc);
    put_revision(w,v.revision); put_id(w,v.source);
    w.bytes(v.bound_group,sizeof(v.bound_group));
}

void put_mesh_name_entry(Writer &w, StoreMeshNameEntry v) {
    w.u64(v.device); w.u16(v.index);
}
StoreManualIntent get_manual_intent(Reader &r, uint16_t version) {
    StoreManualIntent v{};
    const uint8_t kind=r.u8();
    if (kind > (version >= 16 ? 2u : 1u)) r.good=false;
    v.pending=kind!=0; v.offline_local=kind==2;
    v.hour=r.u8(); v.minute=r.u8();
    v.regular_utc=get_instant(r); v.effective_utc=get_instant(r);
    v.revision=get_revision(r); v.source=get_id(r);
    r.bytes(v.bound_group,sizeof(v.bound_group));
    return v;
}
StoreConfirmationHistory confirmation_from_state(const AppState &s) {
    StoreConfirmationHistory h{};
    if (s.has_last_confirmation) {
        h.valid=true; h.id=s.last_confirmation_id;
        h.round=s.last_confirmed_round; h.occurred_at=s.last_confirmation;
    }
    return h;
}

bool valid_id(EventId id) { return id.device != 0 && id.epoch != 0 && id.sequence != 0; }
bool same_id(EventId a, EventId b) { return a.device==b.device && a.epoch==b.epoch && a.sequence==b.sequence; }
bool same_round(AlarmRoundId a, AlarmRoundId b) {
    return same_id(a.origin,b.origin) && a.ordinal==b.ordinal;
}
bool same_clock(ClockSample a, ClockSample b) {
    return a.monotonic_ms==b.monotonic_ms && a.domain==b.domain &&
           a.utc_ms==b.utc_ms && a.utc_valid==b.utc_valid && a.quality==b.quality;
}
bool same_pending(StorePendingConfirm a, StorePendingConfirm b) {
    return same_id(a.id,b.id) && a.sender==b.sender && same_round(a.round,b.round) &&
           a.parent_revision.number==b.parent_revision.number &&
           a.parent_revision.coordinator==b.parent_revision.coordinator &&
           same_clock(a.occurred_at,b.occurred_at);
}
bool valid_clock(ClockSample c);
bool valid_pending(StorePendingConfirm p) {
    return valid_id(p.id) && p.sender==p.id.device && valid_id(p.round.origin) &&
           p.round.ordinal!=0 && p.parent_revision.coordinator!=0 &&
           valid_clock(p.occurred_at);
}
bool valid_clock(ClockSample c) {
    LocalDateTime local{};
    return c.domain != 0 && c.quality >= CLOCK_UNAVAILABLE && c.quality <= CLOCK_SYNCHRONIZED &&
           ((!c.utc_valid && c.utc_ms == 0 && c.quality == CLOCK_UNAVAILABLE) ||
            (c.utc_valid && c.quality != CLOCK_UNAVAILABLE &&
             app_berlin_local_time(c.utc_ms,&local)==APP_OK));
}
bool explicit_offline(const StoreRecord &record) {
    return record.provision.configured && record.provision.network_mode==STORE_NETWORK_OFFLINE;
}

bool local_manual_authority(const StoreManualIntent &intent, const StoreRecord &record) {
    return explicit_offline(record) && intent.source.device==record.device &&
           intent.revision.coordinator==record.device;
}

bool valid_intent(const StoreManualIntent &v, StateRevision revision, const uint8_t *group) {
    if (!v.pending) {
        if (v.offline_local || v.hour || v.minute || v.regular_utc.valid || v.regular_utc.ms ||
            v.effective_utc.valid || v.effective_utc.ms || v.revision.number ||
            v.revision.coordinator || v.source.device || v.source.epoch ||
            v.source.sequence) return false;
        for (uint8_t byte : v.bound_group) if (byte) return false;
        return true;
    }
    LocalDateTime local{};
    return v.hour<24 && v.minute<60 && v.regular_utc.valid &&
        v.effective_utc.valid && v.revision.coordinator!=0 &&
        v.revision.number==revision.number && v.revision.coordinator==revision.coordinator &&
        valid_id(v.source) &&
        app_berlin_local_time(v.regular_utc.ms,&local)==APP_OK &&
        local.hour==v.hour && local.minute==v.minute &&
        app_berlin_local_time(v.effective_utc.ms,&local)==APP_OK &&
        std::memcmp(v.bound_group,group,sizeof(v.bound_group))==0;
}
bool valid_manual_intent(const StoreManualIntent &v, const StoreRecord &record) {
    return (!v.offline_local || local_manual_authority(v,record)) &&
           valid_intent(v,record.shared.revision,record.bound_group);
}
bool mesh_name_text(uint16_t index, char out[KATMED_DEVICE_NAME_MAX]) {
    if (!out || index == 0) return false;
    const int length = std::snprintf(out, KATMED_DEVICE_NAME_MAX,
                                     "KatmedESP-%03u", static_cast<unsigned>(index));
    return length > 0 && static_cast<size_t>(length) < KATMED_DEVICE_NAME_MAX;
}

bool valid_mesh_name_entry(StoreMeshNameEntry entry) {
    return entry.device != 0 && entry.index > 0;
}

bool same_mesh_name_entry(StoreMeshNameEntry a, StoreMeshNameEntry b) {
    return a.device == b.device && a.index == b.index;
}

bool valid_mesh_names(const StoreRecord &record) {
    if (record.mesh_name_state != STORE_MESH_NAME_INITIAL &&
        record.mesh_name_state != STORE_MESH_NAME_ASSIGNED) return false;
    if (record.mesh_name_count > KATMED_MESH_NAME_MAX_ENTRIES ||
        record.mesh_name_next_index == 0 ||
        record.mesh_name_next_index > uint32_t(KATMED_MESH_NAME_MAX_INDEX) + 1u)
        return false;
    if (record.mesh_name_state == STORE_MESH_NAME_INITIAL &&
        (record.mesh_name_index != 0 ||
         std::strcmp(record.mesh_name, KATMED_DEFAULT_DEVICE_NAME) != 0)) return false;
    if (record.mesh_name_state == STORE_MESH_NAME_ASSIGNED) {
        char expected[KATMED_DEVICE_NAME_MAX] = {0};
        if (!mesh_name_text(record.mesh_name_index, expected) ||
            std::strcmp(record.mesh_name, expected) != 0) return false;
    }
    for (unsigned i = 0; i < record.mesh_name_count; ++i) {
        if (!valid_mesh_name_entry(record.mesh_names[i])) return false;
        for (unsigned j = 0; j < i; ++j) {
            if (record.mesh_names[j].device == record.mesh_names[i].device ||
                record.mesh_names[j].index == record.mesh_names[i].index)
                return false;
        }
    }
    if (record.mesh_name_state == STORE_MESH_NAME_ASSIGNED) {
        bool own = false;
        for (unsigned i = 0; i < record.mesh_name_count; ++i)
            if (record.mesh_names[i].device == record.device &&
                record.mesh_names[i].index == record.mesh_name_index) own = true;
        if (!own) return false;
    }
    return true;
}

bool valid_utf8_text(const uint8_t *bytes, size_t length);
void secure_zero(void *buffer, size_t length) {
    volatile uint8_t *p=static_cast<volatile uint8_t *>(buffer);
    while (length--) *p++=0;
}
struct StoreSecretGuard {
    StoreRecord *record;
    ~StoreSecretGuard() {
        if (!record) return;
        for (auto &profile : record->wifi_profiles)
            secure_zero(profile.password,sizeof(profile.password));
        secure_zero(record->provision.secret,sizeof(record->provision.secret));
        secure_zero(record->provision.password,sizeof(record->provision.password));
    }
};
uint32_t allocate_wifi_profile_id(StoreRecord &record) {
    if (record.next_wifi_profile_id==UINT32_MAX) return 0;
    if (!record.next_wifi_profile_id) record.next_wifi_profile_id=1;
    return record.next_wifi_profile_id++;
}
bool valid_wifi_profiles(const StoreRecord &record) {
    if (record.wifi_profile_count > KATMED_STORE_WIFI_PROFILE_MAX ||
        (record.wifi_profile_count && record.next_wifi_profile_id == 0)) return false;
    for (size_t i = 0; i < record.wifi_profile_count; ++i) {
        const StoreWifiProfile &p = record.wifi_profiles[i];
        if (!p.id || !p.priority || p.priority > record.wifi_profile_count ||
            !p.ssid_length || p.ssid_length > sizeof(p.ssid) ||
            !valid_utf8_text(p.ssid, p.ssid_length) ||
            (p.secured ? (p.password_length < 8 || p.password_length > sizeof(p.password))
                       : p.password_length != 0)) return false;
        for (size_t j = p.ssid_length; j < sizeof(p.ssid); ++j)
            if (p.ssid[j]) return false;
        for (size_t j = p.password_length; j < sizeof(p.password); ++j)
            if (p.password[j]) return false;
        for (size_t j = 0; j < i; ++j) {
            if (record.wifi_profiles[j].id == p.id ||
                record.wifi_profiles[j].priority == p.priority) return false;
        }
    }
    return true;
}
StoreManualIntent intent_from_state(const AppState &state, const StoreRecord &record) {
    StoreManualIntent intent{};
    LocalDateTime local{};
    if (state.start_reason!=START_MANUAL || state.alarm_active ||
        !state.deadline.regular_utc.valid || !state.deadline.effective_utc.valid ||
        app_berlin_local_time(state.deadline.regular_utc.ms,&local)!=APP_OK)
        return intent;
    intent.pending=true;
    intent.hour=static_cast<uint8_t>(local.hour);
    intent.minute=static_cast<uint8_t>(local.minute);
    intent.regular_utc=state.deadline.regular_utc;
    intent.effective_utc=state.deadline.effective_utc;
    intent.revision=state.settings.revision;
    intent.source=state.countdown_origin;
    std::memcpy(intent.bound_group,record.bound_group,sizeof(intent.bound_group));
    return intent;
}
bool valid_settings(SharedSettings s) {
    return s.medication_seconds != 0 && s.image_seconds != 0 &&
           s.rotation >= ROTATION_OFF && s.rotation <= ROTATION_RANDOM && s.revision.coordinator != 0;
}
bool same_settings(SharedSettings a, SharedSettings b) {
    return a.medication_seconds==b.medication_seconds && a.image_seconds==b.image_seconds &&
           a.rotation==b.rotation && a.revision.number==b.revision.number &&
           a.revision.coordinator==b.revision.coordinator;
}
bool valid_local(LocalSettings l, uint64_t device) {
    return l.device == device && l.orientation >= ORIENTATION_0 && l.orientation <= ORIENTATION_270 &&
           l.clock_style >= DIGITAL_LARGE && l.clock_style <= ANALOG;
}
bool valid_utf8_text(const uint8_t *bytes, size_t length) {
    for (size_t i=0;i<length;) {
        const uint8_t c=bytes[i];
        if (c<0x80) {
            if (c<0x20 || c==0x7f) return false;
            ++i; continue;
        }
        unsigned extra=0;
        uint32_t value=0;
        if (c>=0xc2 && c<=0xdf) { extra=1; value=c&0x1f; }
        else if (c>=0xe0 && c<=0xef) { extra=2; value=c&0x0f; }
        else if (c>=0xf0 && c<=0xf4) { extra=3; value=c&0x07; }
        else return false;
        if (i+extra>=length) return false;
        for (unsigned j=1;j<=extra;++j) {
            const uint8_t next=bytes[i+j];
            if ((next&0xc0)!=0x80) return false;
            value=(value<<6)|(next&0x3f);
        }
        if ((extra==1 && value<0x80) || (extra==2 && value<0x800) ||
            (extra==3 && value<0x10000) || value>0x10ffff ||
            (value>=0xd800 && value<=0xdfff)) return false;
        i+=extra+1;
    }
    return true;
}
bool valid_provision(const StoreProvision &p) {
    if (p.network_mode>STORE_NETWORK_OFFLINE) return false;
    if (!p.configured) {
        if (p.network_mode!=STORE_NETWORK_ONLINE || p.ssid_length != 0 || p.password_length != 0 || p.time_source_length != 0) return false;
        for (uint8_t b : p.group) if (b != 0) return false;
        for (uint8_t b : p.secret) if (b != 0) return false;
        for (uint8_t b : p.ssid) if (b != 0) return false;
        for (uint8_t b : p.password) if (b != 0) return false;
        for (uint8_t b : p.time_source) if (b != 0) return false;
        return true;
    }
    if (p.network_mode!=STORE_NETWORK_ONLINE) {
        if (p.ssid_length || p.password_length || p.time_source_length) return false;
        for (uint8_t b:p.ssid) if (b) return false;
        for (uint8_t b:p.password) if (b) return false;
        for (uint8_t b:p.time_source) if (b) return false;
        bool group=false, secret=false;
        for (uint8_t b:p.group) group |= b!=0;
        for (uint8_t b:p.secret) secret |= b!=0;
        return p.network_mode==STORE_NETWORK_OFFLINE || (group && secret);
    }
    if (p.ssid_length == 0 || p.ssid_length > sizeof(p.ssid) || p.password_length < 8 ||
        p.password_length > sizeof(p.password) || p.time_source_length == 0 ||
        p.time_source_length > sizeof(p.time_source)) return false;
    bool group_nonzero=false, secret_nonzero=false;
    for (uint8_t b : p.group) group_nonzero |= b != 0;
    for (uint8_t b : p.secret) secret_nonzero |= b != 0;
    if (!group_nonzero || !secret_nonzero) return false;
    if (!valid_utf8_text(p.ssid,p.ssid_length) ||
        !valid_utf8_text(p.password,p.password_length)) return false;
    for (size_t i=p.ssid_length;i<sizeof(p.ssid);++i) if (p.ssid[i]!=0) return false;
    for (size_t i=p.password_length;i<sizeof(p.password);++i) if (p.password[i]!=0) return false;
    for (size_t i=p.time_source_length;i<sizeof(p.time_source);++i) if (p.time_source[i]!=0) return false;
    for (size_t i=0;i<p.time_source_length;++i) {
        const uint8_t c=p.time_source[i];
        if (!((c>='A'&&c<='Z')||(c>='a'&&c<='z')||(c>='0'&&c<='9')||c=='.'||c=='-')) return false;
    }
    return true;
}

bool valid_record(const StoreRecord &v) {
    if (!katmed_display_valid(v.display) || (v.setup_requested && v.setup_dismissed)) return false;
    if ((v.last_night_copy.device || v.last_night_copy.epoch || v.last_night_copy.sequence) &&
        (!v.last_night_copy.device || !v.last_night_copy.epoch || !v.last_night_copy.sequence)) return false;
    if (v.device==0 || v.epoch==0 || v.next_sequence < 2 || !valid_settings(v.shared) ||
        !valid_local(v.local,v.device) || v.pending_count > KATMED_STORE_PENDING_MAX ||
        v.conflict_count > KATMED_STORE_CONFLICT_MAX ||
        !valid_provision(v.provision) || !valid_manual_intent(v.manual_intent,v) ||
        !valid_mesh_names(v) || !valid_wifi_profiles(v) ||
        v.language>=KATMED_LANGUAGE_COUNT) return false;
    if (v.group_origin!=STORE_GROUP_ORIGIN_UNKNOWN &&
        v.group_origin!=STORE_GROUP_ORIGIN_FRESH_UNBOUND &&
        v.group_origin!=STORE_GROUP_ORIGIN_FIRST_BOUND) return false;
    bool bound=false;
    for (uint8_t byte : v.bound_group) bound |= byte!=0;
    if ((v.group_origin==STORE_GROUP_ORIGIN_FRESH_UNBOUND &&
         (bound || (v.provision.configured && v.provision.network_mode!=STORE_NETWORK_OFFLINE))) ||
        (v.group_origin==STORE_GROUP_ORIGIN_FIRST_BOUND && !bound)) return false;
    if (v.provision.configured &&
        std::memcmp(v.provision.group,v.bound_group,sizeof(v.bound_group))!=0)
        return false;
    if (v.has_history) {
        StateSnapshot probe{};
        if (app_make_snapshot(&v.history,&v.history.clock,&probe) != APP_OK ||
            std::memcmp(v.history.catalog_id,v.catalog_id,KATMED_CATALOG_BYTES)!=0 ||
            v.history.image_count != v.image_count ||
            !same_settings(v.history.settings,v.shared)) return false;
    }
    const StoreConfirmationHistory &h=v.last_confirmation;
    if (h.valid) {
        if (!valid_id(h.id) || !valid_id(h.round.origin) || h.round.ordinal==0 ||
            !valid_clock(h.occurred_at)) return false;
    } else {
        if (h.id.device!=0 || h.id.epoch!=0 || h.id.sequence!=0 ||
            h.round.origin.device!=0 || h.round.origin.epoch!=0 ||
            h.round.origin.sequence!=0 || h.round.ordinal!=0 ||
            h.occurred_at.monotonic_ms!=0 || h.occurred_at.domain!=0 ||
            h.occurred_at.utc_ms!=0 || h.occurred_at.utc_valid ||
            h.occurred_at.quality!=CLOCK_UNAVAILABLE) return false;
    }
    if (v.has_history && v.history.has_last_confirmation) {
        if (!h.valid || !same_id(h.id,v.history.last_confirmation_id) ||
            !same_id(h.round.origin,v.history.last_confirmed_round.origin) ||
            h.round.ordinal!=v.history.last_confirmed_round.ordinal ||
            h.occurred_at.monotonic_ms!=v.history.last_confirmation.monotonic_ms ||
            h.occurred_at.domain!=v.history.last_confirmation.domain ||
            h.occurred_at.utc_ms!=v.history.last_confirmation.utc_ms ||
            h.occurred_at.utc_valid!=v.history.last_confirmation.utc_valid ||
            h.occurred_at.quality!=v.history.last_confirmation.quality) return false;
    }
    for (unsigned i=0;i<v.pending_count;++i) {
        const StorePendingConfirm &p=v.pending[i];
        if (!valid_pending(p)) return false;
        for (unsigned j=0;j<i;++j) if (same_id(v.pending[j].id,p.id)) return false;
    }
    for (unsigned i=0;i<v.conflict_count;++i) {
        const StorePendingConfirm &c=v.conflicts[i];
        if (!valid_pending(c)) return false;
        for (unsigned j=0;j<i;++j) if (same_id(v.conflicts[j].id,c.id)) return false;
        for (unsigned j=0;j<v.pending_count;++j)
            if (same_id(v.pending[j].id,c.id)) return false;
    }
    if (v.conflict_count>0 && !v.group_divergent) return false;
    return true;
}

StoreResult encode_record(const StoreRecord &v, uint8_t *bytes, size_t *length, uint16_t version=kCurrentVersion) {
    if (!valid_record(v) || !bytes || !length) return STORE_INVALID;
    Writer w{bytes,KATMED_STORE_BLOB_MAX};
    w.bytes(kMagic,4); w.u16(version); w.u16(0); w.u32(0);
    w.u64(v.device); w.u64(v.epoch); w.u64(v.next_sequence);
    w.bytes(v.catalog_id,KATMED_CATALOG_BYTES); w.u32(v.image_count);
    put_settings(w,v.shared); w.u8(static_cast<uint8_t>(v.local.orientation));
    if (version >= 2) w.u8(static_cast<uint8_t>(v.local.clock_style));
    w.u64(v.local.device); w.boolean(v.has_history);
    if (v.has_history) put_state(w,v.history);
    w.u8(v.pending_count);
    for (unsigned i=0;i<v.pending_count;++i) put_pending(w,v.pending[i]);
    if (version>=5) {
        w.u8(v.conflict_count);
        for (unsigned i=0;i<v.conflict_count;++i) put_pending(w,v.conflicts[i]);
        w.boolean(v.group_divergent);
    }
    w.boolean(v.provision.configured); w.bytes(v.provision.group,sizeof(v.provision.group));
    w.bytes(v.provision.secret,sizeof(v.provision.secret));
    w.u8(v.provision.ssid_length); w.bytes(v.provision.ssid,sizeof(v.provision.ssid));
    w.u8(v.provision.password_length); w.bytes(v.provision.password,sizeof(v.provision.password));
    w.u8(v.provision.time_source_length); w.bytes(v.provision.time_source,sizeof(v.provision.time_source));
    if (version>=4) w.bytes(v.bound_group,sizeof(v.bound_group));
    if (version>=3) put_confirmation(w,v.last_confirmation);
    if (version>=6) w.u8(static_cast<uint8_t>(v.group_origin));
    if (version>=7) put_manual_intent(w,v.manual_intent,version);
    if (version>=8) {
        w.u8(static_cast<uint8_t>(v.mesh_name_state));
        w.bytes(reinterpret_cast<const uint8_t *>(v.mesh_name), sizeof(v.mesh_name));
        w.u16(v.mesh_name_index);
        w.u8(v.mesh_name_count);
        const unsigned entry_slots=version>=9 ? KATMED_MESH_NAME_MAX_ENTRIES : 9u;
        for (unsigned i=0;i<entry_slots;++i) put_mesh_name_entry(w,v.mesh_names[i]);
        if (version>=9) w.u32(v.mesh_name_next_index);
        else w.u16(static_cast<uint16_t>(v.mesh_name_next_index));
    }
    if (version>=10) {
        w.u8(v.wifi_profile_count); w.u32(v.next_wifi_profile_id);
        for (unsigned i=0;i<v.wifi_profile_count;++i) {
            const StoreWifiProfile &p=v.wifi_profiles[i];
            w.u32(p.id); w.u8(static_cast<uint8_t>(p.priority));
            w.u8(p.ssid_length); w.bytes(p.ssid,sizeof(p.ssid));
            w.boolean(p.secured); w.u8(p.password_length); w.bytes(p.password,sizeof(p.password));
        }
    }
    if (version>=11) w.u8(v.language);
    if (version>=12) {
        w.u8(v.provision.network_mode);
        /* v15 reuses the existing byte; the bounded 4096-byte blob does not grow. */
        if (version>=15) w.u8((v.setup_requested ? 1u : 0u) | (v.setup_dismissed ? 2u : 0u));
        else w.boolean(v.setup_requested);
    }
    if (version>=13) w.boolean(v.orientation_manual);
    if (version>=14) {
        // Four packed bytes preserve the existing 4096-byte maximum, including
        // the 24-byte durable operation ID. Reserved bits stay canonical zero.
        w.u8(uint8_t(v.display.brightness | (v.display.night_enabled ? 128u : 0u)));
        const uint32_t times=uint32_t(v.display.night_start)|(uint32_t(v.display.night_end)<<11);
        w.u8(uint8_t(times));w.u8(uint8_t(times>>8));w.u8(uint8_t(times>>16));
        put_id(w,v.last_night_copy);
    }
    if (!w.good || w.position > UINT16_MAX) return STORE_FULL;
    const uint16_t n=static_cast<uint16_t>(w.position);
    bytes[6]=static_cast<uint8_t>(n); bytes[7]=static_cast<uint8_t>(n>>8);
    const uint32_t crc=checksum(bytes+kHeaderSize,n-kHeaderSize);
    for (unsigned i=0;i<4;++i) bytes[8+i]=static_cast<uint8_t>(crc>>(8*i));
    *length=n; return STORE_OK;
}

StoreResult decode_record(const uint8_t *bytes, size_t length, StoreRecord *out) {
    if (!bytes || !out || length < kHeaderSize || length > KATMED_STORE_BLOB_MAX) return STORE_CORRUPT;
    Reader r{bytes,length};
    uint8_t magic[4]; r.bytes(magic,4);
    const uint16_t version=r.u16(); const uint16_t stated_length=r.u16(); const uint32_t crc=r.u32();
    if (std::memcmp(magic,kMagic,4)!=0 || stated_length!=length) return STORE_CORRUPT;
    if (version<1 || version>kCurrentVersion) return STORE_UNSUPPORTED;
    if (crc!=checksum(bytes+kHeaderSize,length-kHeaderSize)) return STORE_CORRUPT;
    /* store_open supplies its already allocated staged record. Keeping a
     * second StoreRecord here exhausts the C3 main stack when history is
     * validated by app_make_snapshot during a pending-confirmation reboot. */
    StoreRecord &v=*out;
    v={};
    v.display=katmed_display_defaults();
    const auto corrupt=[out]() {
        *out=StoreRecord{}; /* Do not retain a partially decoded record. */
        return STORE_CORRUPT;
    };
    v.device=r.u64(); v.epoch=r.u64(); v.next_sequence=r.u64();
    r.bytes(v.catalog_id,KATMED_CATALOG_BYTES); v.image_count=r.u32();
    v.shared=get_settings(r); v.local.orientation=static_cast<Orientation>(r.u8());
    v.local.clock_style=version==1 ? DIGITAL_LARGE : static_cast<ClockStyle>(r.u8());
    if (v.local.clock_style< DIGITAL_LARGE || v.local.clock_style>ANALOG) v.local.clock_style=DIGITAL_LARGE;
    v.local.device=r.u64(); v.has_history=r.boolean();
    if (v.has_history) v.history=get_state(r);
    v.pending_count=r.u8();
    if (v.pending_count>KATMED_STORE_PENDING_MAX) return corrupt();
    for (unsigned i=0;i<v.pending_count;++i) v.pending[i]=get_pending(r);
    if (version>=5) {
        v.conflict_count=r.u8();
        if (v.conflict_count>KATMED_STORE_CONFLICT_MAX) return corrupt();
        for (unsigned i=0;i<v.conflict_count;++i) v.conflicts[i]=get_pending(r);
        v.group_divergent=r.boolean();
    } else if (v.has_history) {
        v.group_divergent=v.history.divergent;
    }
    v.provision.configured=r.boolean(); r.bytes(v.provision.group,sizeof(v.provision.group));
    r.bytes(v.provision.secret,sizeof(v.provision.secret));
    v.provision.ssid_length=r.u8(); r.bytes(v.provision.ssid,sizeof(v.provision.ssid));
    v.provision.password_length=r.u8(); r.bytes(v.provision.password,sizeof(v.provision.password));
    v.provision.time_source_length=r.u8(); r.bytes(v.provision.time_source,sizeof(v.provision.time_source));
    if (version>=4) r.bytes(v.bound_group,sizeof(v.bound_group));
    else if (v.provision.configured)
        std::memcpy(v.bound_group,v.provision.group,sizeof(v.bound_group));
    if (version>=3) v.last_confirmation=get_confirmation(r);
    else if (v.has_history && v.history.has_last_confirmation)
        v.last_confirmation=confirmation_from_state(v.history);
    else if (v.pending_count>0) {
        const StorePendingConfirm &last=v.pending[v.pending_count-1];
        v.last_confirmation={true,last.id,last.round,last.occurred_at};
    }
    if (version>=6) v.group_origin=static_cast<StoreGroupOrigin>(r.u8());
    if (version>=7) v.manual_intent=get_manual_intent(r,version);
    else if (v.has_history) v.manual_intent=intent_from_state(v.history,v);
    std::snprintf(v.mesh_name, sizeof(v.mesh_name), "%s", KATMED_DEFAULT_DEVICE_NAME);
    v.mesh_name_state=STORE_MESH_NAME_INITIAL;
    v.mesh_name_next_index=1;
    if (version>=8) {
        v.mesh_name_state=static_cast<StoreMeshNameState>(r.u8());
        r.bytes(reinterpret_cast<uint8_t *>(v.mesh_name), sizeof(v.mesh_name));
        v.mesh_name_index=r.u16();
        v.mesh_name_count=r.u8();
        const unsigned entry_slots=version>=9 ? KATMED_MESH_NAME_MAX_ENTRIES : 9u;
        for (unsigned i=0;i<entry_slots;++i)
            v.mesh_names[i]={r.u64(),r.u16()};
        v.mesh_name_next_index=version>=9 ? r.u32() : r.u16();
    }
    if (version>=10) {
        v.wifi_profile_count=r.u8(); v.next_wifi_profile_id=r.u32();
        if (v.wifi_profile_count>KATMED_STORE_WIFI_PROFILE_MAX) return corrupt();
        for (unsigned i=0;i<v.wifi_profile_count;++i) {
            StoreWifiProfile &p=v.wifi_profiles[i];
            p.id=r.u32(); p.priority=r.u8(); p.ssid_length=r.u8();
            r.bytes(p.ssid,sizeof(p.ssid)); p.secured=r.boolean();
            p.password_length=r.u8(); r.bytes(p.password,sizeof(p.password));
        }
    } else if (v.provision.configured) {
        StoreWifiProfile &p=v.wifi_profiles[0];
        p.id=1; p.priority=1; p.ssid_length=v.provision.ssid_length;
        std::memcpy(p.ssid,v.provision.ssid,sizeof(p.ssid));
        p.password_length=v.provision.password_length;
        std::memcpy(p.password,v.provision.password,sizeof(p.password));
        p.secured=p.password_length!=0; v.wifi_profile_count=1; v.next_wifi_profile_id=2;
    }
    if (version>=11) v.language=r.u8();
    if (version>=12) {
        v.provision.network_mode=r.u8();
        if (version>=15) {
            const uint8_t setup_flags=r.u8();
            if (setup_flags & ~3u) return corrupt();
            v.setup_requested=(setup_flags & 1u)!=0;
            v.setup_dismissed=(setup_flags & 2u)!=0;
        } else v.setup_requested=r.boolean();
    }
    if (version>=13) v.orientation_manual=r.boolean();
    if (version>=14) {
        const uint8_t flags=r.u8();v.display.brightness=flags&127u;
        v.display.night_enabled=(flags&128u)!=0;
        uint32_t times=r.u8();times|=uint32_t(r.u8())<<8;times|=uint32_t(r.u8())<<16;
        if (times>>22) return corrupt();
        v.display.night_start=uint16_t(times&2047u);v.display.night_end=uint16_t(times>>11);
        v.last_night_copy=get_id(r);
        if ((v.last_night_copy.device || v.last_night_copy.epoch || v.last_night_copy.sequence) &&
            (!v.last_night_copy.device || !v.last_night_copy.epoch || !v.last_night_copy.sequence)) return corrupt();
    }
    if (v.language>=KATMED_LANGUAGE_COUNT) return corrupt();
    if (!r.good || r.position!=length || !valid_record(v)) return corrupt();
    /* A never-bound device could only accept this due locally. Bound legacy
     * records lack that proof even when the source and coordinator are self. */
    if (version<16 && v.group_origin==STORE_GROUP_ORIGIN_FRESH_UNBOUND &&
        v.manual_intent.pending && local_manual_authority(v.manual_intent,v))
        v.manual_intent.offline_local=true;
    return STORE_OK;
}

StoreResult write_record(Store *store, const StoreRecord &next) {
    size_t length=0;
    const StoreResult encoded=encode_record(next,store->scratch,&length);
    if (encoded!=STORE_OK) return store->last_error=encoded;
    const StoreResult written=store->backend.write_commit(store->backend.context,store->scratch,length);
    std::memset(store->scratch,0,sizeof(store->scratch));
    if (written!=STORE_OK) {
        if (store->backend_commit_failures!=UINT32_MAX) ++store->backend_commit_failures;
        store->uncertain=true;
        return store->last_error=written;
    }
    if (store->record.wifi_profile_count!=next.wifi_profile_count ||
        std::memcmp(store->record.wifi_profiles,next.wifi_profiles,sizeof(next.wifi_profiles)))
        ++store->wifi_revision;
    store->record=next;
    store->last_error=STORE_OK;
    return STORE_OK;
}

bool ready(const Store *store) { return store && store->open && !store->uncertain; }

constexpr uint8_t kOfflineMagic[]={'K','M','O','F'};
constexpr uint16_t kOfflineVersion=1;
constexpr uint16_t kOfflineIntentEncoding=16;
constexpr uint8_t kLocalGroup[16]={};

bool offline_valid(const StoreOfflineRecord &value, uint64_t device) {
    const auto &s=value.settings;
    const auto &confirmation=value.last_confirmation;
    const auto &intent=value.manual_intent;
    return device && s.revision.coordinator==device && s.medication_seconds &&
        s.image_seconds && s.rotation>=ROTATION_OFF && s.rotation<=ROTATION_RANDOM &&
        valid_intent(intent,s.revision,kLocalGroup) &&
        (!intent.pending || (intent.offline_local && intent.source.device==device)) &&
        (confirmation.valid
          ? valid_id(confirmation.id) && confirmation.id.device==device &&
            valid_id(confirmation.round.origin) && confirmation.round.origin.device==device &&
            confirmation.round.ordinal && valid_clock(confirmation.occurred_at)
          : same_id(confirmation.id,EventId{}) && same_round(confirmation.round,AlarmRoundId{}) &&
            same_clock(confirmation.occurred_at,ClockSample{}));
}

StoreResult decode_offline(const uint8_t *bytes, size_t length, uint64_t device,
                           StoreOfflineRecord &value) {
    if (!bytes || length<kHeaderSize || std::memcmp(bytes,kOfflineMagic,sizeof(kOfflineMagic)))
        return STORE_CORRUPT;
    Reader reader{bytes,length};
    reader.position=sizeof(kOfflineMagic);
    if (reader.u16()!=kOfflineVersion) return STORE_UNSUPPORTED;
    if (length!=KATMED_STORE_OFFLINE_BLOB_SIZE || reader.u16()!=length ||
        reader.u32()!=checksum(bytes+kHeaderSize,length-kHeaderSize) ||
        reader.u64()!=device) return STORE_CORRUPT;
    StoreOfflineRecord parsed{};
    parsed.settings=get_settings(reader);
    parsed.manual_intent=get_manual_intent(reader,kOfflineIntentEncoding);
    parsed.last_confirmation=get_confirmation(reader);
    if (!reader.good || reader.position!=length || !offline_valid(parsed,device))
        return STORE_CORRUPT;
    value=parsed;
    return STORE_OK;
}

StoreResult read_offline(Store *store, StoreOfflineRecord &out) {
    uint8_t bytes[KATMED_STORE_OFFLINE_BLOB_SIZE];
    size_t length=sizeof(bytes);
    const StoreBackend &backend=store->offline_backend;
    const StoreResult read=backend.read(backend.context,bytes,&length);
    return read==STORE_OK ? decode_offline(bytes,length,store->record.device,out) : read;
}

StoreResult write_offline(Store *store, const StoreOfflineRecord &value) {
    uint8_t bytes[KATMED_STORE_OFFLINE_BLOB_SIZE];
    if (!offline_valid(value,store->record.device)) return STORE_INVALID;
    Writer writer{bytes,sizeof(bytes)};
    writer.position=kHeaderSize;
    writer.u64(store->record.device);
    put_settings(writer,value.settings);
    put_manual_intent(writer,value.manual_intent,kOfflineIntentEncoding);
    put_confirmation(writer,value.last_confirmation);
    if (!writer.good || writer.position!=sizeof(bytes)) return STORE_FULL;
    Writer header{bytes,kHeaderSize};
    header.bytes(kOfflineMagic,sizeof(kOfflineMagic));
    header.u16(kOfflineVersion);
    header.u16(sizeof(bytes));
    header.u32(checksum(bytes+kHeaderSize,sizeof(bytes)-kHeaderSize));
    const StoreBackend &backend=store->offline_backend;
    store->offline_status=backend.write_commit(backend.context,bytes,sizeof(bytes));
    if (store->offline_status==STORE_OK) store->offline=value;
    return store->offline_status;
}

StoreOfflineRecord initial_offline(const StoreRecord &source, bool continue_offline) {
    StoreOfflineRecord local{};
    local.settings=source.shared;
    local.settings.revision={0,source.device};
    if (source.group_origin==STORE_GROUP_ORIGIN_FRESH_UNBOUND &&
        source.last_confirmation.valid && !source.pending_count &&
        source.last_confirmation.id.device==source.device &&
        source.last_confirmation.round.origin.device==source.device)
        local.last_confirmation=source.last_confirmation;
    if (continue_offline && source.manual_intent.offline_local) {
        local.manual_intent=source.manual_intent;
        local.manual_intent.revision=local.settings.revision;
        std::memset(local.manual_intent.bound_group,0,sizeof(local.manual_intent.bound_group));
    }
    return local;
}

void stage_provision(Store *store, const StoreProvision &provision) {
    store->staged=store->record;
    store->staged.provision=provision;
    store->staged.setup_requested=false;
    store->staged.setup_dismissed=false;
    /* Ending explicit Offline also ends its local scheduling authority. */
    if (!explicit_offline(store->staged) && store->staged.manual_intent.offline_local)
        store->staged.manual_intent=StoreManualIntent{};
}

/* The blob has one historical state and bounded pending/conflict journals, but
 * no second group's archive. Refuse a domain switch while there is any
 * durable group-related information instead of silently deleting it. */
bool has_group_state(const StoreRecord &record) {
    const SharedSettings defaults=app_default_settings();
    return record.has_history || record.pending_count>0 || record.conflict_count>0 ||
           record.group_divergent ||
           record.last_confirmation.valid ||
           record.shared.medication_seconds!=defaults.medication_seconds ||
           record.shared.image_seconds!=defaults.image_seconds ||
           record.shared.rotation!=defaults.rotation ||
           record.shared.revision.number!=0 ||
           record.shared.revision.coordinator!=record.device;
}

const char *error_token(StoreResult result) {
    switch (result) {
    case STORE_OK: return "OK";
    case STORE_NOT_FOUND: return "NOT_FOUND";
    case STORE_INVALID: return "INVALID";
    case STORE_CORRUPT: return "CORRUPT";
    case STORE_UNSUPPORTED: return "UNSUPPORTED";
    case STORE_FULL: return "FULL";
    case STORE_IO: return "IO";
    case STORE_COMMIT_UNKNOWN: return "COMMIT_UNKNOWN";
    case STORE_DUPLICATE: return "DUPLICATE";
    case STORE_STALE: return "STALE";
    case STORE_UNAVAILABLE: return "UNAVAILABLE";
    }
    return "UNKNOWN";
}
void hex_encode(const uint8_t *bytes, size_t n, char *out) {
    static const char h[]="0123456789abcdef";
    for (size_t i=0;i<n;++i) { out[2*i]=h[bytes[i]>>4]; out[2*i+1]=h[bytes[i]&15]; }
    out[2*n]='\0';
}
int nibble(char c) {
    if (c>='0'&&c<='9') return c-'0';
    if (c>='a'&&c<='f') return c-'a'+10;
    if (c>='A'&&c<='F') return c-'A'+10;
    return -1;
}
bool parse_hex(const char *text, size_t n, uint8_t *out, size_t capacity, size_t *decoded) {
    if ((n&1)!=0 || n/2>capacity) return false;
    for (size_t i=0;i<n/2;++i) {
        const int hi=nibble(text[2*i]), lo=nibble(text[2*i+1]);
        if (hi<0 || lo<0) return false;
        out[i]=static_cast<uint8_t>((hi<<4)|lo);
    }
    *decoded=n/2;
    return true;
}
bool token_safe(const char *value) {
    if (!value) return false;
    const size_t n=std::strlen(value);
    if (n==0 || n>24) return false;
    for (size_t i=0;i<n;++i) {
        const char c=value[i];
        if (!((c>='A'&&c<='Z')||(c>='a'&&c<='z')||(c>='0'&&c<='9')||
              c=='.'||c=='-'||c=='_'||c=='+')) return false;
    }
    return true;
}
StoreResult make_reply(char *out, size_t capacity, const char *text) {
    if (!out || capacity==0) return STORE_INVALID;
    const size_t n=std::strlen(text);
    if (n>=capacity || n>KATMED_STORE_USB_REPLY_MAX) return STORE_FULL;
    std::memcpy(out,text,n+1);
    return STORE_OK;
}
} // namespace

extern "C" {

/* The external host bridge migrates older records to the current canonical
 * encoding. Raw legacy capsules remain rejected by firmware. */
bool store_import_blob_group(const uint8_t *bytes, size_t length,
                             uint8_t group[16]) {
    if (!bytes || length < 20 || length > KATMED_STORE_BLOB_MAX ||
        bytes[4] != kCurrentVersion || bytes[5] != 0) return false;
    StoreRecord *record = new (std::nothrow) StoreRecord{};
    uint8_t *canonical = new (std::nothrow) uint8_t[KATMED_STORE_BLOB_MAX];
    if (!record || !canonical) {
        delete record; delete[] canonical; return false;
    }
    size_t canonical_length = 0;
    const bool ok = decode_record(bytes, length, record) == STORE_OK &&
        encode_record(*record, canonical, &canonical_length) == STORE_OK &&
        canonical_length == length &&
        std::memcmp(bytes, canonical, length) == 0;
    if (ok && group) std::memcpy(group, record->provision.group, 16);
    std::memset(record, 0, sizeof(*record));
    std::memset(canonical, 0, KATMED_STORE_BLOB_MAX);
    delete record; delete[] canonical;
    return ok;
}

bool store_import_blob_valid(const uint8_t *bytes, size_t length) {
    return store_import_blob_group(bytes, length, nullptr);
}

bool store_diagnostics(const Store *store, StoreDiagnostics *out) {
    if (!store || !out || !store->open) return false;
    *out={store->backend_read_failures,store->decoded_load_failures,
          store->backend_commit_failures};
    return true;
}

static StoreResult open_store(Store *store, StoreBackend backend, StoreBackend offline,
    uint64_t device, const uint8_t catalog_id[KATMED_CATALOG_BYTES], uint32_t image_count,
    StoreRecovery *recovery) {
    if (!store || !backend.read || !backend.write_commit || !catalog_id || !recovery || device==0)
        return STORE_INVALID;
    *store=Store{};
    store->backend=backend;
    store->offline_backend=offline;
    store->current_image_count=image_count;
    std::memcpy(store->current_catalog,catalog_id,KATMED_CATALOG_BYTES);
    size_t length=sizeof(store->scratch);
    const StoreResult read=backend.read(backend.context,store->scratch,&length);
    if (read==STORE_NOT_FOUND) {
        StoreRecord &r=store->staged;
        r.display=katmed_display_defaults();
        r.device=device; r.epoch=1; r.next_sequence=2;
        r.group_origin=STORE_GROUP_ORIGIN_FRESH_UNBOUND;
        r.image_count=image_count;
        std::memcpy(r.catalog_id,catalog_id,KATMED_CATALOG_BYTES);
        r.shared=app_default_settings();
        r.shared.revision.coordinator=device;
        r.local={ORIENTATION_0,DIGITAL_LARGE,device};
        std::snprintf(r.mesh_name, sizeof(r.mesh_name), "%s", KATMED_DEFAULT_DEVICE_NAME);
        r.mesh_name_state=STORE_MESH_NAME_INITIAL;
        r.mesh_name_next_index=1;
        const StoreResult committed=write_record(store,r);
        if (committed!=STORE_OK) return committed;
    } else if (read==STORE_OK) {
        const StoreResult decoded=decode_record(store->scratch,length,&store->staged);
        std::memset(store->scratch,0,sizeof(store->scratch));
        if (decoded!=STORE_OK || store->staged.device!=device ||
            store->staged.epoch==UINT64_MAX) {
            if (store->decoded_load_failures!=UINT32_MAX) ++store->decoded_load_failures;
            return store->last_error=decoded!=STORE_OK ? decoded :
                (store->staged.device!=device ? STORE_CORRUPT : STORE_FULL);
        }
        const bool same_catalog = std::memcmp(store->staged.catalog_id, catalog_id,
                                              KATMED_CATALOG_BYTES) == 0;
        if (same_catalog && katmed_legacy_image_count(image_count, store->staged.image_count)) {
            store->staged.image_count = image_count;
            if (store->staged.has_history) {
                auto &history = store->staged.history;
                history.image_count = image_count;
                if (history.image_id >= image_count) history.image_id = 0;
            }
        }
        store->catalog_mismatch = !same_catalog || store->staged.image_count != image_count;
        ++store->staged.epoch;
        store->staged.next_sequence=2;
        const StoreResult committed=write_record(store,store->staged);
        if (committed!=STORE_OK) return committed;
    } else {
        if (store->backend_read_failures!=UINT32_MAX) ++store->backend_read_failures;
        std::memset(store->scratch,0,sizeof(store->scratch));
        return store->last_error=read;
    }
    store->open=true;
    /* Keep the active domain fixed until the requested mode-change reboot. */
    store->offline_active=offline.read && explicit_offline(store->record);
    if (store->offline_active) {
        store->offline_status=read_offline(store,store->offline);
        if (store->offline_status==STORE_NOT_FOUND)
            (void)write_offline(store,initial_offline(store->record,true));
        if (store->offline_status==STORE_OK && store->record.manual_intent.offline_local) {
            store->staged=store->record;
            store->staged.manual_intent=StoreManualIntent{};
            const StoreResult consumed=write_record(store,store->staged);
            if (consumed!=STORE_OK) return consumed;
        }
    }
    return store_get_active_recovery(store,recovery);
}

StoreResult store_open(Store *store, StoreBackend backend, uint64_t device,
                       const uint8_t catalog_id[KATMED_CATALOG_BYTES],
                       uint32_t image_count, StoreRecovery *recovery) {
    return open_store(store,backend,StoreBackend{},device,catalog_id,image_count,recovery);
}

StoreResult store_open_with_offline(Store *store, StoreBackend backend, StoreBackend offline,
    uint64_t device, const uint8_t catalog_id[KATMED_CATALOG_BYTES], uint32_t image_count,
    StoreRecovery *recovery) {
    if (!offline.read || !offline.write_commit) return STORE_INVALID;
    return open_store(store,backend,offline,device,catalog_id,image_count,recovery);
}

StoreResult store_get_recovery(const Store *store, StoreRecovery *recovery) {
    if (!ready(store) || !recovery) return STORE_UNAVAILABLE;
    StoreRecovery r{};
    r.shared=store->record.shared; r.local=store->record.local;
    r.boot_identity={store->record.device,store->record.epoch,1};
    if (store->record.last_confirmation.valid) {
        r.has_last_confirmation=true;
        r.last_confirmation_id=store->record.last_confirmation.id;
        r.last_confirmed_round=store->record.last_confirmation.round;
        r.last_confirmation=store->record.last_confirmation.occurred_at;
    }
    r.pending_count=store->record.pending_count;
    r.catalog_mismatch=store->catalog_mismatch;
    r.configured=store->record.provision.configured;
    r.manual_intent=store->record.manual_intent;
    r.language=store->record.language;
    *recovery=r;
    return STORE_OK;
}

const StoreManualIntent *store_active_manual_intent(const Store *store) {
    static const StoreManualIntent empty{};
    return store->offline_active
        ? (store->offline_status==STORE_OK ? &store->offline.manual_intent : &empty)
        : &store->record.manual_intent;
}

const StoreConfirmationHistory *store_active_confirmation(const Store *store) {
    static const StoreConfirmationHistory empty{};
    return store->offline_active
        ? (store->offline_status==STORE_OK ? &store->offline.last_confirmation : &empty)
        : &store->record.last_confirmation;
}

StoreResult store_get_active_recovery(const Store *store, StoreRecovery *recovery) {
    const StoreResult result=store_get_recovery(store,recovery);
    if (result!=STORE_OK || !store->offline_active) return result;
    const auto &last=*store_active_confirmation(store);
    recovery->shared=store->offline_status==STORE_OK ? store->offline.settings : app_default_settings();
    recovery->has_last_confirmation=last.valid;
    recovery->last_confirmation_id=last.id;
    recovery->last_confirmed_round=last.round;
    recovery->last_confirmation=last.occurred_at;
    recovery->manual_intent=*store_active_manual_intent(store);
    recovery->pending_count=0;
    recovery->catalog_mismatch=store->current_image_count==0;
    return STORE_OK;
}

bool store_import_offline_blob_valid(const uint8_t *bytes, size_t length, uint64_t device) {
    StoreOfflineRecord record{};
    return decode_offline(bytes,length,device,record)==STORE_OK;
}

StoreResult store_next_event_id(Store *store, EventId *id) {
    return store_reserve_event_ids(store,1,id);
}

StoreResult store_reserve_event_ids(Store *store, uint32_t count, EventId *first) {
    if (!ready(store) || !first) return STORE_UNAVAILABLE;
    if (count==0) return store->last_error=STORE_INVALID;
    if (store->record.next_sequence>UINT64_MAX-count) return store->last_error=STORE_FULL;
    store->staged=store->record;
    const EventId candidate={store->record.device,store->record.epoch,store->record.next_sequence};
    store->staged.next_sequence+=count;
    const StoreResult result=write_record(store,store->staged);
    if (result==STORE_OK) *first=candidate;
    return result;
}

static StoreResult apply_event(Store *store, AppState *active, const AppEvent *event,
                              const ClockSample *now, bool queue_offline, bool offline_manual,
                              AppEffects *effects, AppResult *core_result) {
    if (effects) *effects=AppEffects{};
    if (core_result) *core_result=APP_INVALID;
    if (!ready(store) || store->offline_active || !active || !event || !now) return STORE_UNAVAILABLE;
    if (offline_manual &&
        (event->kind!=EVENT_SET_NEXT_LOCAL_TIME || !event->coordinator_accepted ||
         !explicit_offline(store->record) || event->sender!=store->record.device ||
         active->revision.coordinator!=store->record.device))
        return store->last_error=STORE_INVALID;
    if (queue_offline && (event->kind!=EVENT_CONFIRM || event->coordinator_accepted))
        return store->last_error=STORE_INVALID;
    if (event->sender==store->record.device &&
        (event->id.epoch!=store->record.epoch || event->id.sequence < 2 ||
         event->id.sequence>=store->record.next_sequence))
        return store->last_error=STORE_INVALID;
    AppState candidate=*active;
    AppEffects candidate_effects{};
    const AppResult applied=app_apply_event(&candidate,event,now,&candidate_effects);
    if (core_result) *core_result=applied;
    if (applied==APP_DUPLICATE) return store->last_error=STORE_DUPLICATE;
    if (applied==APP_STALE || applied==APP_CONFLICT) return store->last_error=STORE_STALE;
    if (applied!=APP_OK) return store->last_error=STORE_INVALID;
    if (queue_offline && store->record.pending_count==KATMED_STORE_PENDING_MAX)
        return store->last_error=STORE_FULL;
    if (queue_offline && !candidate_effects.persistence_required)
        return store->last_error=STORE_INVALID;
    if (candidate_effects.persistence_required) {
        store->staged=store->record;
        store->staged.has_history=true;
        store->staged.history=candidate;
        if (candidate.has_last_confirmation)
            store->staged.last_confirmation=confirmation_from_state(candidate);
        store->staged.shared=candidate.settings;
        if (event->kind==EVENT_SET_NEXT_LOCAL_TIME ||
            event->kind==EVENT_ADOPT_SNAPSHOT) {
            store->staged.manual_intent=intent_from_state(candidate,store->staged);
            store->staged.manual_intent.offline_local=offline_manual &&
                store->staged.manual_intent.pending;
        } else if (event->kind==EVENT_SET_MEDICATION_INTERVAL ||
                   (event->kind==EVENT_CONFIRM && active->start_reason!=START_BOOT)) {
            store->staged.manual_intent=StoreManualIntent{};
        } else if (store->staged.manual_intent.pending) {
            store->staged.manual_intent.revision=candidate.settings.revision;
        }
        store->staged.image_count=candidate.image_count;
        std::memcpy(store->staged.catalog_id,candidate.catalog_id,KATMED_CATALOG_BYTES);
        const bool mismatch=std::memcmp(candidate.catalog_id,store->current_catalog,KATMED_CATALOG_BYTES)!=0 ||
                            candidate.image_count!=store->current_image_count;
        if (queue_offline) {
            StorePendingConfirm &p=store->staged.pending[store->staged.pending_count++];
            p={event->id,event->sender,event->round,event->parent_revision,event->occurred_at};
        }
        const StoreResult committed=write_record(store,store->staged);
        if (committed!=STORE_OK) return committed;
        store->catalog_mismatch=mismatch;
    }
    *active=candidate;
    if (effects) *effects=candidate_effects;
    return store->last_error=STORE_OK;
}

StoreResult store_apply_event(Store *store, AppState *active, const AppEvent *event,
                              const ClockSample *now, bool queue_offline,
                              AppEffects *effects, AppResult *core_result) {
    return apply_event(store,active,event,now,queue_offline,false,effects,core_result);
}

StoreResult store_apply_offline_manual_due(Store *store, AppState *active,
    const AppEvent *event, const ClockSample *now, AppEffects *effects, AppResult *core_result) {
    return apply_event(store,active,event,now,false,true,effects,core_result);
}

StoreResult store_apply_active_event(Store *store, AppState *active, const AppEvent *event,
    const ClockSample *now, bool queue_offline, AppEffects *effects, AppResult *core_result) {
    if (!store || !store->offline_active)
        return store_apply_event(store,active,event,now,queue_offline,effects,core_result);
    if (effects) *effects=AppEffects{};
    if (core_result) *core_result=APP_INVALID;
    if (!ready(store) || !active || !event || !now || !explicit_offline(store->record) ||
        active->revision.coordinator!=store->record.device) return STORE_UNAVAILABLE;

    const StoreRecord &record=store->record;
    switch (event->kind) {
    case EVENT_TIME_SYNC:
        /* Pure local time projection, still available during a local storage fault. */
        break;
    case EVENT_CONFIRM:
    case EVENT_SET_MEDICATION_INTERVAL:
    case EVENT_SET_IMAGE_INTERVAL:
    case EVENT_SET_ROTATION_MODE:
    case EVENT_SET_NEXT_LOCAL_TIME:
    case EVENT_SET_IMAGE:
        if (!event->coordinator_accepted || store->offline_status!=STORE_OK)
            return STORE_UNAVAILABLE;
        break;
    default:
        return STORE_INVALID;
    }
    if (event->sender!=record.device || event->id.device!=record.device ||
        event->id.epoch!=record.epoch || event->id.sequence<2 ||
        event->id.sequence>=record.next_sequence || queue_offline) return STORE_INVALID;

    AppState candidate=*active;
    AppEffects candidate_effects{};
    const AppResult applied=app_apply_event(&candidate,event,now,&candidate_effects);
    if (core_result) *core_result=applied;
    if (applied==APP_DUPLICATE) return STORE_DUPLICATE;
    if (applied==APP_STALE || applied==APP_CONFLICT) return STORE_STALE;
    if (applied!=APP_OK) return STORE_INVALID;
    if (candidate_effects.persistence_required) {
        StoreOfflineRecord next=store->offline;
        next.settings=candidate.settings;
        if (event->kind==EVENT_CONFIRM)
            next.last_confirmation=confirmation_from_state(candidate);
        if (event->kind==EVENT_SET_NEXT_LOCAL_TIME) {
            next.manual_intent=intent_from_state(candidate,record);
            next.manual_intent.offline_local=next.manual_intent.pending;
            std::memset(next.manual_intent.bound_group,0,sizeof(next.manual_intent.bound_group));
        } else if (event->kind==EVENT_SET_MEDICATION_INTERVAL || event->kind==EVENT_CONFIRM) {
            next.manual_intent=StoreManualIntent{};
        } else if (next.manual_intent.pending) next.manual_intent.revision=candidate.settings.revision;
        const StoreResult result=write_offline(store,next);
        if (result!=STORE_OK) return result;
    }
    *active=candidate;
    candidate_effects.broadcast_required=false;
    if (effects) *effects=candidate_effects;
    return STORE_OK;
}

/* Commit the angle and its override together, even when the angle is equal.
 * Runtime sensor poses are deliberately never written through this API. */
StoreResult store_set_display(Store *store, const KatmedDisplaySettings *settings) {
    if (!ready(store)) return STORE_UNAVAILABLE;
    if (!settings || !katmed_display_valid(*settings)) return store->last_error=STORE_INVALID;
    const auto &old=store->record.display;
    if (old.brightness==settings->brightness && old.night_enabled==settings->night_enabled &&
        old.night_start==settings->night_start && old.night_end==settings->night_end)
        return store->last_error=STORE_DUPLICATE;
    store->staged=store->record;store->staged.display=*settings;
    return write_record(store,store->staged);
}
StoreResult store_apply_night_copy(Store *store, const KatmedDisplaySettings *settings, EventId op) {
    if (!ready(store)) return STORE_UNAVAILABLE;
    if (!settings || !katmed_display_valid(*settings) || !op.device || !op.epoch || !op.sequence)
        return store->last_error=STORE_INVALID;
    if (same_id(store->record.last_night_copy,op)) return store->last_error=STORE_DUPLICATE;
    store->staged=store->record;
    store->staged.display.night_enabled=settings->night_enabled;
    store->staged.display.night_start=settings->night_start;
    store->staged.display.night_end=settings->night_end;
    store->staged.last_night_copy=op; // brightness and wake duration are never copied
    return write_record(store,store->staged);
}

StoreResult store_set_orientation(Store *store, LocalSettings *active,
                                   Orientation orientation, bool manual) {
    if (!ready(store) || !active) return STORE_UNAVAILABLE;
    LocalSettings requested=*active; requested.orientation=orientation;
    if (!valid_local(requested,store->record.device)) return store->last_error=STORE_INVALID;
    if (store->record.local.orientation==orientation &&
        store->record.orientation_manual==manual) {
        active->orientation=orientation;
        return store->last_error=STORE_DUPLICATE;
    }
    store->staged=store->record;
    store->staged.local=requested;
    store->staged.orientation_manual=manual;
    const StoreResult result=write_record(store,store->staged);
    if (result==STORE_OK) *active=requested;
    return result;
}

StoreResult store_set_local(Store *store, LocalSettings *active,
                            const LocalSettings *requested) {
    if (!ready(store) || !active || !requested) return STORE_UNAVAILABLE;
    if (!valid_local(*requested,store->record.device)) return store->last_error=STORE_INVALID;
    if (active->orientation==requested->orientation && active->clock_style==requested->clock_style &&
        active->device==requested->device) return store->last_error=STORE_DUPLICATE;
    store->staged=store->record;
    store->staged.local=*requested;
    const StoreResult committed=write_record(store,store->staged);
    if (committed==STORE_OK) *active=*requested;
    return committed;
}

StoreResult store_set_language(Store *store, uint8_t language) {
    if (!ready(store)) return STORE_UNAVAILABLE;
    if (language>=KATMED_LANGUAGE_COUNT) return store->last_error=STORE_INVALID;
    if (store->record.language==language) return store->last_error=STORE_DUPLICATE;
    store->staged=store->record;
    store->staged.language=language;
    return write_record(store,store->staged);
}

StoreResult store_clear_manual_intent(Store *store) {
    if (!ready(store)) return STORE_UNAVAILABLE;
    if (store->offline_active) {
        if (!explicit_offline(store->record) || store->offline_status!=STORE_OK)
            return STORE_UNAVAILABLE;
        if (!store->offline.manual_intent.pending) return STORE_DUPLICATE;
        StoreOfflineRecord next=store->offline;
        next.manual_intent=StoreManualIntent{};
        return write_offline(store,next);
    }
    if (!store->record.manual_intent.pending)
        return store->last_error=STORE_DUPLICATE;
    store->staged=store->record;
    store->staged.manual_intent=StoreManualIntent{};
    return write_record(store,store->staged);
}

StoreResult store_ack_pending(Store *store, AppState *active, EventId id,
                              bool coordinator_accepted) {
    if (!ready(store)) return STORE_UNAVAILABLE;
    if (!coordinator_accepted || !valid_id(id)) return store->last_error=STORE_INVALID;
    unsigned at=0;
    while (at<store->record.pending_count && !same_id(store->record.pending[at].id,id)) ++at;
    if (at==store->record.pending_count) return store->last_error=STORE_NOT_FOUND;
    store->staged=store->record;
    for (unsigned i=at+1;i<store->staged.pending_count;++i)
        store->staged.pending[i-1]=store->staged.pending[i];
    --store->staged.pending_count;
    store->staged.pending[store->staged.pending_count]=StorePendingConfirm{};
    bool change_active=active && active->has_last_confirmation &&
                       same_id(active->last_confirmation_id,id);
    AppState candidate{};
    if (change_active) {
        candidate=*active; candidate.confirmation_pending_sync=false;
        store->staged.history=candidate;
        store->staged.has_history=true;
    } else if (store->staged.has_history && store->staged.history.has_last_confirmation &&
               same_id(store->staged.history.last_confirmation_id,id)) {
        store->staged.history.confirmation_pending_sync=false;
    }
    const StoreResult committed=write_record(store,store->staged);
    if (committed==STORE_OK && change_active) *active=candidate;
    return committed;
}

StoreResult store_pending_at(const Store *store, size_t index,
                             StorePendingConfirm *pending) {
    if (!ready(store) || !pending) return STORE_UNAVAILABLE;
    if (index>=store->record.pending_count) return STORE_NOT_FOUND;
    *pending=store->record.pending[index];
    return STORE_OK;
}

StoreResult store_record_conflict(Store *store, AppState *active,
                                  const StorePendingConfirm *conflict,
                                  const ClockSample *now) {
    if (!ready(store) || !active || !conflict || !now) return STORE_UNAVAILABLE;
    if (!valid_pending(*conflict)) return store->last_error=STORE_INVALID;
    for (unsigned i=0;i<store->record.conflict_count;++i) {
        if (same_id(store->record.conflicts[i].id,conflict->id))
            return store->last_error=same_pending(store->record.conflicts[i],*conflict)
                ? STORE_DUPLICATE : STORE_STALE;
    }
    for (unsigned i=0;i<store->record.pending_count;++i)
        if (same_id(store->record.pending[i].id,conflict->id))
            return store->last_error=STORE_STALE;
    if (store->record.conflict_count==KATMED_STORE_CONFLICT_MAX)
        return store->last_error=STORE_FULL;
    AppEvent event{};
    event.kind=EVENT_CONFIRM; event.id=conflict->id; event.sender=conflict->sender;
    event.round=conflict->round; event.parent_revision=conflict->parent_revision;
    event.occurred_at=conflict->occurred_at; event.coordinator_accepted=true;
    AppState probe=*active;
    AppEffects effects{};
    const AppResult applicability=app_apply_event(&probe,&event,now,&effects);
    if (applicability!=APP_STALE && applicability!=APP_CONFLICT)
        return store->last_error=STORE_INVALID;
    store->staged=store->record;
    store->staged.conflicts[store->staged.conflict_count++]=*conflict;
    store->staged.group_divergent=true;
    AppState candidate=*active;
    candidate.divergent=true;
    store->staged.has_history=true;
    store->staged.history=candidate;
    if (candidate.has_last_confirmation)
        store->staged.last_confirmation=confirmation_from_state(candidate);
    const StoreResult committed=write_record(store,store->staged);
    if (committed==STORE_OK) *active=candidate;
    return committed;
}

StoreResult store_reject_pending(Store *store, AppState *active, EventId id) {
    if (!ready(store) || !active || !valid_id(id)) return STORE_UNAVAILABLE;
    unsigned at=0;
    while (at<store->record.pending_count && !same_id(store->record.pending[at].id,id)) ++at;
    if (at==store->record.pending_count) {
        for (unsigned i=0;i<store->record.conflict_count;++i)
            if (same_id(store->record.conflicts[i].id,id))
                return store->last_error=STORE_DUPLICATE;
        return store->last_error=STORE_NOT_FOUND;
    }
    if (store->record.conflict_count==KATMED_STORE_CONFLICT_MAX)
        return store->last_error=STORE_FULL;
    store->staged=store->record;
    store->staged.conflicts[store->staged.conflict_count++]=store->staged.pending[at];
    store->staged.group_divergent=true;
    for (unsigned i=at+1;i<store->staged.pending_count;++i)
        store->staged.pending[i-1]=store->staged.pending[i];
    --store->staged.pending_count;
    store->staged.pending[store->staged.pending_count]=StorePendingConfirm{};
    AppState candidate=*active;
    candidate.divergent=true;
    if (candidate.has_last_confirmation && same_id(candidate.last_confirmation_id,id))
        candidate.confirmation_pending_sync=false;
    if (store->staged.has_history) {
        store->staged.history.divergent=true;
        if (store->staged.history.has_last_confirmation &&
            same_id(store->staged.history.last_confirmation_id,id))
            store->staged.history.confirmation_pending_sync=false;
    } else {
        store->staged.has_history=true;
        store->staged.history=candidate;
    }
    const StoreResult committed=write_record(store,store->staged);
    if (committed==STORE_OK) *active=candidate;
    return committed;
}

StoreResult store_mark_divergent(Store *store, AppState *active) {
    if (!ready(store) || !active) return STORE_UNAVAILABLE;
    if (store->record.group_divergent) {
        active->divergent=true;
        return store->last_error=STORE_DUPLICATE;
    }
    store->staged=store->record;
    store->staged.group_divergent=true;
    if (store->staged.has_history) store->staged.history.divergent=true;
    const StoreResult committed=write_record(store,store->staged);
    if (committed==STORE_OK) active->divergent=true;
    return committed;
}

StoreResult store_conflict_count(const Store *store, uint8_t *count) {
    if (!ready(store) || !count) return STORE_UNAVAILABLE;
    *count=store->record.conflict_count;
    return STORE_OK;
}

StoreResult store_conflict_at(const Store *store, size_t index,
                              StorePendingConfirm *conflict) {
    if (!ready(store) || !conflict) return STORE_UNAVAILABLE;
    if (index>=store->record.conflict_count) return STORE_NOT_FOUND;
    *conflict=store->record.conflicts[index];
    return STORE_OK;
}

bool store_durable_divergent(const Store *store) {
    return ready(store) && store->record.group_divergent;
}

const char *store_mesh_name(const Store *store) {
    if (!store || !store->record.mesh_name[0]) return KATMED_DEFAULT_DEVICE_NAME;
    return store->record.mesh_name;
}

uint16_t store_mesh_name_index(const Store *store) {
    return store ? store->record.mesh_name_index : 0;
}

uint32_t store_mesh_name_next_index(const Store *store) {
    if (!store || !store->open || store->record.mesh_name_next_index == 0)
        return 1;
    return store->record.mesh_name_next_index;
}

bool store_mesh_name_has_device(const Store *store, uint64_t device) {
    if (!store || !store->open || device == 0) return false;
    for (unsigned i=0; i<store->record.mesh_name_count; ++i)
        if (store->record.mesh_names[i].device == device) return true;
    return false;
}

StoreResult store_mesh_name_assign(Store *store, uint64_t device, uint16_t index) {
    if (!ready(store) || device == 0 || index == 0)
        return store ? store->last_error=STORE_INVALID : STORE_UNAVAILABLE;
    for (unsigned i=0; i<store->record.mesh_name_count; ++i) {
        const StoreMeshNameEntry entry=store->record.mesh_names[i];
        if (entry.device == device)
            return store->last_error=entry.index == index ? STORE_DUPLICATE : STORE_STALE;
        if (entry.index == index) return store->last_error=STORE_STALE;
    }
    if (index < store->record.mesh_name_next_index)
        return store->last_error=STORE_STALE;
    if (store->record.mesh_name_count == KATMED_MESH_NAME_MAX_ENTRIES)
        return store->last_error=STORE_FULL;
    StoreRecord next=store->record;
    next.mesh_names[next.mesh_name_count++]={device,index};
    if (index >= next.mesh_name_next_index)
        next.mesh_name_next_index=index == KATMED_MESH_NAME_MAX_INDEX
            ? uint32_t(KATMED_MESH_NAME_MAX_INDEX) + 1u : uint32_t(index + 1u);
    if (device == next.device) {
        char name[KATMED_DEVICE_NAME_MAX] = {0};
        if (!mesh_name_text(index,name)) return store->last_error=STORE_INVALID;
        next.mesh_name_state=STORE_MESH_NAME_ASSIGNED;
        next.mesh_name_index=index;
        std::memcpy(next.mesh_name,name,sizeof(next.mesh_name));
    }
    return write_record(store,next);
}

StoreResult store_mesh_name_merge(Store *store, AppState *active,
                                  const StoreMeshNameEntry *entries,
                                  uint8_t count) {
    (void)active; /* Name reconciliation is a Store-only durable projection. */
    if (!ready(store) || !entries || count == 0 ||
        count > KATMED_MESH_NAME_MAX_ENTRIES)
        return store ? store->last_error=STORE_INVALID : STORE_UNAVAILABLE;
    for (unsigned i=0; i<count; ++i) {
        if (!valid_mesh_name_entry(entries[i])) return store->last_error=STORE_INVALID;
        for (unsigned j=0; j<i; ++j)
            if (entries[j].device == entries[i].device ||
                entries[j].index == entries[i].index)
                return store->last_error=STORE_INVALID;
    }
    StoreRecord next=store->record;
    bool changed=false;
    for (unsigned i=0; i<count; ++i) {
        bool known=false;
        bool device_known=false;
        for (unsigned j=0; j<next.mesh_name_count; ++j)
            if (next.mesh_names[j].device==entries[i].device) {
                device_known=true;
                known=same_mesh_name_entry(next.mesh_names[j],entries[i]);
                break;
            }
        if (known) continue;
        /* This store is the current coordinator's canonical view. Keep its
         * existing assignment for a returning device; a newly seen device
         * whose old partition index is occupied is reallocated below. */
        if (device_known) continue;
        if (next.mesh_name_count == KATMED_MESH_NAME_MAX_ENTRIES)
            return store->last_error=STORE_FULL;
        StoreMeshNameEntry assigned=entries[i];
        bool index_used=false;
        for (unsigned j=0;j<next.mesh_name_count;++j)
            if (next.mesh_names[j].index==assigned.index) index_used=true;
        if (index_used || assigned.index<next.mesh_name_next_index) {
            if (next.mesh_name_next_index>KATMED_MESH_NAME_MAX_INDEX)
                return store->last_error=STORE_FULL;
            assigned.index=static_cast<uint16_t>(next.mesh_name_next_index++);
        } else if (assigned.index>=next.mesh_name_next_index) {
            next.mesh_name_next_index=assigned.index==KATMED_MESH_NAME_MAX_INDEX
                ? uint32_t(KATMED_MESH_NAME_MAX_INDEX)+1u
                : uint32_t(assigned.index)+1u;
        }
        next.mesh_names[next.mesh_name_count++]=assigned;
        if (assigned.device==next.device) {
            char name[KATMED_DEVICE_NAME_MAX]{};
            if (!mesh_name_text(assigned.index,name))
                return store->last_error=STORE_INVALID;
            next.mesh_name_state=STORE_MESH_NAME_ASSIGNED;
            next.mesh_name_index=assigned.index;
            std::memcpy(next.mesh_name,name,sizeof(next.mesh_name));
        }
        changed=true;
    }
    if (!changed) return store->last_error=STORE_DUPLICATE;
    return write_record(store,next);
}

StoreResult store_mesh_name_adopt(Store *store,
                                  const StoreMeshNameEntry *entries,
                                  uint8_t count) {
    if (!ready(store) || !entries || count==0 ||
        count>KATMED_MESH_NAME_MAX_ENTRIES)
        return store ? store->last_error=STORE_INVALID : STORE_UNAVAILABLE;
    StoreRecord next=store->record;
    StoreMeshNameEntry canonical[KATMED_MESH_NAME_MAX_ENTRIES]{};
    uint16_t own_index=0;
    uint32_t next_index=next.mesh_name_next_index;
    for (unsigned i=0;i<count;++i) {
        if (!valid_mesh_name_entry(entries[i]))
            return store->last_error=STORE_INVALID;
        for (unsigned j=0;j<i;++j)
            if (entries[j].device==entries[i].device ||
                entries[j].index==entries[i].index)
                return store->last_error=STORE_INVALID;
        canonical[i]=entries[i];
        if (entries[i].device==next.device) own_index=entries[i].index;
        const uint32_t after=entries[i].index==KATMED_MESH_NAME_MAX_INDEX
            ?uint32_t(KATMED_MESH_NAME_MAX_INDEX)+1u
            :uint32_t(entries[i].index)+1u;
        if (after>next_index) next_index=after;
    }
    if (!own_index) return store->last_error=STORE_NOT_FOUND;
    bool same=next.mesh_name_count==count &&
              next.mesh_name_next_index==next_index;
    if (same) for (unsigned i=0;i<count;++i) {
        bool found=false;
        for (unsigned j=0;j<next.mesh_name_count;++j)
            if (same_mesh_name_entry(next.mesh_names[j],canonical[i])) found=true;
        if (!found) { same=false; break; }
    }
    if (same) return store->last_error=STORE_DUPLICATE;
    std::memset(next.mesh_names,0,sizeof(next.mesh_names));
    std::memcpy(next.mesh_names,canonical,count*sizeof(canonical[0]));
    next.mesh_name_count=count;
    next.mesh_name_next_index=next_index;
    char name[KATMED_DEVICE_NAME_MAX]{};
    if (!mesh_name_text(own_index,name)) return store->last_error=STORE_INVALID;
    next.mesh_name_state=STORE_MESH_NAME_ASSIGNED;
    next.mesh_name_index=own_index;
    std::memcpy(next.mesh_name,name,sizeof(next.mesh_name));
    return write_record(store,next);
}

StoreResult store_get_status(const Store *store, bool *configured,
                             uint8_t *pending_count, StoreResult *last_error) {
    if (!store) return STORE_INVALID;
    if (configured) *configured=store->open && store->record.provision.configured;
    if (pending_count) *pending_count=store->open ? store->record.pending_count : 0;
    if (last_error) *last_error=store->last_error;
    return store->open && !store->uncertain ? STORE_OK : STORE_UNAVAILABLE;
}

static bool c3_probe_word_valid(uint32_t word) {
    const unsigned phase=word&0x3fffu, state=(word>>14)&7u, pixel=(word>>17)&3u;
    const bool phase_valid=(word&(1u<<19))!=0;
    const bool sample_valid=(word&(1u<<20))!=0;
    const bool completion_valid=(word&(1u<<21))!=0;
    if ((word>>22)!=0 || phase>10000u || state>5u || pixel>2u) return false;
    if ((!phase_valid && phase!=0) || (!sample_valid && pixel!=0) ||
        (sample_valid && pixel==0)) return false;
    if (completion_valid!=(state==4u)) return false;
    if (state<5u && (phase_valid!=(state!=0) || sample_valid!=(state>=2u))) return false;
    return true;
}

StoreResult store_usb_handle_line_with_wifi_defaults(
    Store *store, const char *line, size_t length,
    const StoreUsbStatusInfo *status,
    const uint8_t *default_ssid, size_t default_ssid_length,
    const uint8_t *default_password, size_t default_password_length,
    char *reply, size_t reply_capacity) {
    if (!line || !reply || reply_capacity==0) return STORE_INVALID;
    if (length==0 || length>KATMED_STORE_USB_LINE_MAX || line[length-1]!='\n') {
        make_reply(reply,reply_capacity,"KM1 ERR LENGTH\n"); return STORE_INVALID;
    }
    for (size_t i=0;i+1<length;++i) if (line[i]<0x20 || line[i]>0x7e) {
        make_reply(reply,reply_capacity,"KM1 ERR FORMAT\n"); return STORE_INVALID;
    }
    const size_t command_length=length-1;
    if (command_length<4 || std::memcmp(line,"KM1 ",4)!=0) {
        make_reply(reply,reply_capacity,"KM1 ERR VERSION\n"); return STORE_INVALID;
    }
    if (command_length==10 && std::memcmp(line,"KM1 STATUS",10)==0) {
        if (!status || status->device==0 || status->device>UINT64_C(0xFFFFFFFFFFFF) ||
            !token_safe(status->firmware_version) || !token_safe(status->build_id) ||
            status->clock_quality<CLOCK_UNAVAILABLE || status->clock_quality>CLOCK_SYNCHRONIZED ||
            (status->c3_probe_present && !c3_probe_word_valid(status->c3_probe_word))) {
            make_reply(reply,reply_capacity,"KM1 ERR STATUS\n"); return STORE_INVALID;
        }
        char cat[65]; hex_encode(status->catalog_id,KATMED_CATALOG_BYTES,cat);
        bool configured=false; uint8_t pending=0; StoreResult error=STORE_UNAVAILABLE;
        const StoreResult durable=store_get_status(store,&configured,&pending,&error);
        char probe_suffix[15]{};
        if (status->c3_probe_present)
            std::snprintf(probe_suffix,sizeof(probe_suffix)," c3p1=%08" PRIx32,status->c3_probe_word);
        char text[KATMED_STORE_USB_REPLY_MAX+1];
        const int n=std::snprintf(text,sizeof(text),
            "KM1 OK STATUS configured=%u durable=%u pending=%u clock=%u device=%012" PRIx64
            " catalog=%s firmware=%s build=%s error=%s%s\n",
            configured?1u:0u,durable==STORE_OK?1u:0u,static_cast<unsigned>(pending),
            static_cast<unsigned>(status->clock_quality),status->device,cat,
            status->firmware_version,status->build_id,error_token(error),probe_suffix);
        if (n<0 || static_cast<size_t>(n)>=sizeof(text) ||
            make_reply(reply,reply_capacity,text)!=STORE_OK) {
            make_reply(reply,reply_capacity,"KM1 ERR OUTPUT\n"); return STORE_FULL;
        }
        return STORE_OK;
    }
    if (command_length==16 && std::memcmp(line,"KM1 RESET CONFIG",16)==0) {
        if (!ready(store)) { make_reply(reply,reply_capacity,"KM1 ERR UNAVAILABLE\n"); return STORE_UNAVAILABLE; }
        stage_provision(store,StoreProvision{});
        const StoreResult committed=write_record(store,store->staged);
        if (committed==STORE_OK) make_reply(reply,reply_capacity,"KM1 OK RESET_CONFIG\n");
        else make_reply(reply,reply_capacity,"KM1 ERR COMMIT\n");
        return committed;
    }
    const char prefix[]="KM1 PROVISION group=";
    if (command_length>=sizeof(prefix)-1 && std::memcmp(line,prefix,sizeof(prefix)-1)==0) {
        if (!ready(store)) { make_reply(reply,reply_capacity,"KM1 ERR UNAVAILABLE\n"); return STORE_UNAVAILABLE; }
        struct Part { const char *name; uint8_t *data; size_t capacity; size_t *length; };
        StoreProvision p{}; size_t group_n=0, secret_n=0, ssid_n=0, password_n=0, time_n=0;
        Part parts[]={{"group=",p.group,sizeof(p.group),&group_n},
                      {"secret=",p.secret,sizeof(p.secret),&secret_n},
                      {"ssid=",p.ssid,sizeof(p.ssid),&ssid_n},
                      {"password=",p.password,sizeof(p.password),&password_n},
                      {"time=",p.time_source,sizeof(p.time_source),&time_n}};
        size_t pos=sizeof("KM1 PROVISION ")-1; bool valid=true;
        for (unsigned i=0;i<5 && valid;++i) {
            const size_t name_n=std::strlen(parts[i].name);
            if (pos+name_n>command_length || std::memcmp(line+pos,parts[i].name,name_n)!=0) { valid=false; break; }
            pos+=name_n;
            const size_t start=pos;
            while (pos<command_length && line[pos]!=' ') ++pos;
            valid=parse_hex(line+start,pos-start,parts[i].data,parts[i].capacity,parts[i].length);
            if (i<4) { if (pos>=command_length) valid=false; else ++pos; }
        }
        if (pos!=command_length || group_n!=16 || secret_n!=32 || time_n==0) valid=false;
        if (ssid_n==0 || password_n==0) {
            const bool valid_defaults = default_ssid != nullptr &&
                default_ssid_length > 0 && default_ssid_length <= sizeof(p.ssid) &&
                default_password != nullptr && default_password_length >= 8 &&
                default_password_length <= sizeof(p.password);
            if (ssid_n != 0 || password_n != 0 || !valid_defaults) valid=false;
            else {
                const StoreProvision &saved=store->record.provision;
                if (saved.configured && saved.ssid_length>0 &&
                    saved.ssid_length<=sizeof(saved.ssid) && saved.password_length>=8 &&
                    saved.password_length<=sizeof(saved.password)) {
                    std::memcpy(p.ssid,saved.ssid,saved.ssid_length);
                    std::memcpy(p.password,saved.password,saved.password_length);
                    ssid_n=saved.ssid_length;
                    password_n=saved.password_length;
                } else {
                    std::memcpy(p.ssid,default_ssid,default_ssid_length);
                    std::memcpy(p.password,default_password,default_password_length);
                    ssid_n=default_ssid_length;
                    password_n=default_password_length;
                }
            }
        }
        if (password_n<8) valid=false;
        p.ssid_length=static_cast<uint8_t>(ssid_n);
        p.password_length=static_cast<uint8_t>(password_n);
        p.time_source_length=static_cast<uint8_t>(time_n);
        p.configured=true;
        if (!valid || !valid_provision(p)) {
            std::memset(&p,0,sizeof(p));
            make_reply(reply,reply_capacity,"KM1 ERR CONFIG\n"); return STORE_INVALID;
        }
        const StoreResult committed=store_save_setup(store,&p);
        std::memset(&p,0,sizeof(p));
        if (committed==STORE_OK) make_reply(reply,reply_capacity,"KM1 OK PROVISION\n");
        else make_reply(reply,reply_capacity,"KM1 ERR COMMIT\n");
        return committed;
    }
    make_reply(reply,reply_capacity,"KM1 ERR COMMAND\n");
    return STORE_INVALID;
}

StoreResult store_usb_handle_line(Store *store, const char *line, size_t length,
                                  const StoreUsbStatusInfo *status,
                                  char *reply, size_t reply_capacity) {
    return store_usb_handle_line_with_wifi_defaults(store,line,length,status,
        nullptr,0,nullptr,0,reply,reply_capacity);
}

StoreResult store_request_setup(Store *store) {
    if (!ready(store)) return STORE_UNAVAILABLE;
    store->staged=store->record; store->staged.setup_requested=true;
    store->staged.setup_dismissed=false;
    return write_record(store,store->staged);
}

StoreResult store_exit_setup(Store *store) {
    if (!ready(store)) return STORE_UNAVAILABLE;
    if (!store->record.setup_requested && store->record.setup_dismissed) return STORE_OK;
    store->staged=store->record;
    store->staged.setup_requested=false;
    store->staged.setup_dismissed=true;
    return write_record(store,store->staged);
}

StoreResult store_save_setup(Store *store, const StoreProvision *wanted) {
    if (!ready(store) || wanted==nullptr) return STORE_UNAVAILABLE;
    StoreProvision p=*wanted;
    if (!p.configured) return STORE_INVALID;
    if (p.network_mode==STORE_NETWORK_OFFLINE) {
        std::memcpy(p.group,store->record.bound_group,sizeof(p.group));
        std::memcpy(p.secret,store->record.provision.secret,sizeof(p.secret));
    }
    if (!valid_provision(p)) return STORE_INVALID;
    const bool binding=p.network_mode!=STORE_NETWORK_OFFLINE;
    const bool first=store->record.group_origin==STORE_GROUP_ORIGIN_FRESH_UNBOUND;
    const bool different=std::memcmp(store->record.bound_group,p.group,sizeof(p.group))!=0;
    if (binding && different && !first &&
        (has_group_state(store->record) || (store->record.group_origin==STORE_GROUP_ORIGIN_FIRST_BOUND &&
        !store->record.provision.configured))) return store->last_error=STORE_STALE;
    if (binding && different && store->external_group_state) {
        const StoreResult external=store->external_group_state(store->external_group_state_context);
        if (external!=STORE_NOT_FOUND)
            return store->last_error=external==STORE_OK ? STORE_STALE : external;
    }
    if (store->record.next_sequence==UINT64_MAX) return STORE_FULL;
    if (!binding && !explicit_offline(store->record) && store->offline_backend.read) {
        StoreOfflineRecord next{};
        const StoreResult read=read_offline(store,next);
        if (read==STORE_NOT_FOUND) next=initial_offline(store->record,false);
        else if (read!=STORE_OK) return store->last_error=read;
        next.manual_intent=StoreManualIntent{};
        const StoreResult staged=write_offline(store,next);
        if (staged!=STORE_OK) return store->last_error=staged;
    }
    stage_provision(store,p);
    ++store->staged.next_sequence; /* Same-record CAS invalidation for an explicit setup save. */
    if (p.network_mode==STORE_NETWORK_ONLINE && store->staged.wifi_profile_count==0) {
        const uint32_t id=allocate_wifi_profile_id(store->staged);
        if (!id) {
            secure_zero(&p,sizeof(p));
            return STORE_FULL;
        }
        StoreWifiProfile &profile=store->staged.wifi_profiles[0];
        profile.id=id; profile.priority=1; profile.ssid_length=p.ssid_length;
        std::memcpy(profile.ssid,p.ssid,sizeof(profile.ssid));
        profile.password_length=p.password_length; profile.secured=true;
        std::memcpy(profile.password,p.password,sizeof(profile.password));
        store->staged.wifi_profile_count=1;
    }
    if (binding) {
        std::memcpy(store->staged.bound_group,p.group,sizeof(p.group));
        if (first) store->staged.group_origin=STORE_GROUP_ORIGIN_FIRST_BOUND;
    }
    std::memset(&p,0,sizeof(p));
    return write_record(store,store->staged);
}

size_t store_wifi_profile_limit(void) { return KATMED_STORE_WIFI_PROFILE_MAX; }

StoreResult store_wifi_profiles_load(const Store *store, StoreWifiProfile *out,
                                     size_t capacity, size_t *count) {
    if (!ready(store) || !count || (!out && capacity)) return STORE_INVALID;
    *count=store->record.wifi_profile_count;
    if (capacity<*count) return STORE_FULL;
    if (*count) std::memcpy(out,store->record.wifi_profiles,
                            *count*sizeof(StoreWifiProfile));
    return STORE_OK;
}

StoreResult store_wifi_profiles_save_atomic(Store *store,
                                            const StoreWifiProfileUpdate *profiles,
                                            size_t count) {
    if (!ready(store) || count>KATMED_STORE_WIFI_PROFILE_MAX || (count && !profiles))
        return STORE_INVALID;
    StoreRecord candidate=store->record;
    StoreSecretGuard wipe_candidate{&candidate};
    std::memset(candidate.wifi_profiles,0,sizeof(candidate.wifi_profiles));
    candidate.wifi_profile_count=static_cast<uint8_t>(count);
    for (size_t i=0;i<count;++i) {
        const StoreWifiProfileUpdate &input=profiles[i];
        if (!input.priority || input.priority>count ||
            input.ssid_length==0 || input.ssid_length>sizeof(input.ssid) ||
            !valid_utf8_text(input.ssid,input.ssid_length)) return STORE_INVALID;
        StoreWifiProfile &target=candidate.wifi_profiles[i];
        target.id=input.id;
        if (!target.id) {
            target.id=allocate_wifi_profile_id(candidate);
            if (!target.id) return STORE_FULL;
        }
        target.priority=input.priority;
        target.ssid_length=input.ssid_length;
        std::memcpy(target.ssid,input.ssid,input.ssid_length);
        const StoreWifiProfile *previous=nullptr;
        for (size_t j=0;j<store->record.wifi_profile_count;++j)
            if (store->record.wifi_profiles[j].id==target.id) {
                previous=&store->record.wifi_profiles[j]; break;
            }
        if (input.id && !previous) return STORE_NOT_FOUND;
        switch (input.credential_action) {
        case STORE_WIFI_CREDENTIAL_KEEP:
            if (!previous) return STORE_INVALID;
            target.secured=previous->secured;
            target.password_length=previous->password_length;
            std::memcpy(target.password,previous->password,sizeof(target.password));
            break;
        case STORE_WIFI_CREDENTIAL_REPLACE:
            if (input.password_length<8 || input.password_length>sizeof(input.password) ||
                !valid_utf8_text(input.password,input.password_length)) return STORE_INVALID;
            target.secured=true; target.password_length=input.password_length;
            std::memcpy(target.password,input.password,input.password_length);
            break;
        case STORE_WIFI_CREDENTIAL_OPEN:
            if (input.password_length) return STORE_INVALID;
            target.secured=false; target.password_length=0;
            break;
        default:
            return STORE_INVALID;
        }
    }
    if (!valid_wifi_profiles(candidate)) return STORE_INVALID;
    return write_record(store,candidate);
}

StoreResult store_wifi_profile_delete_atomic(Store *store, uint32_t id) {
    if (!ready(store) || !id) return STORE_INVALID;
    StoreRecord candidate=store->record;
    StoreSecretGuard wipe_candidate{&candidate};
    size_t index=candidate.wifi_profile_count;
    uint32_t removed_priority=0;
    for (size_t i=0;i<candidate.wifi_profile_count;++i)
        if (candidate.wifi_profiles[i].id==id) {
            index=i; removed_priority=candidate.wifi_profiles[i].priority; break;
        }
    if (index==candidate.wifi_profile_count) return STORE_NOT_FOUND;
    for (size_t i=index+1;i<candidate.wifi_profile_count;++i)
        candidate.wifi_profiles[i-1]=candidate.wifi_profiles[i];
    --candidate.wifi_profile_count;
    std::memset(&candidate.wifi_profiles[candidate.wifi_profile_count],0,
                sizeof(candidate.wifi_profiles[0]));
    for (size_t i=0;i<candidate.wifi_profile_count;++i)
        if (candidate.wifi_profiles[i].priority>removed_priority)
            --candidate.wifi_profiles[i].priority;
    if (!valid_wifi_profiles(candidate)) return STORE_CORRUPT;
    return write_record(store,candidate);
}

} // extern "C"
