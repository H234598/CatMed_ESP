#!/usr/bin/env python3
"""Compile the actual read-only main callback against controlled SDK states."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
main = (root / 'firmware/main/main.c').read_text()
def callback_source(signature):
    start = main.index(signature)
    return main[start:main.index('\n}\n', start) + len('\n}\n')]


callback = callback_source('static void network_status(') + callback_source('static bool web_device_info(')
stubs = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include "katmed_ui.h"
typedef struct {char device_name[24]; bool assigned, uncertain;} KatmedWebDeviceInfo;
typedef struct {bool store_ready, mesh_started; struct {struct {struct {bool configured;} provision; char mesh_name[24]; unsigned short mesh_name_index;} record; bool uncertain;} store;} Runtime;
typedef struct {unsigned addr;} Address;
typedef Address esp_ip4_addr_t;
typedef struct {struct {int type; union {Address ip4;} u_addr;} ip;} esp_netif_dns_info_t;
#define ESP_NETIF_DNS_MAIN 0
#define ESP_IPADDR_TYPE_V4 0
static const char *confirmed_name="KatmedESP-002";
static bool name_uncertain;
static unsigned name_reads;
static void katmed_mesh_device_name(char *out,size_t cap,bool *assigned,bool *uncertain){
    ++name_reads;snprintf(out,cap,"%s",confirmed_name);*assigned=strcmp(confirmed_name,"KatmedESP")!=0;*uncertain=name_uncertain;
}
static bool fail_dns, unknown_dns, ipv6_dns, disconnect_dns;
static bool reconnect_on_dns;
static uint32_t station_generation=1, server_generation=1;
static unsigned sync_server=0x017100CB;
typedef struct {unsigned short current,history; unsigned char quality; bool active,current_valid,history_complete;} KatmedMeshCounts;
/* Real publisher/Store execution is covered by the Main harness. This boundary
 * double supplies only a published POD and does not replace any SDK predicate. */
#define DISPLAY_MB_LOCK(m) ((void)0)
#define DISPLAY_MB_UNLOCK(m) ((void)0)
static struct {bool valid,configured,setup_open,setup_dismissed,manual_clock_required,mesh_started,mesh_active;uint8_t mesh_channel;KatmedMeshCounts mesh_counts;struct {bool utc_valid;} clock;char setup_ssid[33],setup_password[17];} ui_owner_snapshot;
static uint32_t katmed_mesh_sta_ip_generation(void) {return station_generation;}
static unsigned katmed_time_idf_sync_server_ipv4(uint32_t generation) {
    return generation == server_generation ? sync_server : 0;
}
static int esp_netif_get_dns_info(void *netif, int kind, esp_netif_dns_info_t *out);
typedef struct {Address ip, gw;} esp_netif_ip_info_t;
typedef struct {bool up;} esp_netif_t;
typedef struct {unsigned char bssid[6];} wifi_ap_record_t;
typedef enum {WIFI_MODE_NULL, WIFI_MODE_STA, WIFI_MODE_AP, WIFI_MODE_APSTA} wifi_mode_t;
#define ESP_OK 0
#define IPSTR "%u.%u.%u.%u"
#define IP2STR(ip) (unsigned)((unsigned char *)&(ip)->addr)[0], (unsigned)((unsigned char *)&(ip)->addr)[1], (unsigned)((unsigned char *)&(ip)->addr)[2], (unsigned)((unsigned char *)&(ip)->addr)[3]
static esp_netif_t sta = {true}, ap = {true};
static bool associated = true, fail_read, disconnect_mid_read, zero_ip, zero_gateway;
static bool roam_on_dns, renew_on_dns;
static unsigned char bssid_suffix = 1;
static unsigned station_gateway = 0x010200C0;
static wifi_mode_t mode = WIFI_MODE_APSTA;
static esp_netif_t *esp_netif_get_handle_from_ifkey(const char *key) {return !strcmp(key,"WIFI_STA_DEF") ? &sta : &ap;}
static bool esp_netif_is_netif_up(esp_netif_t *netif) {return netif->up;}
static int esp_wifi_sta_get_ap_info(wifi_ap_record_t *out) {
    *out = (wifi_ap_record_t){{2, 0, 0, 0, 0, bssid_suffix}};
    return associated ? 0 : -1;
}
static int esp_wifi_get_mode(wifi_mode_t *out) {*out=mode; return 0;}
static int esp_netif_get_ip_info(esp_netif_t *netif, esp_netif_ip_info_t *out) {
    out->ip = (Address){netif==&sta ? 0x0A0200C0 : 0x810200C0};
    out->gw = (Address){netif==&sta ? station_gateway : 0x010200C0};
    if (netif==&sta && zero_ip) out->ip.addr=0;
    if (zero_gateway) out->gw.addr=0;
    if (disconnect_mid_read && netif==&sta) associated=false;
    return fail_read ? -1 : 0;
}
static int esp_netif_get_dns_info(void *netif, int kind, esp_netif_dns_info_t *out) {
    assert(netif==&sta && kind==ESP_NETIF_DNS_MAIN);
    out->ip.type=ipv6_dns ? 6 : ESP_IPADDR_TYPE_V4;
    out->ip.u_addr.ip4.addr=unknown_dns ? 0 : 0x350200C0;
    if(disconnect_dns) associated=false;
    if(roam_on_dns) ++bssid_suffix;
    if(renew_on_dns) station_gateway=0xFE0200C0;
    if(reconnect_on_dns) station_generation+=2;
    return fail_dns ? -1 : ESP_OK;
}
'''
tests = r'''
int main(void) {
    Runtime rt = {.store_ready=true,.mesh_started=true};
    rt.store.record.provision.configured=true;
    strcpy(rt.store.record.mesh_name, "KatmedESP-002");
    rt.store.record.mesh_name_index=2;
    ui_owner_snapshot.valid=true;ui_owner_snapshot.configured=true;ui_owner_snapshot.mesh_started=true;ui_owner_snapshot.mesh_active=true;ui_owner_snapshot.mesh_channel=6;ui_owner_snapshot.mesh_counts=(KatmedMeshCounts){2,3,16,true,true,true};
    UiNetworkStatus out;
    network_status(&rt,&out);
    assert(out.mesh_active && out.mesh_channel==6);
    assert(out.mesh_current_count==2 && out.mesh_history_count==3 && out.mesh_current_valid && out.mesh_history_complete);
    assert(out.configured && out.connected);
    assert(!strcmp(out.device_name,"KatmedESP-002") && out.device_name_assigned && !out.device_name_uncertain);
    KatmedWebDeviceInfo info;
    assert(web_device_info(&rt,&info) && !strcmp(info.device_name,"KatmedESP-002") &&
           info.assigned && !info.uncertain);
    assert(name_reads==2);
    // Legacy bytes deliberately disagree: both real callbacks read the shared source.
    strcpy(rt.store.record.mesh_name,"KatmedESP-099");
    name_uncertain=true;network_status(&rt,&out);assert(web_device_info(&rt,&info));
    assert(!strcmp(out.device_name,info.device_name)&&!strcmp(info.device_name,"KatmedESP-002")&&out.device_name_uncertain&&info.uncertain);
    name_uncertain=false;
    assert(!strcmp(out.station_ip,"192.0.2.10") && !strcmp(out.gateway,"192.0.2.1"));
    assert(!strcmp(out.ap_ip,"192.0.2.129"));
    assert(!strcmp(out.dns_ip,"192.0.2.53") && !strcmp(out.sync_server_ip,"203.0.113.1"));
    roam_on_dns=true;
    network_status(&rt,&out);
    assert(!out.connected && !out.station_ip[0] && !out.gateway[0] && !out.dns_ip[0] && !out.sync_server_ip[0]);
    assert(!strcmp(out.ap_ip,"192.0.2.129"));
    roam_on_dns=false; renew_on_dns=true;
    network_status(&rt,&out);
    assert(!out.connected && !out.station_ip[0] && !out.gateway[0] && !out.dns_ip[0] && !out.sync_server_ip[0]);
    renew_on_dns=false;
    network_status(&rt,&out);
    assert(out.connected && !strcmp(out.gateway,"192.0.2.254"));
    assert(!strcmp(out.station_ip,"192.0.2.10") && !strcmp(out.dns_ip,"192.0.2.53") &&
           !strcmp(out.sync_server_ip,"203.0.113.1"));
    reconnect_on_dns=true;
    network_status(&rt,&out);
    assert(!out.connected && !out.station_ip[0] && !out.sync_server_ip[0]);
    reconnect_on_dns=false;
    network_status(&rt,&out);
    assert(out.connected && !out.sync_server_ip[0]);
    server_generation=station_generation;
    network_status(&rt,&out);
    assert(out.connected && !strcmp(out.sync_server_ip,"203.0.113.1"));
    fail_dns=true; sync_server=0;
    network_status(&rt,&out);
    assert(out.connected && !out.dns_ip[0] && !out.sync_server_ip[0]);
    fail_dns=false; unknown_dns=true;
    network_status(&rt,&out); assert(!out.dns_ip[0]);
    unknown_dns=false; ipv6_dns=true;
    network_status(&rt,&out); assert(!out.dns_ip[0]);
    ipv6_dns=false; disconnect_dns=true;
    network_status(&rt,&out);
    assert(!out.connected && !out.dns_ip[0] && !out.sync_server_ip[0]);
    disconnect_dns=false;
    associated=false;
    network_status(&rt,&out);
    assert(!out.connected && !out.station_ip[0] && !out.gateway[0] && !out.dns_ip[0] && !out.sync_server_ip[0]);
    associated=true; sta.up=false;
    network_status(&rt,&out);
    assert(!out.connected && !out.station_ip[0]);
    sta.up=true; disconnect_mid_read=true;
    network_status(&rt,&out);
    assert(!out.connected && !out.station_ip[0] && !out.gateway[0] && !out.dns_ip[0] && !out.sync_server_ip[0]);
    associated=true; disconnect_mid_read=false; fail_read=true;
    network_status(&rt,&out);
    assert(!out.connected && !out.station_ip[0] && !out.ap_ip[0]);
    fail_read=false; mode=WIFI_MODE_STA;
    network_status(&rt,&out);
    assert(out.connected && !out.ap_ip[0]);
    zero_ip=true;
    network_status(&rt,&out);
    assert(!out.connected && !out.station_ip[0] && !out.gateway[0] && !out.dns_ip[0] && !out.sync_server_ip[0]);
    zero_ip=false; zero_gateway=true;
    network_status(&rt,&out);
    assert(out.connected && !out.gateway[0]);
    rt.mesh_started=false;ui_owner_snapshot.mesh_started=false;ui_owner_snapshot.mesh_active=false;
    network_status(&rt,&out);
    assert(out.configured && !out.connected && !out.station_ip[0] && !out.ap_ip[0]);
    rt.mesh_started=true;ui_owner_snapshot.mesh_started=true;
    rt.store.record.provision.configured=false;ui_owner_snapshot.configured=false;
    network_status(&rt,&out);
    assert(!out.configured && !out.connected && !out.station_ip[0] && !out.gateway[0] && !out.ap_ip[0]);
    ui_owner_snapshot.configured=true;network_status(NULL,&out);
    assert(!out.configured && !out.connected);
    puts("Current network callback: association, interface, transition, error, AP and unconfigured cases passed");
}
'''
with tempfile.TemporaryDirectory(prefix='c3-ui-network-') as tmp:
    src = Path(tmp) / 'check.c'
    binary = Path(tmp) / 'check'
    src.write_text(stubs + callback + tests)
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                    '-I'+str(root/'firmware/components/katmed_ui/include'),
                    '-I'+str(root/'firmware/components/katmed_core/include'),
                    str(src), '-o', str(binary)], check=True)
    subprocess.run([str(binary)], check=True)

# Exercise the actual Mesh adapter channel reader as well as main's forwarding.
mesh = (root/'firmware/components/katmed_mesh/katmed_mesh_idf.cpp').read_text()
reader = mesh[mesh.index('extern "C" bool katmed_mesh_radio_channel('):
              mesh.index('extern "C" void katmed_mesh_history_backend(')]
channel_stubs = r'''
#include <cassert>
#include <cstdint>
#define ESP_OK 0
using wifi_second_chan_t = int;
static bool active=true, read_error=false;
static unsigned reads=0;
static uint8_t actual=11;
static bool current_group(){return active;}
static int esp_wifi_get_channel(uint8_t *primary,wifi_second_chan_t *secondary){
    ++reads;*primary=actual;*secondary=0;return read_error ? -1 : ESP_OK;
}
'''
channel_tests = r'''
int main(){
    uint8_t channel=99;
    assert(!katmed_mesh_radio_channel(nullptr) && reads==0);
    active=false;
    assert(!katmed_mesh_radio_channel(&channel) && channel==0 && reads==0);
    active=true;
    assert(katmed_mesh_radio_channel(&channel) && channel==11);
    actual=1;assert(katmed_mesh_radio_channel(&channel) && channel==1);
    actual=14;assert(katmed_mesh_radio_channel(&channel) && channel==14);
    actual=0;assert(katmed_mesh_radio_channel(&channel) && channel==0);
    actual=15;assert(katmed_mesh_radio_channel(&channel) && channel==0);
    actual=6;read_error=true;
    assert(katmed_mesh_radio_channel(&channel) && channel==0);
}
'''
with tempfile.TemporaryDirectory(prefix='katmed-radio-channel-') as tmp:
    src=Path(tmp)/'check.cpp'
    binary=Path(tmp)/'check'
    src.write_text(channel_stubs+reader+channel_tests)
    subprocess.run(['c++','-std=c++17','-Wall','-Wextra','-Werror',str(src),'-o',str(binary)],check=True)
    subprocess.run([str(binary)],check=True)
print('Actual Mesh radio channel: inactive, live changes, invalid and SDK-error cases passed')
