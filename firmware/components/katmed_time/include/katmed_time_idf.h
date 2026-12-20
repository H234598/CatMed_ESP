#ifndef KATMED_TIME_IDF_H
#define KATMED_TIME_IDF_H

#include <stddef.h>
#include "esp_err.h"
#include "katmed_time.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Call on root/IP role changes. Only the root with a configured server and
 * a real IP connection may start SNTP. A zero generation stops it; a new
 * generation restarts the client even when the server name is unchanged.
 * Failed starts for the same configuration are retried at most once per second. */
esp_err_t katmed_time_idf_set_root(KatmedTime *time, bool is_root, uint32_t ip_generation,
                                   const uint8_t *ntp_server, size_t length);

/* IPv4 (network byte order) of the last accepted local SNTP observation
 * on the caller's STA generation. Returns zero when that source is unknown. */
uint32_t katmed_time_idf_sync_server_ipv4(uint32_t ip_generation);

/* Nonblocking. Returns a sample and its server IPv4 on success. */
bool katmed_time_idf_poll(KatmedTime *time, ClockSample *new_sync, uint32_t *server_ipv4);

/* Publish the address only after the application accepts EVENT_TIME_SYNC. */
void katmed_time_idf_commit_sync_source(uint32_t server_ipv4);

#ifdef __cplusplus
}
#endif
#endif
