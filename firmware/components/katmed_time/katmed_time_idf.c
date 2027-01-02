#include "katmed_time_idf.h"

#include <limits.h>
#include <stdatomic.h>
#include <string.h>
#include <sys/time.h>
#include "esp_netif_sntp.h"
#include "esp_sntp.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

typedef struct {
    uint64_t monotonic_ms;
    int64_t utc_ms;
    uint32_t server_ipv4;
} SntpObservation;

/* ESP-NETIF exposes one process-wide SNTP client. The callback runs outside
 * the application loop and only transfers the observation to a bounded queue. */
static QueueHandle_t s_observations;
static KatmedTime *s_owner;
static atomic_bool s_running;
static char s_server[64];
static atomic_uint_least32_t s_ip_generation;
static esp_err_t s_start_error;
static int64_t s_start_failed_at_us;
static atomic_uint_least32_t s_sync_server_ipv4;

uint32_t katmed_time_idf_sync_server_ipv4(uint32_t ip_generation)
{
    if (!ip_generation || !atomic_load_explicit(&s_running, memory_order_acquire) ||
        atomic_load_explicit(&s_ip_generation, memory_order_acquire) != ip_generation)
        return 0;
    const uint32_t address = atomic_load_explicit(&s_sync_server_ipv4, memory_order_acquire);
    /* A newer source publication also makes its generation visible here. */
    return atomic_load_explicit(&s_ip_generation, memory_order_relaxed) == ip_generation &&
        atomic_load_explicit(&s_running, memory_order_acquire) ? address : 0;
}

void katmed_time_idf_commit_sync_source(uint32_t server_ipv4)
{
    if (atomic_load_explicit(&s_running, memory_order_acquire))
        atomic_store_explicit(&s_sync_server_ipv4, server_ipv4, memory_order_release);
}

static void on_sntp_sync(struct timeval *tv)
{
    if (!atomic_load_explicit(&s_running, memory_order_acquire) ||
        !s_observations || !tv || tv->tv_sec <= 0 ||
        tv->tv_sec > INT64_MAX / 1000 || tv->tv_usec < 0 ||
        tv->tv_usec >= 1000000) return;
    const int64_t monotonic_us = esp_timer_get_time();
    if (monotonic_us < 0) return;
    const int64_t seconds_ms = (int64_t)tv->tv_sec * 1000;
    const int64_t fraction_ms = tv->tv_usec / 1000;
    if (seconds_ms > INT64_MAX - fraction_ms) return;
    SntpObservation observation = {
        .monotonic_ms = (uint64_t)monotonic_us / 1000u,
        .utc_ms = seconds_ms + fraction_ms,
    };
    /* The single-server configuration identifies slot zero unambiguously.
     * Carry the address with this observation until the application accepts it. */
#if CONFIG_LWIP_SNTP_MAX_SERVERS == 1
    const ip_addr_t *server = esp_sntp_getserver(0);
    if (server && IP_IS_V4(server)) observation.server_ipv4 = ip_2_ip4(server)->addr;
#endif
    (void)xQueueOverwrite(s_observations, &observation);
}

static bool valid_server(const uint8_t *name, size_t length)
{
    if (!name || length == 0 || length > 63) return false;
    for (size_t i = 0; i < length; ++i) {
        const uint8_t c = name[i];
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
              (c >= '0' && c <= '9') || c == '.' || c == '-')) return false;
    }
    return true;
}

static void stop_client(void)
{
    atomic_store_explicit(&s_running, false, memory_order_release);
    esp_netif_sntp_deinit();
    xQueueReset(s_observations);
    katmed_time_mark_holdover(s_owner);
    s_owner = NULL;
}

static esp_err_t remember_start_failure(esp_err_t error)
{
    s_start_error = error;
    s_start_failed_at_us = esp_timer_get_time();
    return error;
}

esp_err_t katmed_time_idf_set_root(KatmedTime *time, bool is_root, uint32_t ip_generation,
                                   const uint8_t *ntp_server, size_t length)
{
    if (!time || !time->domain) return ESP_ERR_INVALID_ARG;
    if (s_owner && s_owner != time) return ESP_ERR_INVALID_STATE;
    const bool needed = is_root && ip_generation != 0;
    if (!needed) {
        if (s_owner == time) {
            stop_client();
            memset(s_server, 0, sizeof(s_server));
        }
        s_start_error = ESP_OK;
        return ESP_OK;
    }
    if (!valid_server(ntp_server, length)) return ESP_ERR_INVALID_ARG;
    const bool running = atomic_load_explicit(&s_running, memory_order_acquire);
    const bool same_config = atomic_load_explicit(&s_ip_generation, memory_order_relaxed) == ip_generation &&
        strlen(s_server) == length && memcmp(s_server, ntp_server, length) == 0;
    if (same_config && running) return ESP_OK;
    if (same_config && s_start_error != ESP_OK) {
        const int64_t now = esp_timer_get_time();
        if (s_start_failed_at_us >= 0 && now >= s_start_failed_at_us &&
            now - s_start_failed_at_us < 1000000)
            return s_start_error;
    }
    if (running) stop_client();

    atomic_store_explicit(&s_sync_server_ipv4, 0, memory_order_relaxed);
    atomic_store_explicit(&s_ip_generation, ip_generation, memory_order_release);
    memcpy(s_server, ntp_server, length);
    s_server[length] = 0;
    if (!s_observations) {
        s_observations = xQueueCreate(1, sizeof(SntpObservation));
        if (!s_observations) return remember_start_failure(ESP_ERR_NO_MEM);
    }
    esp_sntp_config_t config = ESP_NETIF_SNTP_DEFAULT_CONFIG(s_server);
    config.start = false;
    config.wait_for_sync = false;
    config.sync_cb = on_sntp_sync;

    // ESP-NETIF cleans up its own partial init. We can deinitialize only after success.
    esp_err_t result = esp_netif_sntp_init(&config);
    if (result != ESP_OK) return remember_start_failure(result);
    s_owner = time;
    atomic_store_explicit(&s_running, true, memory_order_release);
    result = esp_netif_sntp_start();
    if (result != ESP_OK) {
        stop_client();
        return remember_start_failure(result);
    }
    s_start_error = ESP_OK;
    return ESP_OK;
}

bool katmed_time_idf_poll(KatmedTime *time, ClockSample *new_sync, uint32_t *server_ipv4)
{
    if (!time || !new_sync || !server_ipv4 || time != s_owner ||
        !atomic_load_explicit(&s_running, memory_order_acquire) ||
        !s_observations) return false;
    SntpObservation observation;
    if (xQueueReceive(s_observations, &observation, 0) != pdTRUE ||
        !katmed_time_accept_utc(time, observation.monotonic_ms,
                                observation.utc_ms, CLOCK_SYNCHRONIZED)) return false;
    *new_sync = katmed_time_sample(time, observation.monotonic_ms);
    if (!new_sync->utc_valid) return false;
    *server_ipv4 = observation.server_ipv4;
    return true;
}
