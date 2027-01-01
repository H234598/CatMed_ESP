#include "katmed_web.h"
#include "katmed_source_export.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <strings.h>
#include <time.h>
#include <stdatomic.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_https_server.h"
#include "esp_key_config.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "katmed_config_bridge.h"
#include "katmed_web_auth.h"
#include "katmed_web_acme_route.h"
#include "katmed_web_identity.h"
#include "katmed_web_server_journal.h"
#include "katmed_web_server_validation.h"
#include "katmed_web_media.h"
#include "katmed_web_policy.h"
#include "mbedtls/md.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509_crt.h"
#include "mbedtls/oid.h"
#include "psa/crypto.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#if CONFIG_IDF_TARGET_ESP32C6
#include "lwip/opt.h"
#include "lwip/priv/sockets_priv.h"
#include "lwip/sys.h"
#endif
#if defined(KATMED_WEB_SECURITY_JS_GZIP) || defined(KATMED_WEB_JS_BLOCKS)
#include "miniz.h"
#endif
#ifdef KATMED_WEB_SECURITY_JS_GZIP
#include "esp_rom_crc.h"
#endif

extern const unsigned char _binary_index_html_start[];
extern const unsigned char _binary_index_html_end[];
extern const unsigned char _binary_style_css_start[];
extern const unsigned char _binary_style_css_end[];
extern const unsigned char _binary_app_js_start[];
extern const unsigned char _binary_app_js_end[];
extern const unsigned char _binary_i18n_js_start[];
extern const unsigned char _binary_i18n_js_end[];

#define WEB_TAG "katmed_web"
#define BODY_MAX 8192u
#define BRIDGE_TIMEOUT_MS 1500u
#define PRE_FREE_INTERNAL (48u * 1024u)
#define PRE_LARGEST_INTERNAL (16u * 1024u)
#define PRE_FREE_DMA (8u * 1024u)
#define PRE_LARGEST_DMA (2u * 1024u)
#define POST_FREE_INTERNAL (32u * 1024u)
#define POST_FREE_DMA (6u * 1024u)
#define POST_LARGEST_INTERNAL (12u * 1024u)
#define POST_LARGEST_DMA 1024u
#define LIVE_FREE_INTERNAL (12u * 1024u)
#define LIVE_FREE_DMA (4u * 1024u)

typedef struct {
    nvs_handle_t nvs;
    KatmedWebIdentity identity;
    KatmedServerRecord *server_identity;
    KatmedServerRecord *server_pending;
    KatmedServerRecord *server_previous;
    unsigned server_pending_slot;
    uint64_t server_probe_deadline_ms;
    const char *server_result;
    bool server_quarantined;
    psa_key_id_t tls_key_id;
    esp_key_config_t tls_key_config;
    KatmedWebAuth auth;
    httpd_handle_t https;
    httpd_handle_t redirect;
    int certificate_fd;
    bool certificate_verified;
    uint8_t certificate_fingerprint[32];
    uint64_t restart_due_ms;
    uint64_t retry_due_ms;
    bool nvs_open;
    bool started;
    bool restart_pending;
    KatmedWebServices services;
    char request_body[BODY_MAX + 1];
    SemaphoreHandle_t auth_mutex;
    char acme_identifier[KATMED_WEB_IDENTIFIER_MAX];
    bool identifier_ready;
} WebContext;

static WebContext web = {.certificate_fd = -1};
static atomic_bool server_probe_active;
static atomic_bool server_probe_seen;

#if CONFIG_IDF_TARGET_ESP32C6
/* Diagnostic only: the SDK's debug accessor exposes its actual socket slots.
 * Copy slot state under the same protection used by lwIP's allocator. A later
 * getsockname() may race a close, so port buckets are best-effort, not owners. */
static struct {
    uint64_t next_sample_ms;
    uint64_t next_report_ms;
    unsigned reports;
    unsigned occupied;
    unsigned retained;
    unsigned available;
    bool sampled;
} socket_diag;

static void web_socket_diag_sample(uint64_t now_ms, bool force)
{
    if (!force && now_ms < socket_diag.next_sample_ms) return;
    socket_diag.next_sample_ms = now_ms + (now_ms < 120000u ? 250u : 5000u);

    int fds[CONFIG_LWIP_MAX_SOCKETS];
    unsigned count = 0, retained = 0, available = 0;
    SYS_ARCH_DECL_PROTECT(level);
    SYS_ARCH_PROTECT(level);
    for (unsigned i = 0; i < CONFIG_LWIP_MAX_SOCKETS; ++i) {
        int fd = LWIP_SOCKET_OFFSET + (int)i;
        struct lwip_sock *slot = lwip_socket_dbg_get_socket(fd);
        if (slot && slot->conn) fds[count++] = fd;
        else if (slot && slot->fd_used) ++retained;
        else ++available;
    }
    SYS_ARCH_UNPROTECT(level);

    bool changed = !socket_diag.sampled || count != socket_diag.occupied ||
                   retained != socket_diag.retained || available != socket_diag.available;
    socket_diag.occupied = count;
    socket_diag.retained = retained;
    socket_diag.available = available;
    socket_diag.sampled = true;
    if (!force && !changed && now_ms < socket_diag.next_report_ms) return;
    if (socket_diag.reports >= 128u) {
        if (socket_diag.reports == 128u) {
            ++socket_diag.reports;
            ESP_LOGI(WEB_TAG, "socket slot diagnostic report limit reached");
        }
        return;
    }
    socket_diag.next_report_ms = now_ms + 30000u;

    unsigned web80 = 0, web443 = 0, other = 0, unclassified = 0;
    for (unsigned i = 0; i < count; ++i) {
        struct sockaddr_storage local = {0};
        socklen_t len = sizeof(local);
        if (getsockname(fds[i], (struct sockaddr *)&local, &len) != 0) {
            ++unclassified;
            continue;
        }
        uint16_t port = 0;
        if (local.ss_family == AF_INET)
            port = ntohs(((struct sockaddr_in *)&local)->sin_port);
        else if (local.ss_family == AF_INET6)
            port = ntohs(((struct sockaddr_in6 *)&local)->sin6_port);
        else {
            ++unclassified;
            continue;
        }
        if (port == 80u) ++web80;
        else if (port == 443u) ++web443;
        else ++other;
    }
    ++socket_diag.reports;
    ESP_LOGI(WEB_TAG,
             "socket slots sample=%u up_ms=%llu total=%u active=%u retained=%u free=%u local80=%u local443=%u other=%u unknown=%u",
             socket_diag.reports, (unsigned long long)now_ms,
             (unsigned)CONFIG_LWIP_MAX_SOCKETS, count, retained, available,
             web80, web443, other, unclassified);
}
#else
static void web_socket_diag_sample(uint64_t now_ms, bool force)
{
    (void)now_ms;
    (void)force;
}
#endif

static uint64_t monotonic_ms(void)
{
    return (uint64_t)(esp_timer_get_time() / 1000);
}

static void wipe(void *ptr, size_t len)
{
    volatile uint8_t *p = ptr;
    while (len--) *p++ = 0;
}

static bool random_bytes(void *context, uint8_t *out, size_t len)
{
    (void)context;
    esp_fill_random(out, len);
    return true;
}

static bool derive_password(void *context, const char *password,
                            const uint8_t salt[16], uint8_t out[32])
{
    (void)context;
    if (password == NULL || salt == NULL || out == NULL || psa_crypto_init() != PSA_SUCCESS)
        return false;
    psa_key_derivation_operation_t operation = PSA_KEY_DERIVATION_OPERATION_INIT;
    psa_status_t status = psa_key_derivation_setup(
        &operation, PSA_ALG_PBKDF2_HMAC(PSA_ALG_SHA_256));
    if (status == PSA_SUCCESS)
        status = psa_key_derivation_input_integer(
            &operation, PSA_KEY_DERIVATION_INPUT_COST, KATMED_WEB_PBKDF2_ROUNDS);
    if (status == PSA_SUCCESS)
        status = psa_key_derivation_input_bytes(
            &operation, PSA_KEY_DERIVATION_INPUT_SALT, salt, 16);
    if (status == PSA_SUCCESS)
        status = psa_key_derivation_input_bytes(
            &operation, PSA_KEY_DERIVATION_INPUT_PASSWORD,
            (const uint8_t *)password, strlen(password));
    if (status == PSA_SUCCESS)
        status = psa_key_derivation_output_bytes(&operation, out, 32);
    psa_status_t abort_status = psa_key_derivation_abort(&operation);
    return status == PSA_SUCCESS && abort_status == PSA_SUCCESS;
}

static int sha256_bytes(const uint8_t *input, size_t length, uint8_t output[32])
{
    const mbedtls_md_info_t *info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    return info == NULL ? -1 : mbedtls_md(info, input, length, output);
}

/* Readers never use auth_mutex: its lifetime ends when the Web owner stops.
 * Keep crypto, listener operations and all blocking calls out of this lock. */
static portMUX_TYPE bootstrap_snapshot_lock = portMUX_INITIALIZER_UNLOCKED;
static KatmedWebBootstrapSnapshot bootstrap_snapshot = {.origin_revision = 1};
static uint64_t bootstrap_generation;
static bool bootstrap_origin_pending;

static void invalidate_bootstrap_snapshot(void)
{
    portENTER_CRITICAL(&bootstrap_snapshot_lock);
    bootstrap_snapshot.generation = 0;
    portEXIT_CRITICAL(&bootstrap_snapshot_lock);
}

/* Called with bootstrap_snapshot_lock held. */
static bool bootstrap_snapshot_available(void)
{
    return bootstrap_snapshot.generation != 0 && !bootstrap_origin_pending &&
           bootstrap_snapshot.origin_revision != UINT64_MAX;
}

bool katmed_web_bootstrap_snapshot(KatmedWebBootstrapSnapshot *out)
{
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    portENTER_CRITICAL(&bootstrap_snapshot_lock);
    const bool available = bootstrap_snapshot_available();
    if (available) *out = bootstrap_snapshot;
    portEXIT_CRITICAL(&bootstrap_snapshot_lock);
    return available;
}

bool katmed_web_bootstrap_snapshot_matches(uint64_t generation, uint64_t origin_revision)
{
    portENTER_CRITICAL(&bootstrap_snapshot_lock);
    const bool matches = bootstrap_snapshot_available() &&
                         bootstrap_snapshot.generation == generation &&
                         bootstrap_snapshot.origin_revision == origin_revision;
    portEXIT_CRITICAL(&bootstrap_snapshot_lock);
    return matches;
}

static bool describe_bootstrap_leaf(const uint8_t *der, size_t len,
                                    KatmedWebBootstrapSnapshot *snapshot)
{
    if (!der || !len || len > KATMED_WEB_SERVER_CERT_MAX) return false;
    mbedtls_x509_crt cert;
    mbedtls_x509_crt_init(&cert);
    const mbedtls_x509_buf *dns = NULL;
    bool valid = mbedtls_x509_crt_parse_der_nocopy(&cert, der, len) == 0 &&
                 cert.raw.len == len;
    for (const mbedtls_x509_sequence *san = &cert.subject_alt_names;
         valid && san; san = san->next) {
        if (san->buf.tag != (MBEDTLS_ASN1_CONTEXT_SPECIFIC | MBEDTLS_X509_SAN_DNS_NAME))
            continue;
        valid = !dns && san->buf.p && san->buf.len &&
                san->buf.len < sizeof(snapshot->dns_san) &&
                !memchr(san->buf.p, '\0', san->buf.len);
        dns = &san->buf;
    }
    if (valid && dns) {
        memcpy(snapshot->dns_san, dns->p, dns->len);
        snapshot->dns_san[dns->len] = '\0';
        valid = katmed_web_identifier_valid(snapshot->dns_san) &&
                sha256_bytes(der, len, snapshot->sha256) == 0;
    }
    valid = valid && dns != NULL;
    mbedtls_x509_crt_free(&cert);
    return valid;
}

/* The final publisher and restart scheduling are ordered by auth_mutex.
 * The Main owner serializes start and stop. */
static void publish_bootstrap_snapshot(KatmedWebBootstrapSnapshot *snapshot, const char *authority)
{
    portENTER_CRITICAL(&bootstrap_snapshot_lock);
    if (bootstrap_generation != UINT64_MAX && bootstrap_snapshot.origin_revision != UINT64_MAX) {
        snapshot->generation = ++bootstrap_generation;
        snapshot->origin_revision = bootstrap_snapshot.origin_revision;
        memcpy(snapshot->authority, authority, strlen(authority) + 1);
        bootstrap_snapshot = *snapshot;
    }
    portEXIT_CRITICAL(&bootstrap_snapshot_lock);
}

static bool commit_auth(void *context, const KatmedWebAuthRecord *record)
{
    WebContext *w = context;
    if (!w->nvs_open || !katmed_source_writer_enter()) return false;
    bool ok = nvs_set_blob(w->nvs, "auth", record, sizeof(*record)) == ESP_OK &&
              nvs_commit(w->nvs) == ESP_OK;
    katmed_source_writer_leave();
    return ok;
}

static bool load_auth(WebContext *w)
{
    KatmedWebAuthRecord stored;
    size_t len = sizeof(stored);
    esp_err_t err = nvs_get_blob(w->nvs, "auth", &stored, &len);
    if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) return false;
    if (err == ESP_OK && len != sizeof(stored)) return false;
    bool ok = katmed_web_auth_init(&w->auth,
        err == ESP_OK ? &stored : NULL,
        random_bytes, derive_password, commit_auth, w, monotonic_ms());
    wipe(&stored, sizeof(stored));
    return ok;
}

static bool load_identifier(WebContext *w)
{
    size_t size=sizeof(w->acme_identifier);
    memset(w->acme_identifier,0,size);
    esp_err_t err=nvs_get_str(w->nvs,"acme_id",w->acme_identifier,&size);
    w->identifier_ready=(err==ESP_ERR_NVS_NOT_FOUND ||
        (err==ESP_OK && size && size<=sizeof(w->acme_identifier) &&
         w->acme_identifier[size-1]==0 && katmed_web_identifier_valid(w->acme_identifier)));
    return w->identifier_ready;
}

bool katmed_web_acme_identifier(char *out, size_t capacity)
{
    if (!out || !capacity || !web.auth_mutex) return false;
    xSemaphoreTake(web.auth_mutex,portMAX_DELAY);
    size_t n=strnlen(web.acme_identifier,sizeof(web.acme_identifier));
    bool ok=web.nvs_open && web.identifier_ready && n<capacity;
    if (ok) memcpy(out,web.acme_identifier,n+1);
    xSemaphoreGive(web.auth_mutex);
    return ok;
}

/* Only called by the authenticated HTTP task under auth_mutex. No other Web
 * NVS key is replaced; commit failure quarantines name trust until reload. */
static bool save_identifier(WebContext *w, const char *value)
{
    if (!w->nvs_open || !w->identifier_ready ||
        !katmed_web_identifier_valid(value) || !katmed_source_writer_enter()) return false;
#ifdef ESP_PLATFORM
    const bool changed = strcmp(w->acme_identifier, value) != 0;
    if (changed) {
        portENTER_CRITICAL(&bootstrap_snapshot_lock);
        bootstrap_origin_pending = true;
        portEXIT_CRITICAL(&bootstrap_snapshot_lock);
    }
#endif
    bool ok=nvs_set_str(w->nvs,"acme_id",value)==ESP_OK && nvs_commit(w->nvs)==ESP_OK;
    katmed_source_writer_leave();
    if (ok) memcpy(w->acme_identifier,value,strlen(value)+1);
    else w->identifier_ready=false;
#ifdef ESP_PLATFORM
    if (changed || !ok) {
        portENTER_CRITICAL(&bootstrap_snapshot_lock);
        if (bootstrap_snapshot.origin_revision != UINT64_MAX)
            ++bootstrap_snapshot.origin_revision;
        if (ok) memcpy(bootstrap_snapshot.authority, value, strlen(value)+1);
        else bootstrap_snapshot.generation = 0;
        bootstrap_origin_pending = false;
        portEXIT_CRITICAL(&bootstrap_snapshot_lock);
    }
#endif
    return ok;
}

static bool resources_allow(bool after_start, const char *site, const char *snapshot_stage)
{
    (void)snapshot_stage;
    const uint32_t internal = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    const uint32_t dma = MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    size_t internal_free = heap_caps_get_free_size(internal);
    size_t internal_largest = heap_caps_get_largest_free_block(internal);
    size_t dma_free = heap_caps_get_free_size(dma);
    size_t dma_largest = heap_caps_get_largest_free_block(dma);
#if CONFIG_IDF_TARGET_ESP32C3
    if (snapshot_stage) {
        ESP_LOGI("katmed_heap",
                 "startup stage=%s internal_free=%zu internal_largest=%zu "
                 "dma_free=%zu dma_largest=%zu",
                 snapshot_stage, internal_free, internal_largest, dma_free, dma_largest);
    }
#endif
    const unsigned min_internal_free = after_start ? POST_FREE_INTERNAL : PRE_FREE_INTERNAL;
    const unsigned min_internal_largest = after_start ? POST_LARGEST_INTERNAL : PRE_LARGEST_INTERNAL;
    const unsigned min_dma_free = after_start ? POST_FREE_DMA : PRE_FREE_DMA;
    const unsigned min_dma_largest = after_start ? POST_LARGEST_DMA : PRE_LARGEST_DMA;
    const bool allowed = internal_free >= min_internal_free &&
                         internal_largest >= min_internal_largest &&
                         dma_free >= min_dma_free && dma_largest >= min_dma_largest;
    if (!allowed && site)
        ESP_LOGW(WEB_TAG,
                 "HTTPS resource admission rejected site=%s err=%s (0x%x) internal_free=%zu/%u "
                 "internal_largest=%zu/%u dma_free=%zu/%u dma_largest=%zu/%u",
                 site, esp_err_to_name(ESP_ERR_NO_MEM), (unsigned)ESP_ERR_NO_MEM,
                 internal_free, min_internal_free, internal_largest, min_internal_largest,
                 dma_free, min_dma_free, dma_largest, min_dma_largest);
    return allowed;
}

static bool certificate_time_valid(const mbedtls_x509_crt *cert)
{
    /* The firmware may boot before time sync. Certificate login waits until
     * plausible UTC is available; password login remains usable meanwhile. */
    time_t now = time(NULL);
    if (now < 1577836800) return false; /* 2020-01-01 UTC */
    struct tm utc;
    if (!gmtime_r(&now, &utc)) return false;
    int y = utc.tm_year + 1900, mon = utc.tm_mon + 1, d = utc.tm_mday;
    const mbedtls_x509_time *a = &cert->valid_from, *b = &cert->valid_to;
    int64_t value = (((((int64_t)y * 100 + mon) * 100 + d) * 100 + utc.tm_hour) * 100 +
                     utc.tm_min) * 100 + utc.tm_sec;
    int64_t first = (((((int64_t)a->year * 100 + a->mon) * 100 + a->day) * 100 + a->hour) * 100 +
                     a->min) * 100 + a->sec;
    int64_t last = (((((int64_t)b->year * 100 + b->mon) * 100 + b->day) * 100 + b->hour) * 100 +
                    b->min) * 100 + b->sec;
    return value >= first && value <= last;
}

#if CONFIG_IDF_TARGET_ESP32C6
/* HTTPD owns this optional verified identity for exactly one TLS session.
 * A second connection must not replace the first client's certificate login. */
typedef struct {
    uint8_t fingerprint[32];
} CertificateSession;

static void free_certificate_session(void *ctx)
{
    if (!ctx) return;
    wipe(ctx, sizeof(CertificateSession));
    free(ctx);
}
#endif

/* Private endpoint correlation: only qualified Main may retain raw serial tuples.
 * Stack-only snapshots; no network API, persistent registry or socket policy change. */
#if CONFIG_IDF_TARGET_ESP32C6
typedef struct {
    uint8_t family;
    uint16_t port;
    uint8_t address[16];
} TlsEndpoint;

static bool tls_endpoint_canonical(const struct sockaddr_storage *storage,
                                   socklen_t length, TlsEndpoint *out)
{
    *out = (TlsEndpoint){0};
    if (length < sizeof(storage->ss_family) || length > sizeof(*storage)) return false;
    if (storage->ss_family == AF_INET && length >= sizeof(struct sockaddr_in)) {
        struct sockaddr_in value;
        memcpy(&value, storage, sizeof(value));
        out->family = 4;
        out->port = ntohs(value.sin_port);
        memcpy(out->address, &value.sin_addr, 4);
    } else if (storage->ss_family == AF_INET6 && length >= sizeof(struct sockaddr_in6)) {
        struct sockaddr_in6 value;
        memcpy(&value, storage, sizeof(value));
        /* Scope IDs are interface-local and cannot safely be compared across hosts. */
        if (value.sin6_scope_id != 0) return false;
        out->port = ntohs(value.sin6_port);
        bool mapped = IN6_IS_ADDR_V4MAPPED(&value.sin6_addr);
        out->family = mapped ? 4 : 6;
        memcpy(out->address, value.sin6_addr.s6_addr + (mapped ? 12 : 0), mapped ? 4 : 16);
    } else {
        return false;
    }
    uint8_t any = 0;
    for (size_t i = 0; i < sizeof(out->address); ++i) any |= out->address[i];
    return out->port != 0 && any != 0;
}

static bool tls_endpoint_pair(int fd, TlsEndpoint out[2])
{
    for (unsigned i = 0; i < 2; ++i) {
        struct sockaddr_storage storage = {0};
        socklen_t length = sizeof(storage);
        int result = i ? getpeername(fd, (struct sockaddr *)&storage, &length) :
                         getsockname(fd, (struct sockaddr *)&storage, &length);
        if (result != 0 || !tls_endpoint_canonical(&storage, length, &out[i])) return false;
    }
    return true;
}

static void tls_endpoint_diagnostic(esp_tls_t *tls, int fd)
{
    TlsEndpoint first[2], second[2];
    bool valid = fd >= 0 && tls_endpoint_pair(fd, first) && tls_endpoint_pair(fd, second);
    int current_fd = -1;
    valid = valid && esp_tls_get_conn_sockfd(tls, &current_fd) == ESP_OK && current_fd == fd;
    for (unsigned i = 0; valid && i < 2; ++i) {
        valid = first[i].family == second[i].family && first[i].port == second[i].port &&
                memcmp(first[i].address, second[i].address, sizeof(first[i].address)) == 0;
    }
    if (!valid) {
        ESP_LOGI(WEB_TAG, "TLS endpoint schema=1 valid=0 fd=%d boot_ms=%" PRIu64,
                 fd, monotonic_ms());
        return;
    }
    char address[2][33];
    static const char hex[] = "0123456789abcdef";
    for (unsigned i = 0; i < 2; ++i) {
        for (unsigned j = 0; j < 16; ++j) {
            address[i][2*j] = hex[first[i].address[j] >> 4];
            address[i][2*j+1] = hex[first[i].address[j] & 15];
        }
        address[i][32] = 0;
    }
    ESP_LOGI(WEB_TAG, "TLS endpoint schema=1 valid=1 fd=%d boot_ms=%" PRIu64
             " local_family=%u local_addr=%s local_port=%u peer_family=%u peer_addr=%s peer_port=%u",
             fd, monotonic_ms(), (unsigned)first[0].family, address[0], (unsigned)first[0].port,
             (unsigned)first[1].family, address[1], (unsigned)first[1].port);
}
#endif /* C6 endpoint correlation */

static void tls_session_callback(esp_https_server_user_cb_arg_t *arg)
{
    if (!arg) return;
    const char *event = arg->user_cb_state == HTTPD_SSL_USER_CB_SESS_CREATE ? "CREATE" :
                        arg->user_cb_state == HTTPD_SSL_USER_CB_SESS_CLOSE ? "CLOSE" :
                        arg->user_cb_state == HTTPD_SSL_USER_CB_SESS_ERROR ? "ERROR" : "UNKNOWN";
    if (!arg->tls) {
        ESP_LOGI(WEB_TAG, "TLS hook event=%s fd=-1 fd_state=NO_TLS", event);
        return;
    }
    int fd = -1;
    esp_err_t fd_result = esp_tls_get_conn_sockfd(arg->tls, &fd);
    if (fd_result != ESP_OK) fd = -1;
    ESP_LOGI(WEB_TAG, "TLS hook event=%s fd=%d fd_result=%d", event, fd, (int)fd_result);
    if (fd_result != ESP_OK) return;
    /* esp_https_server emits SESS_CREATE only after the TLS handshake has
     * completed. This listener was configured from web.server_identity, so a
     * successful session while the candidate probe is armed proves that the
     * candidate listener actually served TLS before its NVS marker is moved. */
    if (arg->user_cb_state == HTTPD_SSL_USER_CB_SESS_CREATE &&
        atomic_load_explicit(&server_probe_active, memory_order_acquire))
        atomic_store_explicit(&server_probe_seen, true, memory_order_release);
#if CONFIG_IDF_TARGET_ESP32C6
    if (arg->user_cb_state == HTTPD_SSL_USER_CB_SESS_CREATE) tls_endpoint_diagnostic(arg->tls, fd);
#endif
    if (arg->user_cb_state == HTTPD_SSL_USER_CB_SESS_CLOSE) {
        if (web.certificate_fd == fd) {
            web.certificate_fd = -1;
            web.certificate_verified = false;
            wipe(web.certificate_fingerprint, sizeof(web.certificate_fingerprint));
        }
        return;
    }
    web.certificate_fd = fd;
    web.certificate_verified = false;
    wipe(web.certificate_fingerprint, sizeof(web.certificate_fingerprint));
    const uint32_t internal = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    const uint32_t dma = MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    const size_t internal_free = heap_caps_get_free_size(internal);
    size_t dma_free = 0, dma_largest = 0;
    bool decision_dma_free = false, decision_dma_largest = false;
    bool reject = internal_free < LIVE_FREE_INTERNAL;
    if (!reject) {
        decision_dma_free = true;
        dma_free = heap_caps_get_free_size(dma);
        reject = dma_free < LIVE_FREE_DMA;
    }
    if (!reject) {
        decision_dma_largest = true;
        dma_largest = heap_caps_get_largest_free_block(dma);
        reject = dma_largest < 1024u;
    }
    if (reject) {
        const char *reason = !decision_dma_free ? "INTERNAL_FREE" :
                             !decision_dma_largest ? "DMA_FREE" : "DMA_LARGEST";
        /* Preserve the original short-circuit decision. Missing operands are
         * later sequential diagnostics, never re-read to decide admission. */
        if (!decision_dma_free) dma_free = heap_caps_get_free_size(dma);
        if (!decision_dma_largest) dma_largest = heap_caps_get_largest_free_block(dma);
        ESP_LOGW(WEB_TAG, "TLS resource reject fd=%d reason=%s internal_free=%zu/%u "
                 "dma_free=%zu/%u dma_largest=%zu/1024 decision_dma_free=%d "
                 "decision_dma_largest=%d samples_sequential=1",
                 fd, reason, internal_free, LIVE_FREE_INTERNAL, dma_free,
                 LIVE_FREE_DMA, dma_largest, decision_dma_free, decision_dma_largest);
        if (web.https) {
            esp_err_t result = httpd_sess_trigger_close(web.https, fd);
            ESP_LOGW(WEB_TAG, "TLS close request fd=%d result=%d", fd, (int)result);
        } else {
            ESP_LOGW(WEB_TAG, "TLS close request fd=%d state=NO_SERVER", fd);
        }
        return;
    }
    if (web.auth.record.cert_len == 0) return;
    mbedtls_ssl_context *ssl = esp_tls_get_ssl_context(arg->tls);
    if (!ssl || mbedtls_ssl_get_verify_result(ssl) != 0) return;
    const mbedtls_x509_crt *peer = mbedtls_ssl_get_peer_cert(ssl);
    if (!peer || peer->next || !certificate_time_valid(peer)) return;
    if (sha256_bytes(peer->raw.p, peer->raw.len,
                     web.certificate_fingerprint) != 0) return;
    web.certificate_verified = katmed_web_auth_equal(
        web.certificate_fingerprint, web.auth.record.client_fingerprint, 32);
#if CONFIG_IDF_TARGET_ESP32C6
    if (web.certificate_verified && web.https) {
        CertificateSession *session = calloc(1, sizeof(*session));
        if (!session) return; /* Missing session identity fails closed. */
        memcpy(session->fingerprint, web.certificate_fingerprint, 32);
        httpd_sess_set_ctx(web.https, fd, session, free_certificate_session);
    }
#endif
}

static bool certificate_on_request(httpd_req_t *req, uint8_t out[32])
{
    int fd = httpd_req_to_sockfd(req);
#if CONFIG_IDF_TARGET_ESP32C6
    if (fd < 0 || !web.https) return false;
    const CertificateSession *session = httpd_sess_get_ctx(web.https, fd);
    if (!session || !web.auth.record.cert_len ||
        !katmed_web_auth_equal(session->fingerprint,
                              web.auth.record.client_fingerprint, 32)) return false;
    memcpy(out, session->fingerprint, 32);
#else
    if (!web.certificate_verified || fd < 0 || fd != web.certificate_fd) return false;
    memcpy(out, web.certificate_fingerprint, 32);
#endif
    return true;
}

static bool stop_listeners(void)
{
#ifdef ESP_PLATFORM
    invalidate_bootstrap_snapshot();
#endif
    if (web.redirect) {
        if (httpd_stop(web.redirect) != ESP_OK) {
            ESP_LOGE(WEB_TAG, "HTTP redirect stop failed");
            return false;
        }
        web.redirect = NULL;
    }
    if (web.https) {
        if (httpd_ssl_stop(web.https) != ESP_OK) {
            ESP_LOGE(WEB_TAG, "HTTPS server stop failed");
            return false;
        }
        web.https = NULL;
    }
    /* The HTTPS server borrows this PSA key for every TLS session. Release it
     * only after httpd_ssl_stop has closed those sessions. */
    if (web.tls_key_id != PSA_KEY_ID_NULL) {
        if (psa_destroy_key(web.tls_key_id) == PSA_SUCCESS) {
            web.tls_key_id = PSA_KEY_ID_NULL;
            wipe(&web.tls_key_config, sizeof(web.tls_key_config));
        } else {
            ESP_LOGE(WEB_TAG, "HTTPS server key release failed");
            return false;
        }
    }
    web.started = false;
    web.certificate_fd = -1;
    web.certificate_verified = false;
    wipe(web.certificate_fingerprint, sizeof(web.certificate_fingerprint));
    return true;
}

/* URI handler registration and request logic follow below. */

static esp_err_t reply(httpd_req_t *req, const char *status, const char *body)
{
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "X-Content-Type-Options", "nosniff");
    httpd_resp_set_hdr(req, "Referrer-Policy", "no-referrer");
    return httpd_resp_send(req, body, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t error_reply(httpd_req_t *req, const char *status, const char *error)
{
    char text[96];
    snprintf(text, sizeof(text), "{\"error\":\"%s\"}", error);
    return reply(req, status, text);
}

static esp_err_t json_reply(httpd_req_t *req, const char *status, cJSON *obj)
{
    if (!obj) return error_reply(req, "503 Service Unavailable", "memory");
    char *text = cJSON_PrintUnformatted(obj);
    cJSON_Delete(obj);
    if (!text) return error_reply(req, "503 Service Unavailable", "memory");
    esp_err_t result = reply(req, status, text);
    cJSON_free(text);
    return result;
}

static bool request_host(httpd_req_t *req, char host[KATMED_WEB_IDENTIFIER_MAX])
{
    int fd = httpd_req_to_sockfd(req);
    struct sockaddr_storage local = {0};
    socklen_t length = sizeof(local);
    if (fd < 0 || getsockname(fd, (struct sockaddr *)&local, &length) != 0 ||
        length < sizeof(struct sockaddr_in)) return false;
    const void *address = NULL;
    if (local.ss_family == AF_INET) {
        address = &((struct sockaddr_in *)&local)->sin_addr;
    } else if (local.ss_family == AF_INET6 &&
               length >= sizeof(struct sockaddr_in6) &&
               IN6_IS_ADDR_V4MAPPED(&((struct sockaddr_in6 *)&local)->sin6_addr)) {
        address = &((struct sockaddr_in6 *)&local)->sin6_addr.s6_addr[12];
    }
    char local_ip[INET_ADDRSTRLEN];
    if (!address || !inet_ntop(AF_INET, address, local_ip, sizeof(local_ip))) return false;
    size_t header_length = httpd_req_get_hdr_value_len(req, "Host");
    if (header_length == 0 || header_length >= KATMED_WEB_IDENTIFIER_MAX+6u) return false;
    char supplied[KATMED_WEB_IDENTIFIER_MAX+6u];
    if (httpd_req_get_hdr_value_str(req, "Host", supplied, sizeof(supplied)) != ESP_OK)
        return false;
    char identifier[KATMED_WEB_IDENTIFIER_MAX]={0};
    /* If a commit became uncertain, numeric local access remains available
     * for recovery; no configured name is trusted from stale RAM. */
    (void)katmed_web_acme_identifier(identifier,sizeof(identifier));
    return katmed_web_resolve_authority(local_ip,identifier,supplied,
                                        req->handle==web.redirect ? 80 : 443,host);
}

static bool same_origin(httpd_req_t *req)
{
    char host[KATMED_WEB_IDENTIFIER_MAX];
    if (!request_host(req, host)) return false;
    size_t length = httpd_req_get_hdr_value_len(req, "Origin");
    if (length == 0 || length >= KATMED_WEB_IDENTIFIER_MAX+14u) return false;
    char supplied[KATMED_WEB_IDENTIFIER_MAX+14u];
    if (httpd_req_get_hdr_value_str(req, "Origin", supplied, sizeof(supplied)) != ESP_OK)
        return false;
    return katmed_web_same_origin(host,supplied);
}

static bool get_cookie(httpd_req_t *req, char value[KATMED_WEB_TOKEN_HEX + 1])
{
    size_t length = httpd_req_get_hdr_value_len(req, "Cookie");
    if (length == 0 || length > 512) return false;
    char header[513];
    if (httpd_req_get_hdr_value_str(req, "Cookie", header, sizeof(header)) != ESP_OK)
        return false;
    return katmed_web_cookie_token(header, value);
}

static KatmedWebSession *session_from_request(httpd_req_t *req,
                                              char token_out[KATMED_WEB_TOKEN_HEX + 1])
{
    if (!get_cookie(req, token_out)) return NULL;
    return katmed_web_auth_session(&web.auth, token_out, monotonic_ms());
}

static KatmedWebSession *require_session(httpd_req_t *req, bool mutate,
                                         char token_out[KATMED_WEB_TOKEN_HEX + 1])
{
    if (!request_host(req, (char[KATMED_WEB_IDENTIFIER_MAX]){0})) {
        error_reply(req, "403 Forbidden", "host");
        return NULL;
    }
    KatmedWebSession *session = session_from_request(req, token_out);
    if (!session) {
        error_reply(req, "401 Unauthorized", "authentication_required");
        return NULL;
    }
    if (mutate) {
        if (!same_origin(req)) {
            error_reply(req, "403 Forbidden", "origin");
            return NULL;
        }
        size_t len = httpd_req_get_hdr_value_len(req, "X-Katmed-CSRF");
        char csrf[KATMED_WEB_TOKEN_HEX + 1];
        if (len != KATMED_WEB_TOKEN_HEX ||
            httpd_req_get_hdr_value_str(req, "X-Katmed-CSRF", csrf, sizeof(csrf)) != ESP_OK ||
            !katmed_web_auth_equal(csrf, session->csrf, KATMED_WEB_TOKEN_HEX)) {
            error_reply(req, "403 Forbidden", "csrf");
            return NULL;
        }
    }
    return session;
}

static bool module_authorize(httpd_req_t *req, bool mutate, void *context)
{
    char token[KATMED_WEB_TOKEN_HEX + 1];
    (void)context;
    return require_session(req, mutate, token) != NULL;
}

static void wipe_json(cJSON *node)
{
    for (cJSON *item = node; item; item = item->next) {
        if (item->child) wipe_json(item->child);
        if (item->valuestring) wipe(item->valuestring, strlen(item->valuestring));
    }
}

static cJSON *read_json(httpd_req_t *req)
{
    size_t type_length = httpd_req_get_hdr_value_len(req, "Content-Type");
    char type[32];
    if (type_length != strlen("application/json") ||
        httpd_req_get_hdr_value_str(req, "Content-Type", type, sizeof(type)) != ESP_OK ||
        strcmp(type, "application/json") != 0 ||
        req->content_len <= 0 || req->content_len > BODY_MAX) return NULL;
    size_t done = 0;
    while (done < req->content_len) {
        int result = httpd_req_recv(req, web.request_body + done, req->content_len - done);
        if (result <= 0) {
            wipe(web.request_body, sizeof(web.request_body));
            return NULL;
        }
        done += (size_t)result;
    }
    web.request_body[done] = '\0';
    cJSON *obj = cJSON_ParseWithLength(web.request_body, done);
    wipe(web.request_body, done + 1);
    return obj;
}

static bool keys_only(const cJSON *obj, const char *const *keys, size_t count)
{
    if (!cJSON_IsObject(obj)) return false;
    for (const cJSON *item = obj->child; item; item = item->next) {
        bool known = false;
        for (size_t i = 0; i < count; ++i)
            if (strcmp(item->string, keys[i]) == 0) known = true;
        if (!known) return false;
        for (const cJSON *other = item->next; other; other = other->next)
            if (strcmp(item->string, other->string) == 0) return false;
    }
    return true;
}

static const char *json_string(const cJSON *obj, const char *key, size_t max_len)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (!cJSON_IsString(item) || !item->valuestring ||
        strnlen(item->valuestring, max_len + 1) > max_len) return NULL;
    return item->valuestring;
}

#if defined(KATMED_WEB_SECURITY_JS_GZIP) || defined(KATMED_WEB_JS_BLOCKS)
static uint32_t script_le32(const unsigned char *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 |
           (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
#endif

#ifdef KATMED_WEB_SECURITY_JS_GZIP
/* Only the two build-generated gzip members reach this path. Never allocate
 * their full decoded size: one ROM inflater and one 32 KiB history ring suffice.
 * The synchronous HTTPS server still runs handlers serially across its sockets. */
typedef struct {
    tinfl_decompressor inflater;
    unsigned char dictionary[TINFL_LZ_DICT_SIZE];
} ScriptInflate;
_Static_assert(sizeof(ScriptInflate) <= 44u * 1024u, "script workspace exceeds bound");

/* Validate before committing a 200 response, then replay the immutable flash
 * member into chunks with the same workspace. A send failure returns directly
 * to httpd, which closes the session; never append a successful terminator. */
static esp_err_t script_inflate(ScriptInflate *work, const unsigned char *start,
                                size_t length, size_t raw_limit, httpd_req_t *req)
{
    if (length < 18 || start[0] != 0x1f || start[1] != 0x8b ||
        start[2] != 8 || start[3] != 0) return ESP_FAIL;
    size_t input = 10, output = 0, offset = 0;
    uint32_t crc = 0;
    uint32_t expected = script_le32(start + length - 4);
    /* The route supplies its own hard limit; the member cannot enlarge it. */
    if (expected > raw_limit) return ESP_FAIL;
    tinfl_init(&work->inflater);
    for (;;) {
        size_t consumed = length - 8 - input;
        size_t produced = TINFL_LZ_DICT_SIZE - offset;
        tinfl_status status = tinfl_decompress(&work->inflater, start + input,
            &consumed, work->dictionary, work->dictionary + offset, &produced, 0);
        input += consumed;
        if (status < TINFL_STATUS_DONE || produced > expected - output)
            return ESP_FAIL;
        crc = esp_rom_crc32_le(crc, work->dictionary + offset, produced);
        output += produced;
        if (req && produced) {
            esp_err_t sent = httpd_resp_send_chunk(req,
                (const char *)work->dictionary + offset, produced);
            if (sent != ESP_OK) return sent;
        }
        offset = (offset + produced) % TINFL_LZ_DICT_SIZE;
        if (status == TINFL_STATUS_DONE)
            return input == length - 8 && output == expected &&
                   crc == script_le32(start + length - 8) ? ESP_OK : ESP_FAIL;
        if (status != TINFL_STATUS_HAS_MORE_OUTPUT || (!consumed && !produced))
            return ESP_FAIL;
    }
}

/* Return an HTTP quality in thousandths, or -1 for malformed syntax. */
static int gzip_quality(const char *begin, const char *end)
{
    while (begin < end && (*begin == ' ' || *begin == '\t')) ++begin;
    while (end > begin && (end[-1] == ' ' || end[-1] == '\t')) --end;
    if (begin == end || (*begin != '0' && *begin != '1')) return -1;
    bool one = *begin++ == '1';
    if (begin == end) return one ? 1000 : 0;
    if (*begin++ != '.' || end - begin > 3) return -1;
    int quality = 0, scale = 100;
    for (; begin < end; ++begin, scale /= 10) {
        if (*begin < '0' || *begin > '9' || (one && *begin != '0')) return -1;
        quality += (*begin - '0') * scale;
    }
    return one ? 1000 : quality;
}

/* 2=gzip, 1=identity, 0=no acceptable representation, -1=bad/oversize header.
 * An absent or empty field preserves the historical raw-script contract. */
static int script_coding(httpd_req_t *req)
{
    size_t length = httpd_req_get_hdr_value_len(req, "Accept-Encoding");
    if (length == 0) return 1;
    if (length > 256) return -1;
    char value[257];
    if (httpd_req_get_hdr_value_str(req, "Accept-Encoding", value, sizeof(value)) != ESP_OK)
        return -1;
    int gzip = -1, identity = -1, wildcard = -1;
    const char *part = value;
    while (*part) {
        const char *end = strchr(part, ',');
        if (!end) end = part + strlen(part);
        const char *semi = memchr(part, ';', (size_t)(end - part));
        const char *token_end = semi ? semi : end;
        while (part < token_end && (*part == ' ' || *part == '\t')) ++part;
        while (token_end > part && (token_end[-1] == ' ' || token_end[-1] == '\t'))
            --token_end;
        /* Empty HTTP list elements are ignored. The 256-byte field limit
         * bounds even an all-empty list to at most 257 elements. A parameter
         * without a coding token is still malformed. */
        if (part == token_end && !semi) {
            part = *end ? end + 1 : end;
            continue;
        }
        if (part == token_end) return -1;
        int quality = 1000;
        if (semi) {
            const char *q = semi + 1;
            while (q < end && (*q == ' ' || *q == '\t')) ++q;
            if (end - q < 2 || (*q != 'q' && *q != 'Q') || q[1] != '=') return -1;
            quality = gzip_quality(q + 2, end);
            if (quality < 0) return -1;
        }
        int *selected = NULL;
        if (token_end - part == 4 && strncasecmp(part, "gzip", 4) == 0)
            selected = &gzip;
        else if (token_end - part == 8 && strncasecmp(part, "identity", 8) == 0)
            selected = &identity;
        else if (token_end - part == 1 && *part == '*') selected = &wildcard;
        /* Duplicate entries conservatively retain the lowest quality. */
        if (selected && (*selected < 0 || quality < *selected)) *selected = quality;
        if (*end == '\0') break;
        part = end + 1;
    }
    if (gzip < 0) gzip = wildcard < 0 ? 0 : wildcard;
    if (identity < 0) identity = wildcard == 0 ? 0 : 1000;
    if (gzip > 0 && gzip >= identity) return 2;
    return identity > 0 ? 1 : 0;
}
#endif

#ifdef KATMED_WEB_JS_BLOCKS
#define SCRIPT_BLOCK_BYTES 1024u /* Must match tools/build_web_gzip.py. */
typedef struct {
    tinfl_decompressor inflater;
    unsigned char output[SCRIPT_BLOCK_BYTES];
} ScriptInflate;
_Static_assert(sizeof(ScriptInflate) <= POST_LARGEST_INTERNAL, "C3 script workspace exceeds bound");

/* The build stores independent zlib blocks. Each stream fits in the output
 * buffer, and miniz checks its Adler-32 before the block can be sent. */
static esp_err_t script_inflate(ScriptInflate *work, const unsigned char *start,
                                size_t length, size_t raw_limit, httpd_req_t *req)
{
    if (length < 4) return ESP_FAIL;
    size_t remaining = script_le32(start);
    if (remaining > raw_limit) return ESP_FAIL;
    size_t offset = 4;
    while (remaining) {
        if (length - offset < 2) return ESP_FAIL;
        size_t block_size = (size_t)start[offset] | (size_t)start[offset + 1] << 8;
        offset += 2;
        if (!block_size || block_size > length - offset) return ESP_FAIL;

        size_t produced = remaining < SCRIPT_BLOCK_BYTES ? remaining : SCRIPT_BLOCK_BYTES;
        const size_t expected = produced;
        size_t consumed = block_size;
        tinfl_init(&work->inflater);
        tinfl_status status = tinfl_decompress(&work->inflater, start + offset, &consumed,
            work->output, work->output, &produced,
            TINFL_FLAG_PARSE_ZLIB_HEADER | TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
        if (status != TINFL_STATUS_DONE || produced != expected || consumed != block_size)
            return ESP_FAIL;
        if (req) {
            esp_err_t result = httpd_resp_send_chunk(req, (const char *)work->output, produced);
            if (result != ESP_OK) return result;
        }
        remaining -= produced;
        offset += consumed;
    }
    return offset == length ? ESP_OK : ESP_FAIL;
}
#endif

static esp_err_t asset_reply(httpd_req_t *req, const unsigned char *start,
                              const unsigned char *end, const char *type,
                              bool script_encoded, size_t raw_limit)
{
    char host[KATMED_WEB_IDENTIFIER_MAX];
    if (!request_host(req, host)) return error_reply(req, "403 Forbidden", "host");
    bool send_gzip = false;
#if defined(KATMED_WEB_SECURITY_JS_GZIP) || defined(KATMED_WEB_JS_BLOCKS)
    if (script_encoded) {
#ifdef KATMED_WEB_SECURITY_JS_GZIP
        httpd_resp_set_hdr(req, "Vary", "Accept-Encoding");
        int coding = script_coding(req);
        if (coding < 0) return error_reply(req, "400 Bad Request", "accept_encoding");
        if (coding == 0)
            return error_reply(req, "406 Not Acceptable", "encoding_unavailable");
        if (coding == 2 && ((size_t)(end - start) < 18 ||
            start[0] != 0x1f || start[1] != 0x8b || start[2] != 8 || start[3] != 0 ||
            script_le32(end - 4) > raw_limit))
            return error_reply(req, "500 Internal Server Error", "script_data");
        send_gzip = coding == 2;
#endif
        if (!send_gzip) {
            ScriptInflate *work = malloc(sizeof(*work));
            if (!work) return error_reply(req, "503 Service Unavailable", "script_memory");
            esp_err_t result = script_inflate(work, start, (size_t)(end - start), raw_limit, NULL);
            if (result != ESP_OK) {
                free(work);
                return error_reply(req, "500 Internal Server Error", "script_data");
            }
            httpd_resp_set_type(req, type);
            httpd_resp_set_hdr(req, "Cache-Control", "no-store");
            httpd_resp_set_hdr(req, "X-Content-Type-Options", "nosniff");
            httpd_resp_set_hdr(req, "Referrer-Policy", "no-referrer");
            httpd_resp_set_hdr(req, "Content-Security-Policy",
                "default-src 'none'; script-src 'self'; style-src 'self'; connect-src 'self'; "
                "img-src 'self'; base-uri 'none'; form-action 'self'; frame-ancestors 'none'");
            result = script_inflate(work, start, (size_t)(end - start), raw_limit, req);
            free(work);
            if (result != ESP_OK) return result;
            return httpd_resp_send_chunk(req, NULL, 0);
        }
    }
#else
    (void)script_encoded;
    (void)raw_limit;
#endif
    httpd_resp_set_type(req, type);
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "X-Content-Type-Options", "nosniff");
    httpd_resp_set_hdr(req, "Referrer-Policy", "no-referrer");
    if (send_gzip) {
        httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
    }
    httpd_resp_set_hdr(req, "Content-Security-Policy",
        "default-src 'none'; script-src 'self'; style-src 'self'; connect-src 'self'; "
        "img-src 'self'; base-uri 'none'; form-action 'self'; frame-ancestors 'none'");
    return httpd_resp_send(req, (const char *)start, (ssize_t)(end - start));
}

static esp_err_t page_get(httpd_req_t *req)
{
    return asset_reply(req, _binary_index_html_start, _binary_index_html_end,
                       "text/html; charset=utf-8", false, 0);
}
static esp_err_t style_get(httpd_req_t *req)
{
    return asset_reply(req, _binary_style_css_start, _binary_style_css_end,
                       "text/css; charset=utf-8", false, 0);
}
static esp_err_t script_get(httpd_req_t *req)
{
    return asset_reply(req, _binary_app_js_start, _binary_app_js_end,
                       "application/javascript; charset=utf-8",
#if defined(KATMED_WEB_SECURITY_JS_GZIP) || defined(KATMED_WEB_JS_BLOCKS)
                       true, 128u * 1024u);
#else
                       false, 128u * 1024u);
#endif
}
static esp_err_t language_script_get(httpd_req_t *req)
{
    return asset_reply(req, _binary_i18n_js_start, _binary_i18n_js_end,
                       "application/javascript; charset=utf-8",
#if defined(KATMED_WEB_SECURITY_JS_GZIP) || defined(KATMED_WEB_JS_BLOCKS)
                       true, 143u * 1024u);
#else
                       false, 143u * 1024u);
#endif
}

static const char *const language_codes[KATMED_LANGUAGE_COUNT] = {
    "en", "de", "fr", "nl", "uk", "ar", "zh-Hans", "es", "ja", "bar", "eo", "tlh-Latn"
};

static esp_err_t bridge_error(httpd_req_t *req, KatmedConfigStatus status);

static esp_err_t language_reply(httpd_req_t *req, uint8_t language)
{
    if (language >= KATMED_LANGUAGE_COUNT) language = KATMED_LANG_EN;
    cJSON *obj = cJSON_CreateObject();
    if (!obj) return error_reply(req, "503 Service Unavailable", "unavailable");
    cJSON_AddStringToObject(obj, "language", language_codes[language]);
    return json_reply(req, "200 OK", obj);
}

static esp_err_t language_get(httpd_req_t *req)
{
    uint8_t language = KATMED_LANG_EN;
    if (web.services.language_get) {
        const KatmedConfigStatus status=web.services.language_get(web.services.context,&language);
        if (status!=KATMED_CONFIG_OK) return bridge_error(req,status);
    }
    return language_reply(req,language);
}

static esp_err_t language_put(httpd_req_t *req)
{
    char token[KATMED_WEB_TOKEN_HEX + 1];
    if (!require_session(req, true, token)) return ESP_OK;
    cJSON *obj = read_json(req);
    const char *const keys[] = {"language"};
    const char *code = json_string(obj, "language", 16);
    int selected = -1;
    if (keys_only(obj, keys, 1) && code)
        for (unsigned i = 0; i < KATMED_LANGUAGE_COUNT; ++i)
            if (strcmp(code, language_codes[i]) == 0) selected = (int)i;
    if (obj) { wipe_json(obj); cJSON_Delete(obj); }
    if (selected < 0) return error_reply(req, "422 Unprocessable Entity", "invalid");
    if (!web.services.language_set)
        return error_reply(req, "503 Service Unavailable", "unavailable");
    uint8_t committed=KATMED_LANG_EN;
    const KatmedConfigStatus status=web.services.language_set(web.services.context,
                                                               (uint8_t)selected,&committed);
    if (status!=KATMED_CONFIG_OK) return bridge_error(req,status);
    return language_reply(req,committed);
}

static cJSON *bootstrap_object(httpd_req_t *req, KatmedWebSession *session)
{
    cJSON *obj = cJSON_CreateObject();
    if (!obj) return NULL;
    bool setup = katmed_web_auth_setup_required(&web.auth);
    cJSON_AddBoolToObject(obj, "setup_required", setup);
    cJSON_AddBoolToObject(obj, "authenticated", session != NULL && !setup);
    KatmedWebDeviceInfo device = {0};
    snprintf(device.device_name, sizeof(device.device_name), "KatmedESP");
    if (web.services.device_info &&
        !web.services.device_info(web.services.context, &device)) {
        cJSON_Delete(obj);
        return NULL;
    }
    if (!device.device_name[0] ||
        strnlen(device.device_name, sizeof(device.device_name)) == sizeof(device.device_name)) {
        cJSON_Delete(obj);
        return NULL;
    }
    cJSON_AddStringToObject(obj, "device_name", device.device_name);
    if (session && !setup) {
        cJSON_AddStringToObject(obj, "auth_method",
                                session->certificate ? "certificate" : "password");
        cJSON_AddStringToObject(obj, "csrf_token", session->csrf);
    } else {
        cJSON_AddNullToObject(obj, "auth_method");
        cJSON_AddNullToObject(obj, "csrf_token");
    }
    if (setup) {
        char nonce[KATMED_WEB_TOKEN_HEX + 1];
        if (!katmed_web_auth_setup_nonce(&web.auth, monotonic_ms(), nonce)) {
            cJSON_Delete(obj);
            return NULL;
        }
        cJSON_AddStringToObject(obj, "setup_nonce", nonce);
        wipe(nonce, sizeof(nonce));
    } else {
        cJSON_AddNullToObject(obj, "setup_nonce");
    }
    cJSON *cert = cJSON_AddObjectToObject(obj, "client_certificate");
    if (!cert) {
        cJSON_Delete(obj);
        return NULL;
    }
    cJSON_AddBoolToObject(cert, "enrolled", session && web.auth.record.cert_len > 0);
    (void)req;
    return obj;
}

static const char *device_name_state(const KatmedWebDeviceInfo *device)
{
    if (device->uncertain) return "uncertain";
    return device->assigned ? "assigned" : "initial";
}

static cJSON *device_info_object(void)
{
    KatmedWebDeviceInfo device = {0};
    snprintf(device.device_name, sizeof(device.device_name), "KatmedESP");
    if (web.services.device_info &&
        !web.services.device_info(web.services.context, &device)) return NULL;
    if (!device.device_name[0] ||
        strnlen(device.device_name, sizeof(device.device_name)) == sizeof(device.device_name))
        return NULL;
    cJSON *obj = cJSON_CreateObject();
    if (!obj) return NULL;
    cJSON_AddStringToObject(obj, "device_name", device.device_name);
    cJSON_AddStringToObject(obj, "hostname", device.device_name);
    cJSON_AddStringToObject(obj, "name_state", device_name_state(&device));
    return obj;
}

static void set_session_cookie(httpd_req_t *req, const char *token)
{
    char cookie[160];
    snprintf(cookie, sizeof(cookie),
             "katmed_session=%s; Path=/; Secure; HttpOnly; SameSite=Strict; Max-Age=3600",
             token);
    httpd_resp_set_hdr(req, "Set-Cookie", cookie);
}

static esp_err_t auth_result_reply(httpd_req_t *req, KatmedWebAuthResult result)
{
    switch (result) {
    case KATMED_WEB_AUTH_CONFLICT:
        return error_reply(req, "409 Conflict", "already_setup");
    case KATMED_WEB_AUTH_STORAGE_ERROR:
        return error_reply(req, "503 Service Unavailable", "storage");
    case KATMED_WEB_AUTH_INVALID:
        return error_reply(req, "422 Unprocessable Entity", "invalid");
    case KATMED_WEB_AUTH_DENIED:
        return error_reply(req, "401 Unauthorized", "denied");
    default:
        return error_reply(req, "503 Service Unavailable", "internal");
    }
}

static esp_err_t bootstrap_get(httpd_req_t *req)
{
    char host[KATMED_WEB_IDENTIFIER_MAX];
    if (!request_host(req, host)) return error_reply(req, "403 Forbidden", "host");
    char token[KATMED_WEB_TOKEN_HEX + 1];
    KatmedWebSession *session = session_from_request(req, token);
    if (web.auth_mutex) xSemaphoreTake(web.auth_mutex, portMAX_DELAY);
    cJSON *obj = bootstrap_object(req, session);
    if (web.auth_mutex) xSemaphoreGive(web.auth_mutex);
    return json_reply(req, "200 OK", obj);
}

static esp_err_t info_get(httpd_req_t *req)
{
    char token[KATMED_WEB_TOKEN_HEX + 1];
    if (!require_session(req, false, token)) return ESP_OK;
    return json_reply(req, "200 OK", device_info_object());
}

static esp_err_t setup_post(httpd_req_t *req)
{
    if (!same_origin(req)) return error_reply(req, "403 Forbidden", "origin");
    if (!katmed_web_auth_setup_required(&web.auth))
        return error_reply(req, "409 Conflict", "already_setup");
    cJSON *obj = read_json(req);
    const char *const keys[] = {"password", "setup_nonce", "setup_code"};
    if (!keys_only(obj, keys, 3)) {
        if (obj) cJSON_Delete(obj);
        return error_reply(req, "422 Unprocessable Entity", "invalid");
    }
    const char *password = json_string(obj, "password", 128);
    const char *nonce = json_string(obj, "setup_nonce", KATMED_WEB_TOKEN_HEX);
    const char *code = json_string(obj, "setup_code", 6);
    KatmedWebSession *session = NULL;
    if (web.auth_mutex) xSemaphoreTake(web.auth_mutex, portMAX_DELAY);
    KatmedWebAuthResult result = password && nonce && code ?
        katmed_web_auth_setup(&web.auth, password, nonce, code, monotonic_ms(), &session) :
        KATMED_WEB_AUTH_INVALID;
    if (web.auth_mutex) xSemaphoreGive(web.auth_mutex);
    wipe_json(obj);
    cJSON_Delete(obj);
    if (result != KATMED_WEB_AUTH_OK) return auth_result_reply(req, result);
    set_session_cookie(req, session->token);
    return json_reply(req, "200 OK", bootstrap_object(req, session));
}

static esp_err_t login_post(httpd_req_t *req)
{
    if (!same_origin(req)) return error_reply(req, "403 Forbidden", "origin");
    if (katmed_web_auth_setup_required(&web.auth))
        return error_reply(req, "403 Forbidden", "setup_required");
    cJSON *obj = read_json(req);
    const char *method = json_string(obj, "method", 16);
    KatmedWebSession *session = NULL;
    KatmedWebAuthResult result = KATMED_WEB_AUTH_INVALID;
    if (method && strcmp(method, "password") == 0) {
        const char *const keys[] = {"method", "password"};
        const char *password = json_string(obj, "password", 128);
        if (keys_only(obj, keys, 2) && password)
            result = katmed_web_auth_login_password(&web.auth, password,
                                                     monotonic_ms(), &session);
    } else if (method && strcmp(method, "certificate") == 0) {
        const char *const keys[] = {"method"};
        uint8_t fingerprint[32];
        bool verified = certificate_on_request(req, fingerprint);
        if (keys_only(obj, keys, 1))
            result = katmed_web_auth_login_certificate(&web.auth, fingerprint,
                                                        verified, monotonic_ms(), &session);
        wipe(fingerprint, sizeof(fingerprint));
    }
    if (obj) {
        wipe_json(obj);
        cJSON_Delete(obj);
    }
    if (result != KATMED_WEB_AUTH_OK) return auth_result_reply(req, result);
    char old[KATMED_WEB_TOKEN_HEX + 1];
    if (get_cookie(req, old)) katmed_web_auth_logout(&web.auth, old);
    set_session_cookie(req, session->token);
    return json_reply(req, "200 OK", bootstrap_object(req, session));
}

static esp_err_t logout_post(httpd_req_t *req)
{
    char token[KATMED_WEB_TOKEN_HEX + 1];
    if (!require_session(req, true, token)) return ESP_OK;
    cJSON *obj = read_json(req);
    const char *const keys[] = {NULL};
    if (!keys_only(obj, keys, 0)) {
        if (obj) cJSON_Delete(obj);
        return error_reply(req, "422 Unprocessable Entity", "invalid");
    }
    cJSON_Delete(obj);
    katmed_web_auth_logout(&web.auth, token);
    httpd_resp_set_hdr(req, "Set-Cookie",
                       "katmed_session=; Path=/; Secure; HttpOnly; SameSite=Strict; Max-Age=0");
    return reply(req, "200 OK", "{\"authenticated\":false}");
}

static bool parse_client_certificate(const char *pem, uint8_t out[KATMED_WEB_CERT_MAX],
                                     size_t *out_len, uint8_t fingerprint[32])
{
    if (!pem || strstr(pem, "PRIVATE KEY") ||
        !strstr(pem, "-----BEGIN CERTIFICATE-----")) return false;
    mbedtls_x509_crt cert;
    mbedtls_x509_crt_init(&cert);
    bool ok = false;
    uint32_t flags = 0;
    int result = mbedtls_x509_crt_parse(&cert, (const uint8_t *)pem, strlen(pem) + 1);
    if (result != 0 || cert.next || cert.raw.len == 0 ||
        cert.raw.len > KATMED_WEB_CERT_MAX ||
        !mbedtls_pk_can_do_psa(&cert.pk, PSA_ALG_ECDSA(PSA_ALG_SHA_256),
                               PSA_KEY_USAGE_VERIFY_HASH) ||
        mbedtls_pk_get_bitlen(&cert.pk) != 256 ||
        !cert.ext_key_usage.buf.p ||
        mbedtls_x509_crt_check_key_usage(&cert, MBEDTLS_X509_KU_DIGITAL_SIGNATURE) != 0 ||
        mbedtls_x509_crt_check_extended_key_usage(&cert, MBEDTLS_OID_CLIENT_AUTH,
                                                  MBEDTLS_OID_SIZE(MBEDTLS_OID_CLIENT_AUTH)) != 0 ||
        mbedtls_x509_crt_verify(&cert, &cert, NULL, NULL, &flags, NULL, NULL) != 0 ||
        flags != 0 ||
        sha256_bytes(cert.raw.p, cert.raw.len, fingerprint) != 0)
        goto done;
    memcpy(out, cert.raw.p, cert.raw.len);
    *out_len = cert.raw.len;
    ok = true;
done:
    mbedtls_x509_crt_free(&cert);
    return ok;
}

static esp_err_t client_cert_get(httpd_req_t *req)
{
    char token[KATMED_WEB_TOKEN_HEX + 1];
    if (!require_session(req, false, token)) return ESP_OK;
    return reply(req, "200 OK", web.auth.record.cert_len ?
                 "{\"enrolled\":true}" : "{\"enrolled\":false}");
}

/* This is a separately authenticated trust decision. It never treats an
 * uploaded server chain as its own authority. Existing HTTPS identity is not
 * changed by installing an anchor. */
static esp_err_t server_anchor_post(httpd_req_t *req)
{
    char token[KATMED_WEB_TOKEN_HEX + 1];
    if (!require_session(req, true, token)) return ESP_OK;
    cJSON *obj = read_json(req);
    const char *const keys[] = {"anchor_pem", "password"};
    const char *pem = json_string(obj, "anchor_pem", 2000);
    const char *password = json_string(obj, "password", 128);
    if (!keys_only(obj, keys, 2) || !pem || !password || strstr(pem, "PRIVATE KEY")) {
        if (obj) { wipe_json(obj); cJSON_Delete(obj); }
        return error_reply(req, "422 Unprocessable Entity", "invalid");
    }
    if (!katmed_web_auth_recheck_password(&web.auth, password, monotonic_ms())) {
        wipe_json(obj); cJSON_Delete(obj);
        return error_reply(req, "401 Unauthorized", "denied");
    }
    mbedtls_x509_crt cert;
    mbedtls_x509_crt_init(&cert);
    size_t len = strlen(pem) + 1;
    bool valid = mbedtls_x509_crt_parse(&cert, (const unsigned char *)pem, len) == 0 &&
                 !cert.next && cert.MBEDTLS_PRIVATE(ca_istrue);
    mbedtls_x509_crt_free(&cert);
    if (!valid) {
        wipe_json(obj); cJSON_Delete(obj);
        return error_reply(req, "422 Unprocessable Entity", "invalid_anchor");
    }
    char *check = malloc(len);
    bool ok = false;
    xSemaphoreTake(web.auth_mutex, portMAX_DELAY);
    if (!web.server_pending && check && katmed_source_writer_enter()) {
        ok = nvs_set_blob(web.nvs, "server_anchor", pem, len) == ESP_OK &&
             nvs_commit(web.nvs) == ESP_OK;
        size_t read_len = len;
        if (ok) ok = nvs_get_blob(web.nvs, "server_anchor", check, &read_len) == ESP_OK &&
                     read_len == len && memcmp(check, pem, len) == 0;
        katmed_source_writer_leave();
    }
    xSemaphoreGive(web.auth_mutex);
    if (check) { wipe(check, len); free(check); }
    wipe_json(obj); cJSON_Delete(obj);
    if (!ok) return error_reply(req, "503 Service Unavailable", "commit_unknown");
    return reply(req, "200 OK", "{\"anchor_configured\":true}");
}

static int hex_digit(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static esp_err_t server_identity_get(httpd_req_t *req)
{
    char token[KATMED_WEB_TOKEN_HEX + 1];
    if (!require_session(req, false, token)) return ESP_OK;
    xSemaphoreTake(web.auth_mutex, portMAX_DELAY);
    const char *result = web.server_quarantined ? "uncertain" : web.server_pending ? "pending" :
        web.server_result ? web.server_result : web.server_identity ? "active" : "legacy";
    char response[48];
    snprintf(response, sizeof(response), "{\"state\":\"%s\"}", result);
    xSemaphoreGive(web.auth_mutex);
    return reply(req, "200 OK", response);
}

static esp_err_t server_identity_post(httpd_req_t *req)
{
    char token[KATMED_WEB_TOKEN_HEX + 1];
    if (!require_session(req, true, token)) return ESP_OK;
    cJSON *obj = read_json(req);
    const char *const keys[] = {"chain_pem", "key_hex", "password"};
    const char *chain = json_string(obj, "chain_pem", KATMED_SERVER_CHAIN_MAX - 1);
    const char *key = json_string(obj, "key_hex", 64);
    const char *password = json_string(obj, "password", 128);
    if (!keys_only(obj, keys, 3) || !chain || !key || strlen(key) != 64 || !password ||
        strstr(chain, "PRIVATE KEY")) {
        if (obj) { wipe_json(obj); cJSON_Delete(obj); }
        return error_reply(req, "422 Unprocessable Entity", "invalid");
    }
    if (!katmed_web_auth_recheck_password(&web.auth, password, monotonic_ms())) {
        wipe_json(obj); cJSON_Delete(obj);
        return error_reply(req, "401 Unauthorized", "denied");
    }
    KatmedServerRecord *candidate = calloc(1, sizeof(*candidate));
    char *anchor = malloc(2048);
    bool input_ok = candidate && anchor;
    if (input_ok) for (size_t i = 0; i < sizeof(candidate->key); ++i) {
        int hi = hex_digit(key[i * 2]), lo = hex_digit(key[i * 2 + 1]);
        if (hi < 0 || lo < 0) { input_ok = false; break; }
        candidate->key[i] = (uint8_t)((hi << 4) | lo);
    }
    if (input_ok) {
        candidate->magic = KATMED_SERVER_RECORD_MAGIC;
        candidate->chain_len = (uint16_t)(strlen(chain) + 1);
        memcpy(candidate->chain, chain, candidate->chain_len);
        input_ok = katmed_web_acme_identifier(candidate->dns, sizeof(candidate->dns)) &&
                   candidate->dns[0] != 0;
    }
    wipe_json(obj); cJSON_Delete(obj);
    KatmedConfigRequest request = {.operation = KATMED_CONFIG_SECURITY_TIME};
    KatmedConfigResponse response = {0};
    bool time_ok = input_ok && katmed_config_exchange(&request, &response, BRIDGE_TIMEOUT_MS) == KATMED_CONFIG_OK &&
                   response.status == KATMED_CONFIG_OK;
    /* Keep the trust decision stable through validation and slot staging.
     * server_anchor_post uses this same mutex, and refuses updates once a
     * candidate is pending. */
    xSemaphoreTake(web.auth_mutex, portMAX_DELAY);
    size_t anchor_len = 2048;
    bool anchor_ok = time_ok && nvs_get_blob(web.nvs, "server_anchor", anchor, &anchor_len) == ESP_OK &&
                     anchor_len > 1 && anchor_len <= 2048;
#ifdef KATMED_WEB_ANCHOR_RACE_TEST
    extern void katmed_web_test_anchor_validation_pause(void);
    if (anchor_ok) katmed_web_test_anchor_validation_pause();
#endif
    bool valid = anchor_ok && katmed_web_server_identity_validate(candidate->key, sizeof(candidate->key),
        candidate->chain, candidate->chain_len, anchor, anchor_len, candidate->dns,
        response.security_utc_ms / 1000);
    if (anchor) { wipe(anchor, 2048); free(anchor); }
    if (!valid) {
        xSemaphoreGive(web.auth_mutex);
        if (candidate) { wipe(candidate, sizeof(*candidate)); free(candidate); }
        if (input_ok && !time_ok) return error_reply(req, "503 Service Unavailable", "time_unavailable");
        if (time_ok && !anchor_ok) return error_reply(req, "422 Unprocessable Entity", "anchor_unavailable");
        return error_reply(req, "422 Unprocessable Entity", "invalid_identity");
    }
    unsigned slot = 0;
    bool staged = !web.server_pending && !web.restart_pending &&
                  web.identifier_ready && strcmp(web.acme_identifier, candidate->dns) == 0 &&
                  katmed_server_journal_stage(web.nvs, candidate, &slot);
    if (staged) {
#ifdef ESP_PLATFORM
        invalidate_bootstrap_snapshot();
#endif
        web.server_pending = candidate;
        web.server_pending_slot = slot;
        web.server_result = NULL;
        web.restart_due_ms = monotonic_ms() + 500;
        web.restart_pending = true;
    }
    xSemaphoreGive(web.auth_mutex);
    if (!staged) {
        wipe(candidate, sizeof(*candidate)); free(candidate);
        return error_reply(req, "503 Service Unavailable", "stage_failed");
    }
    return reply(req, "202 Accepted", "{\"state\":\"pending\"}");
}

static esp_err_t client_cert_post(httpd_req_t *req)
{
    char token[KATMED_WEB_TOKEN_HEX + 1];
    if (!require_session(req, true, token)) return ESP_OK;
    xSemaphoreTake(web.auth_mutex, portMAX_DELAY);
    bool identity_pending = web.server_pending != NULL;
    xSemaphoreGive(web.auth_mutex);
    if (identity_pending) return error_reply(req, "409 Conflict", "identity_pending");
    cJSON *obj = read_json(req);
    const char *const keys[] = {"certificate_pem", "password"};
    const char *pem = json_string(obj, "certificate_pem", 2000);
    const char *password = json_string(obj, "password", 128);
    if (!keys_only(obj, keys, 2) || !pem || !password) {
        if (obj) { wipe_json(obj); cJSON_Delete(obj); }
        return error_reply(req, "422 Unprocessable Entity", "invalid");
    }
    if (!katmed_web_auth_recheck_password(&web.auth, password, monotonic_ms())) {
        wipe_json(obj);
        cJSON_Delete(obj);
        return error_reply(req, "401 Unauthorized", "denied");
    }
    uint8_t der[KATMED_WEB_CERT_MAX];
    uint8_t fingerprint[32];
    size_t len = 0;
    bool valid = parse_client_certificate(pem, der, &len, fingerprint);
    wipe_json(obj);
    cJSON_Delete(obj);
    if (!valid) return error_reply(req, "422 Unprocessable Entity", "invalid_certificate");
    KatmedWebAuthResult result = katmed_web_auth_set_client(&web.auth, der, len, fingerprint);
    wipe(der, sizeof(der));
    wipe(fingerprint, sizeof(fingerprint));
    if (result != KATMED_WEB_AUTH_OK) return auth_result_reply(req, result);
    xSemaphoreTake(web.auth_mutex, portMAX_DELAY);
#ifdef ESP_PLATFORM
    invalidate_bootstrap_snapshot();
#endif
    web.restart_due_ms = monotonic_ms() + 500;
    web.restart_pending = true;
    xSemaphoreGive(web.auth_mutex);
    return reply(req, "200 OK", "{\"enrolled\":true}");
}

static esp_err_t client_cert_delete(httpd_req_t *req)
{
    char token[KATMED_WEB_TOKEN_HEX + 1];
    if (!require_session(req, true, token)) return ESP_OK;
    xSemaphoreTake(web.auth_mutex, portMAX_DELAY);
    bool identity_pending = web.server_pending != NULL;
    xSemaphoreGive(web.auth_mutex);
    if (identity_pending) return error_reply(req, "409 Conflict", "identity_pending");
    cJSON *obj = read_json(req);
    const char *const keys[] = {"password"};
    const char *password = json_string(obj, "password", 128);
    if (!keys_only(obj, keys, 1) || !password) {
        if (obj) { wipe_json(obj); cJSON_Delete(obj); }
        return error_reply(req, "422 Unprocessable Entity", "invalid");
    }
    bool verified = katmed_web_auth_recheck_password(&web.auth, password, monotonic_ms());
    wipe_json(obj);
    cJSON_Delete(obj);
    if (!verified) return error_reply(req, "401 Unauthorized", "denied");
    KatmedWebAuthResult result = katmed_web_auth_remove_client(&web.auth);
    if (result != KATMED_WEB_AUTH_OK) return auth_result_reply(req, result);
    xSemaphoreTake(web.auth_mutex, portMAX_DELAY);
#ifdef ESP_PLATFORM
    invalidate_bootstrap_snapshot();
#endif
    web.restart_due_ms = monotonic_ms() + 500;
    web.restart_pending = true;
    xSemaphoreGive(web.auth_mutex);
    return reply(req, "200 OK", "{\"enrolled\":false}");
}

static const char *clock_style_name(ClockStyle value)
{
    switch (value) {
    case DIGITAL_LARGE: return "digital_large";
    case DIGITAL_DATE: return "digital_date";
    case ANALOG: return "analog";
    default: return NULL;
    }
}

static const char *rotation_name(RotationMode value)
{
    switch (value) {
    case ROTATION_OFF: return "off";
    case ROTATION_NAME_ORDER: return "name_order";
    case ROTATION_RANDOM: return "random";
    default: return NULL;
    }
}

static const char *due_state_name(KatmedDueState value)
{
    switch (value) {
    case KATMED_DUE_NONE: return "none";
    case KATMED_DUE_ACTIVE: return "active";
    case KATMED_DUE_PAUSED_BOOT: return "paused_boot";
    default: return NULL;
    }
}

static const char *restore_status_name(KatmedRestoreStatus value)
{
    switch (value) {
    case KATMED_RESTORE_NONE: return "none";
    case KATMED_RESTORE_EXPIRED: return "expired";
    case KATMED_RESTORE_CONFLICT: return "conflict";
    default: return NULL;
    }
}

static int orientation_degrees(Orientation value)
{
    switch (value) {
    case ORIENTATION_0: return 0;
    case ORIENTATION_90: return 90;
    case ORIENTATION_180: return 180;
    case ORIENTATION_270: return 270;
    default: return -1;
    }
}

static cJSON *config_object(const KatmedConfigSnapshot *snapshot)
{
    if (!snapshot || !clock_style_name(snapshot->clock_style) ||
        !rotation_name(snapshot->rotation) || !due_state_name(snapshot->next_due_state) ||
        !restore_status_name(snapshot->restore_status) ||
        orientation_degrees(snapshot->orientation) < 0 ||
        strnlen(snapshot->revision, sizeof(snapshot->revision)) == sizeof(snapshot->revision) ||
        strnlen(snapshot->system_datetime,sizeof(snapshot->system_datetime))==sizeof(snapshot->system_datetime))
        return NULL;
    cJSON *obj = cJSON_CreateObject();
    if (!obj) return NULL;
    cJSON_AddStringToObject(obj, "medication_hours", snapshot->medication_hours);
    cJSON_AddStringToObject(obj, "image_hours", snapshot->image_hours);
    if(snapshot->system_datetime[0])
        cJSON_AddStringToObject(obj,"system_datetime",snapshot->system_datetime);
    else
        cJSON_AddNullToObject(obj,"system_datetime");
    if (snapshot->next_due_state == KATMED_DUE_NONE)
        cJSON_AddNullToObject(obj, "next_due_hhmm");
    else
        cJSON_AddStringToObject(obj, "next_due_hhmm", snapshot->next_due_hhmm);
    if (snapshot->next_due_regular_hhmm[0])
        cJSON_AddStringToObject(obj, "next_due_regular_hhmm", snapshot->next_due_regular_hhmm);
    cJSON_AddStringToObject(obj, "next_due_state", due_state_name(snapshot->next_due_state));
    cJSON_AddStringToObject(obj, "restore_status",
                            restore_status_name(snapshot->restore_status));
    cJSON_AddStringToObject(obj, "clock_style", clock_style_name(snapshot->clock_style));
    cJSON_AddNumberToObject(obj, "orientation", orientation_degrees(snapshot->orientation));
    cJSON_AddBoolToObject(obj,"orientation_auto_supported",snapshot->orientation_auto_supported);
    cJSON_AddBoolToObject(obj,"orientation_automatic",snapshot->orientation_automatic);
    char brightness[4];snprintf(brightness,sizeof(brightness),"%u",snapshot->display.brightness);
    cJSON_AddStringToObject(obj,"brightness",brightness);
    cJSON_AddStringToObject(obj,"night_enabled",snapshot->display.night_enabled?"on":"off");
    char night_time[10];snprintf(night_time,sizeof(night_time),"%02u:%02u",snapshot->display.night_start/60u,snapshot->display.night_start%60u);
    cJSON_AddStringToObject(obj,"night_start",night_time);
    snprintf(night_time,sizeof(night_time),"%02u:%02u",snapshot->display.night_end/60u,snapshot->display.night_end%60u);
    cJSON_AddStringToObject(obj,"night_end",night_time);
    cJSON *copy=cJSON_AddObjectToObject(obj,"night_copy");
    cJSON_AddBoolToObject(copy,"local_saved",snapshot->night_copy.local_saved);
    cJSON_AddBoolToObject(copy,"active",snapshot->night_copy.active);
    cJSON_AddBoolToObject(copy,"finished",snapshot->night_copy.finished);
    cJSON_AddBoolToObject(copy,"membership_known",snapshot->night_copy.membership_known);
    cJSON_AddNumberToObject(copy,"expected",snapshot->night_copy.expected);
    cJSON_AddNumberToObject(copy,"acknowledged",snapshot->night_copy.acknowledged);
    cJSON_AddNumberToObject(copy,"rejected",snapshot->night_copy.rejected);
    cJSON_AddStringToObject(obj, "rotation", rotation_name(snapshot->rotation));
    cJSON_AddStringToObject(obj, "revision", snapshot->revision);
    return obj;
}

static esp_err_t bridge_error(httpd_req_t *req, KatmedConfigStatus status)
{
    switch (status) {
    case KATMED_CONFIG_INVALID:
        return error_reply(req, "422 Unprocessable Entity", "invalid");
    case KATMED_CONFIG_STALE:
        return error_reply(req, "409 Conflict", "stale");
    case KATMED_CONFIG_PENDING:
        return error_reply(req, "409 Conflict", "pending");
    case KATMED_CONFIG_TIME_UNAVAILABLE:
        return error_reply(req, "503 Service Unavailable", "time_unavailable");
    case KATMED_CONFIG_COMMIT_UNKNOWN:
        return error_reply(req, "503 Service Unavailable", "commit_unknown");
    default:
        return error_reply(req, "503 Service Unavailable", "unavailable");
    }
}

static esp_err_t config_get(httpd_req_t *req)
{
    char token[KATMED_WEB_TOKEN_HEX + 1];
    if (!require_session(req, false, token)) return ESP_OK;
    KatmedConfigRequest request = {.operation = KATMED_CONFIG_GET};
    KatmedConfigResponse response = {0};
    KatmedConfigStatus status = katmed_config_exchange(&request, &response,
                                                       BRIDGE_TIMEOUT_MS);
    if (status != KATMED_CONFIG_OK || response.status != KATMED_CONFIG_OK)
        return bridge_error(req, status != KATMED_CONFIG_OK ? status : response.status);
    return json_reply(req, "200 OK", config_object(&response.snapshot));
}

static esp_err_t runtime_setup_get(httpd_req_t *req) {
    char token[KATMED_WEB_TOKEN_HEX+1];if(!require_session(req,false,token))return ESP_OK;
    KatmedConfigRequest request={.operation=KATMED_CONFIG_SETUP_GET};KatmedConfigResponse response={0};
    KatmedConfigStatus status=katmed_config_exchange(&request,&response,BRIDGE_TIMEOUT_MS);
    if(status!=KATMED_CONFIG_OK)return bridge_error(req,status);
    cJSON *obj=cJSON_CreateObject();
    cJSON_AddBoolToObject(obj,"configured",response.setup.configured);
    cJSON_AddNumberToObject(obj,"mode",response.setup.mode);
    cJSON_AddStringToObject(obj,"time_source",response.setup.time_source);
    cJSON_AddBoolToObject(obj,"clock_required",response.setup.clock_required);
    cJSON_AddBoolToObject(obj,"setup_open",response.setup.setup_open);
    cJSON_AddStringToObject(obj,"revision",response.snapshot.revision);
    return json_reply(req,"200 OK",obj);
}

static esp_err_t runtime_setup_exit_post(httpd_req_t *req) {
    char token[KATMED_WEB_TOKEN_HEX+1];if(!require_session(req,true,token))return ESP_OK;
    cJSON *obj=read_json(req);
    const char *const keys[]={"revision"};
    if(!keys_only(obj,keys,1)){if(obj){wipe_json(obj);cJSON_Delete(obj);}return error_reply(req,"422 Unprocessable Entity","invalid");}
    const char *revision=json_string(obj,"revision",KATMED_CONFIG_REVISION_MAX-1);
    const bool valid=revision!=NULL;
    KatmedConfigRequest request={.operation=KATMED_CONFIG_SETUP_EXIT};
    if(revision)snprintf(request.revision,sizeof(request.revision),"%s",revision);
    wipe_json(obj);cJSON_Delete(obj);
    if(!valid)return error_reply(req,"422 Unprocessable Entity","invalid");
    KatmedConfigResponse response={0};
    KatmedConfigStatus status=katmed_config_exchange(&request,&response,BRIDGE_TIMEOUT_MS);
    if(status!=KATMED_CONFIG_OK)return bridge_error(req,status);
    cJSON *reply=cJSON_CreateObject();cJSON_AddBoolToObject(reply,"connection_will_close",true);
    return json_reply(req,"200 OK",reply);
}

static bool setup_hex(const char *text,uint8_t *out,size_t bytes) {
    if(!text || strlen(text)!=2*bytes)return false;
    for(size_t i=0;i<bytes;++i) {
        unsigned value=0;
        for(size_t j=0;j<2;++j) {char c=text[2*i+j];unsigned digit;
            if(c>='0'&&c<='9')digit=c-'0';else if(c>='a'&&c<='f')digit=c-'a'+10;else if(c>='A'&&c<='F')digit=c-'A'+10;else return false;
            value=value*16+digit;}
        out[i]=(uint8_t)value;
    }return true;
}

static esp_err_t runtime_setup_put(httpd_req_t *req) {
    char token[KATMED_WEB_TOKEN_HEX+1];if(!require_session(req,true,token))return ESP_OK;
    cJSON *obj=read_json(req);
    const char *const keys[]={"mode","group_action","group","secret","ssid","password","time_source","local_datetime","revision"};
    if(!keys_only(obj,keys,9)){if(obj){wipe_json(obj);cJSON_Delete(obj);}return error_reply(req,"422 Unprocessable Entity","invalid");}
    KatmedConfigRequest request={.operation=KATMED_CONFIG_SETUP_SAVE};
    const cJSON *mode=cJSON_GetObjectItemCaseSensitive(obj,"mode"),*action=cJSON_GetObjectItemCaseSensitive(obj,"group_action");
    const char *revision=json_string(obj,"revision",KATMED_CONFIG_REVISION_MAX-1);
    bool valid=cJSON_IsNumber(mode) && mode->valuedouble>=0 && mode->valuedouble<=2 && mode->valuedouble==mode->valueint &&
        cJSON_IsNumber(action) && action->valuedouble>=0 && action->valuedouble<=2 && action->valuedouble==action->valueint && revision;
    if(valid){request.setup.mode=mode->valueint;request.setup.group_action=action->valueint;snprintf(request.revision,sizeof(request.revision),"%s",revision);}
    struct {const char *key;char *out;size_t capacity;} strings[]={
        {"ssid",request.setup.ssid,sizeof(request.setup.ssid)}, {"password",request.setup.password,sizeof(request.setup.password)},
        {"time_source",request.setup.time_source,sizeof(request.setup.time_source)}, {"local_datetime",request.setup.local_datetime,sizeof(request.setup.local_datetime)}};
    for(size_t i=0;i<sizeof(strings)/sizeof(strings[0]);++i){
        const char *value=json_string(obj,strings[i].key,strings[i].capacity-1);
        if(!value)valid=false;else memcpy(strings[i].out,value,strlen(value)+1);
    }
    if(valid && request.setup.mode!=2 && request.setup.group_action==2)
        valid=setup_hex(json_string(obj,"group",32),request.setup.group,16) && setup_hex(json_string(obj,"secret",64),request.setup.secret,32);
    wipe_json(obj);cJSON_Delete(obj);
    KatmedConfigResponse response={0};
    KatmedConfigStatus status=valid ? katmed_config_exchange(&request,&response,BRIDGE_TIMEOUT_MS):KATMED_CONFIG_INVALID;
    wipe(&request,sizeof(request));
    if(status!=KATMED_CONFIG_OK)return bridge_error(req,status);
    cJSON *reply=cJSON_CreateObject();cJSON_AddBoolToObject(reply,"saved",true);cJSON_AddBoolToObject(reply,"connection_will_close",true);
    return json_reply(req,"200 OK",reply);
}

static void utc_json(cJSON *object,const char *key,int64_t milliseconds) {
    char text[24];struct tm utc;time_t seconds=milliseconds/1000;
    if(milliseconds>0 && gmtime_r(&seconds,&utc) && strftime(text,sizeof(text),"%Y-%m-%dT%H:%M:%SZ",&utc))cJSON_AddStringToObject(object,key,text);
    else cJSON_AddNullToObject(object,key);
}
static esp_err_t ha_status_get(httpd_req_t *req) {
    char token[KATMED_WEB_TOKEN_HEX+1];if(!require_session(req,false,token))return ESP_OK;
    KatmedConfigRequest request={.operation=KATMED_CONFIG_HA_GET};KatmedConfigResponse response={0};
    KatmedConfigStatus status=katmed_config_exchange(&request,&response,BRIDGE_TIMEOUT_MS);
    if(status!=KATMED_CONFIG_OK)return bridge_error(req,status);
    static const char *severity[]={"none","blue","yellow","red"};
    if(response.ha.alarm_severity>3)return error_reply(req,"503 Service Unavailable","invalid_snapshot");
    cJSON *obj=cJSON_CreateObject();cJSON_AddNumberToObject(obj,"schema_version",1);
    cJSON_AddStringToObject(obj,"device_id",response.ha.device_id);cJSON_AddStringToObject(obj,"boot_id",response.ha.boot_id);
    cJSON_AddBoolToObject(obj,"alarm_active",response.ha.alarm_active);cJSON_AddBoolToObject(obj,"boot_notice",response.ha.boot_notice);
    cJSON_AddStringToObject(obj,"alarm_severity",severity[response.ha.alarm_severity]);
    utc_json(obj,"next_due",response.ha.next_due_ms);utc_json(obj,"last_dose",response.ha.last_dose_ms);
    cJSON_AddBoolToObject(obj,"last_dose_known",response.ha.last_dose_known);cJSON_AddNumberToObject(obj,"emergency_button_sequence",response.ha.emergency_button_sequence);
    return json_reply(req,"200 OK",obj);
}

static KatmedConfigField config_field(const char *name, bool *found)
{
    static const struct { const char *name; KatmedConfigField field; } fields[] = {
        {"medication_hours", KATMED_CONFIG_MEDICATION_HOURS},
        {"image_hours", KATMED_CONFIG_IMAGE_HOURS},
        {"next_due_hhmm", KATMED_CONFIG_NEXT_DUE_HHMM},
        {"clock_style", KATMED_CONFIG_CLOCK_STYLE},
        {"orientation", KATMED_CONFIG_ORIENTATION},
        {"rotation", KATMED_CONFIG_ROTATION},
        {"brightness",KATMED_CONFIG_BRIGHTNESS},{"night_enabled",KATMED_CONFIG_NIGHT_ENABLED},
        {"night_start",KATMED_CONFIG_NIGHT_START},{"night_end",KATMED_CONFIG_NIGHT_END},
        {"copy_night",KATMED_CONFIG_COPY_NIGHT},
        {"system_datetime",KATMED_CONFIG_SYSTEM_DATETIME},
    };
    for (size_t i = 0; i < sizeof(fields) / sizeof(fields[0]); ++i)
        if (strcmp(name, fields[i].name) == 0) {
            *found = true;
            return fields[i].field;
        }
    *found = false;
    return KATMED_CONFIG_MEDICATION_HOURS;
}

static bool copy_bounded(char *dst, size_t cap, const char *source)
{
    if (!source) return false;
    size_t len = strnlen(source, cap);
    if (len >= cap) return false;
    memcpy(dst, source, len + 1);
    return true;
}

static esp_err_t config_put(httpd_req_t *req)
{
    char token[KATMED_WEB_TOKEN_HEX + 1];
    if (!require_session(req, true, token)) return ESP_OK;
    cJSON *obj = read_json(req);
    const char *const keys[] = {"field", "value", "revision", "preview_token"};
    const char *field_name = json_string(obj, "field", 32);
    const char *revision = json_string(obj, "revision", KATMED_CONFIG_REVISION_MAX - 1);
    const char *preview_token = json_string(obj, "preview_token",
                                            KATMED_CONFIG_PREVIEW_TOKEN_MAX - 1);
    bool found = false;
    KatmedConfigField field = field_name ? config_field(field_name, &found) :
                                             KATMED_CONFIG_MEDICATION_HOURS;
    char value[KATMED_CONFIG_VALUE_MAX] = {0};
    const cJSON *raw_value = cJSON_GetObjectItemCaseSensitive(obj, "value");
    bool value_valid = false;
    if (field == KATMED_CONFIG_ORIENTATION && cJSON_IsNumber(raw_value) &&
        raw_value->valuedouble == raw_value->valueint) {
        int degrees = raw_value->valueint;
        if (degrees == 0 || degrees == 90 || degrees == 180 || degrees == 270) {
            snprintf(value, sizeof(value), "%d", degrees);
            value_valid = true;
        }
    } else if (cJSON_IsString(raw_value)) {
        value_valid = copy_bounded(value, sizeof(value), raw_value->valuestring);
    }
    if (!keys_only(obj, keys, 4) || !revision || !found || !value_valid ||
        (field == KATMED_CONFIG_NEXT_DUE_HHMM && !preview_token) ||
        (field != KATMED_CONFIG_NEXT_DUE_HHMM && preview_token)) {
        if (obj) { wipe_json(obj); cJSON_Delete(obj); }
        return error_reply(req, "422 Unprocessable Entity", "invalid");
    }
    KatmedConfigRequest request = {.operation = KATMED_CONFIG_SAVE, .field = field};
    bool copied = copy_bounded(request.value, sizeof(request.value), value) &&
                  copy_bounded(request.revision, sizeof(request.revision), revision) &&
                  (!preview_token || copy_bounded(request.preview_token,
                                                  sizeof(request.preview_token), preview_token));
    wipe_json(obj);
    cJSON_Delete(obj);
    if (!copied) return error_reply(req, "422 Unprocessable Entity", "invalid");
    KatmedConfigResponse response = {0};
    KatmedConfigStatus status = katmed_config_exchange(&request, &response,
                                                       BRIDGE_TIMEOUT_MS);
    if (status != KATMED_CONFIG_OK || response.status != KATMED_CONFIG_OK)
        return bridge_error(req, status != KATMED_CONFIG_OK ? status : response.status);
    cJSON *reply=config_object(&response.snapshot);
    if(reply && field==KATMED_CONFIG_SYSTEM_DATETIME)
        cJSON_AddStringToObject(reply,"accepted_system_datetime",request.value);
    return json_reply(req, "200 OK", reply);
}

static void local_datetime_text(const LocalDateTime *value, char out[48])
{
    snprintf(out, 48, "%04d-%02u-%02u %02u:%02u",
             value->year, value->month, value->day, value->hour, value->minute);
}

static esp_err_t preview_post(httpd_req_t *req)
{
    char token[KATMED_WEB_TOKEN_HEX + 1];
    if (!require_session(req, true, token)) return ESP_OK;
    cJSON *obj = read_json(req);
    const char *const keys[] = {"time", "revision"};
    const char *time = json_string(obj, "time", 5);
    const char *revision = json_string(obj, "revision", KATMED_CONFIG_REVISION_MAX - 1);
    if (!keys_only(obj, keys, 2) || !time || !revision || strlen(time) != 5) {
        if (obj) { wipe_json(obj); cJSON_Delete(obj); }
        return error_reply(req, "422 Unprocessable Entity", "invalid");
    }
    KatmedConfigRequest request = {.operation = KATMED_CONFIG_PREVIEW_TIME,
                                    .field = KATMED_CONFIG_NEXT_DUE_HHMM};
    bool copied = copy_bounded(request.value, sizeof(request.value), time) &&
                  copy_bounded(request.revision, sizeof(request.revision), revision);
    wipe_json(obj);
    cJSON_Delete(obj);
    if (!copied) return error_reply(req, "422 Unprocessable Entity", "invalid");
    KatmedConfigResponse response = {0};
    KatmedConfigStatus status = katmed_config_exchange(&request, &response,
                                                       BRIDGE_TIMEOUT_MS);
    if (status != KATMED_CONFIG_OK || response.status != KATMED_CONFIG_OK)
        return bridge_error(req, status != KATMED_CONFIG_OK ? status : response.status);
    cJSON *result = cJSON_CreateObject();
    if (!result) return error_reply(req, "503 Service Unavailable", "memory");
    char regular[48], effective[48];
    local_datetime_text(&response.preview.regular_local, regular);
    local_datetime_text(&response.preview.effective_local, effective);
    cJSON_AddStringToObject(result, "time", response.preview.time);
    cJSON_AddStringToObject(result, "regular_local", regular);
    cJSON_AddStringToObject(result, "effective_local", effective);
    cJSON_AddBoolToObject(result, "night_advanced", response.preview.night_advanced);
    cJSON_AddBoolToObject(result, "skipped_nonexistent_time",
                          response.preview.skipped_nonexistent_time);
    cJSON_AddStringToObject(result, "preview_token", response.preview.preview_token);
    return json_reply(req, "200 OK", result);
}

static esp_err_t redirect_get(httpd_req_t *req)
{
    char host[KATMED_WEB_IDENTIFIER_MAX];
    if (!web.https || !request_host(req, host))
        return error_reply(req, "403 Forbidden", "host");
    char location[KATMED_WEB_IDENTIFIER_MAX+10u];
    snprintf(location, sizeof(location), "https://%s/", host);
    httpd_resp_set_status(req, "308 Permanent Redirect");
    httpd_resp_set_hdr(req, "Location", location);
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, NULL, 0);
}

static esp_err_t identifier_reply(httpd_req_t *req)
{
    char identifier[KATMED_WEB_IDENTIFIER_MAX];
    if (!katmed_web_acme_identifier(identifier,sizeof(identifier)))
        return error_reply(req,"503 Service Unavailable","unavailable");
    cJSON *obj=cJSON_CreateObject();
    if (!obj) return error_reply(req,"503 Service Unavailable","memory");
    cJSON_AddStringToObject(obj,"identifier",identifier);
    return json_reply(req,"200 OK",obj);
}

static esp_err_t identifier_get(httpd_req_t *req)
{
    char token[KATMED_WEB_TOKEN_HEX+1];
    if (!require_session(req,false,token)) return ESP_OK;
    return identifier_reply(req);
}

static esp_err_t identifier_put(httpd_req_t *req)
{
    char token[KATMED_WEB_TOKEN_HEX+1];
    if (!require_session(req,true,token)) return ESP_OK;
    cJSON *obj=read_json(req);
    const char *const keys[]={"identifier","previous"};
    const char *value=json_string(obj,"identifier",KATMED_WEB_IDENTIFIER_MAX-1);
    const char *previous=json_string(obj,"previous",KATMED_WEB_IDENTIFIER_MAX-1);
    if (!keys_only(obj,keys,2) || !value || !previous || !katmed_web_identifier_valid(value)) {
        if (obj) {wipe_json(obj);cJSON_Delete(obj);}
        return error_reply(req,"422 Unprocessable Entity","invalid");
    }
    xSemaphoreTake(web.auth_mutex,portMAX_DELAY);
    bool ready=web.identifier_ready;
    bool stale=strcmp(previous,web.acme_identifier)!=0;
    bool identity_conflict=web.server_pending ||
        (web.server_identity && strcmp(value,web.server_identity->dns)!=0);
    bool ok=ready && !stale && !identity_conflict && save_identifier(&web,value);
    xSemaphoreGive(web.auth_mutex);
    wipe_json(obj);cJSON_Delete(obj);
    if (identity_conflict) return error_reply(req,"409 Conflict","identity_active");
    if (!ready || (!stale && !ok)) return error_reply(req,"503 Service Unavailable","commit_unknown");
    if (stale) return error_reply(req,"409 Conflict","stale");
    return identifier_reply(req);
}

static bool register_routes(httpd_handle_t server)
{
    static const struct {
        const char *path;
        int method;
        esp_err_t (*handler)(httpd_req_t *);
    } routes[] = {
        {"/", HTTP_GET, page_get},
        {"/style.css", HTTP_GET, style_get},
        {"/app.js", HTTP_GET, script_get},
        {"/i18n.js", HTTP_GET, language_script_get},
        {"/api/language", HTTP_GET, language_get},
        {"/api/language", HTTP_PUT, language_put},
        {"/api/bootstrap", HTTP_GET, bootstrap_get},
        {"/api/info", HTTP_GET, info_get},
        {"/api/setup", HTTP_POST, setup_post},
        {"/api/login", HTTP_POST, login_post},
        {"/api/logout", HTTP_POST, logout_post},
        {"/api/runtime-setup", HTTP_GET, runtime_setup_get},
        {"/api/runtime-setup", HTTP_PUT, runtime_setup_put},
        {"/api/runtime-setup/exit", HTTP_POST, runtime_setup_exit_post},
        {"/api/ha/status", HTTP_GET, ha_status_get},
        {"/api/config", HTTP_GET, config_get},
        {"/api/config", HTTP_PUT, config_put},
        {"/api/acme-identifier", HTTP_GET, identifier_get},
        {"/api/acme-identifier", HTTP_PUT, identifier_put},
        {"/api/config/preview-time", HTTP_POST, preview_post},
        {"/api/client-cert", HTTP_GET, client_cert_get},
        {"/api/client-cert", HTTP_POST, client_cert_post},
        {"/api/client-cert", HTTP_DELETE, client_cert_delete},
        {"/api/server-anchor", HTTP_POST, server_anchor_post},
        {"/api/server-identity", HTTP_GET, server_identity_get},
        {"/api/server-identity", HTTP_POST, server_identity_post},
    };
    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); ++i) {
        httpd_uri_t uri = {.uri = routes[i].path, .method = routes[i].method,
                           .handler = routes[i].handler, .user_ctx = NULL};
        if (httpd_register_uri_handler(server, &uri) != ESP_OK) return false;
    }
    KatmedWebWifiServices wifi = web.services.wifi;
    wifi.context = web.services.context;
    wifi.authorize = module_authorize;
    KatmedWebResetServices reset = web.services.reset;
    reset.context = web.services.context;
    reset.authorize = module_authorize;
    const KatmedWebMediaServices media = {
        .context = web.services.context,
        .authorize = module_authorize,
    };
    return katmed_web_wifi_register(server, &wifi) &&
           katmed_web_reset_register(server, &reset) &&
           katmed_web_media_register(server, &media);
}

static esp_err_t start_listeners(void)
{
#ifdef ESP_PLATFORM
    invalidate_bootstrap_snapshot();
#endif
    web_socket_diag_sample(monotonic_ms(), true);
    if (!resources_allow(false, "start_listeners", NULL)) {
        return ESP_ERR_NO_MEM;
    }
    if (web.https || web.redirect || web.tls_key_id != PSA_KEY_ID_NULL) {
        ESP_LOGE(WEB_TAG, "HTTPS listener from prior lifecycle remains active");
        return ESP_ERR_INVALID_STATE;
    }
    httpd_ssl_config_t tls = HTTPD_SSL_CONFIG_DEFAULT();
#if CONFIG_IDF_TARGET_ESP32C6
    /* Keep a completed client connection while another browser connection
     * arrives; a single LRU slot can discard the first request after TLS. */
    tls.httpd.max_open_sockets = 2;
#else
    tls.httpd.max_open_sockets = 1;
#endif
    /* Local routes plus Wi-Fi, reset and media. */
    tls.httpd.max_uri_handlers = 38;
    tls.httpd.backlog_conn = 1;
    tls.httpd.lru_purge_enable = true;
    tls.httpd.recv_wait_timeout = 2;
    tls.httpd.send_wait_timeout = 2;
    tls.tls_handshake_timeout_ms = 4000;
    tls.servercert = web.server_identity ? (const unsigned char *)web.server_identity->chain : web.identity.cert;
    tls.servercert_len = web.server_identity ? web.server_identity->chain_len : web.identity.cert_len;
    tls.user_cb = tls_session_callback;
    if (web.auth.record.cert_len) {
        tls.cacert_pem = web.auth.record.client_cert;
        tls.cacert_len = web.auth.record.cert_len;
#ifdef CONFIG_ESP_TLS_SERVER_MIN_AUTH_MODE_OPTIONAL
        tls.client_cert_authmode_optional = true;
#else
        ESP_LOGE(WEB_TAG, "optional client certificate verification unavailable");
        return ESP_ERR_NOT_SUPPORTED;
#endif
    }
    const uint8_t *server_key = web.server_identity ? web.server_identity->key : web.identity.key;
    size_t server_key_len = web.server_identity ? sizeof(web.server_identity->key) : web.identity.key_len;
    if (server_key_len == 32) {
        /* New identities store a raw P-256 scalar. prvtkey_pem is parsed as
         * PEM/DER by esp-tls, so provide its supported PSA key reference. */
        psa_key_attributes_t attributes = PSA_KEY_ATTRIBUTES_INIT;
        psa_set_key_type(&attributes, PSA_KEY_TYPE_ECC_KEY_PAIR(PSA_ECC_FAMILY_SECP_R1));
        psa_set_key_bits(&attributes, 256);
        psa_set_key_usage_flags(&attributes, PSA_KEY_USAGE_SIGN_HASH);
        /* Match the installed PK/TLS layer's native ECDSA variant. With
         * deterministic ECDSA enabled, randomized-only policy makes the
         * opaque key unusable during server certificate selection. */
        psa_set_key_algorithm(&attributes, MBEDTLS_PK_ALG_ECDSA(PSA_ALG_SHA_256));
        psa_status_t status = psa_crypto_init();
        psa_key_id_t imported_key = PSA_KEY_ID_NULL;
        if (status == PSA_SUCCESS)
            status = psa_import_key(&attributes, server_key, server_key_len,
                                    &imported_key);
        psa_reset_key_attributes(&attributes);
        if (status != PSA_SUCCESS) {
            ESP_LOGE(WEB_TAG, "HTTPS server key import failed");
            return ESP_FAIL;
        }
        web.tls_key_id = imported_key;
        web.tls_key_config.source = ESP_KEY_SOURCE_PSA;
        web.tls_key_config.psa.key_id = web.tls_key_id;
        tls.server_key = &web.tls_key_config;
    } else {
        /* Existing DER identities retain their original parse path. */
        tls.prvtkey_pem = server_key;
        tls.prvtkey_len = server_key_len;
    }
    esp_err_t error = httpd_ssl_start(&web.https, &tls);
    if (error != ESP_OK || !web.https) {
        stop_listeners();
        ESP_LOGE(WEB_TAG, "HTTPS server start failed");
        return error == ESP_OK ? ESP_ERR_INVALID_STATE : error;
    }
    const bool admitted = resources_allow(true, NULL, "web_after_https_start");
    if (!admitted || !register_routes(web.https)) {
        ESP_LOGW(WEB_TAG, "HTTPS post-start admission or route registration failed");
        stop_listeners();
        return admitted ? ESP_FAIL : ESP_ERR_NO_MEM;
    }
#if CONFIG_IDF_TARGET_ESP32C3
    /* The route snapshot does not participate in resource admission. */
    (void)resources_allow(true, NULL, "web_after_https_routes");
#endif
    httpd_config_t plain = HTTPD_DEFAULT_CONFIG();
    plain.server_port = 80;
    plain.ctrl_port = tls.httpd.ctrl_port + 1;
    plain.max_open_sockets = 1;
    plain.max_uri_handlers = 2;
    plain.stack_size = 3072;
    plain.backlog_conn = 1;
    plain.recv_wait_timeout = 2;
    plain.send_wait_timeout = 2;
    plain.uri_match_fn = katmed_web_plain_uri_match;
    error = httpd_start(&web.redirect, &plain);
    if (error != ESP_OK || !web.redirect) {
        ESP_LOGW(WEB_TAG, "HTTP redirect start failed");
        stop_listeners();
        return error == ESP_OK ? ESP_ERR_INVALID_STATE : error;
    }
    httpd_uri_t redirect = {.uri = "/*", .method = HTTP_GET,
                            .handler = redirect_get, .user_ctx = NULL};
    error = httpd_register_uri_handler(web.redirect, &redirect);
    if (error != ESP_OK) {
        ESP_LOGW(WEB_TAG, "HTTP redirect URI registration failed stage=redirect_uri err=%s (0x%x)",
                 esp_err_to_name(error), (unsigned)error);
        stop_listeners();
        return error;
    }
    if (!resources_allow(true, "final_admission", "web_after_redirect_registration")) {
        stop_listeners();
        return ESP_ERR_NO_MEM;
    }
    web.started = true;
#ifdef ESP_PLATFORM
    KatmedWebBootstrapSnapshot snapshot = {0};
    if (!web.server_identity &&
        describe_bootstrap_leaf(tls.servercert, tls.servercert_len, &snapshot)) {
        xSemaphoreTake(web.auth_mutex, portMAX_DELAY);
        if (web.identifier_ready && !web.restart_pending && !web.server_pending &&
            !web.server_quarantined)
            publish_bootstrap_snapshot(&snapshot, web.acme_identifier);
        xSemaphoreGive(web.auth_mutex);
    }
#endif
    web_socket_diag_sample(monotonic_ms(), true);
    return ESP_OK;
}

static bool management_enabled=true;
void katmed_web_set_enabled(bool enabled) {
#ifdef ESP_PLATFORM
    if (!enabled) invalidate_bootstrap_snapshot();
#endif
    management_enabled=enabled;
    if (!enabled) katmed_web_stop();
}

esp_err_t katmed_web_start(const KatmedWebServices *services)
{
    if (!management_enabled) return ESP_ERR_INVALID_STATE;
    if (services) web.services = *services;
    if (web.started || web.nvs_open) return web.started ? ESP_OK : ESP_ERR_INVALID_STATE;
    if (!resources_allow(false, "katmed_web_start", NULL)) {
        return ESP_ERR_NO_MEM;
    }
    /* Fresh devices reach Web before any provisioned Mesh/Wi-Fi startup. */
    esp_err_t error = esp_netif_init();
    if (error != ESP_OK) {
        ESP_LOGE(WEB_TAG, "TCP/IP initialization failed");
        return error;
    }
    web.certificate_fd = -1;
    error = nvs_open("katmed_web", NVS_READWRITE, &web.nvs);
    if (error != ESP_OK) {
        ESP_LOGE(WEB_TAG, "web security storage unavailable");
        return error;
    }
    web.nvs_open = true;
    if (!load_auth(&web) || !load_identifier(&web) ||
        !katmed_web_identity_load_or_create(web.nvs, &web.identity)) {
        ESP_LOGE(WEB_TAG, "web security identity unavailable");
        katmed_web_stop();
        return ESP_FAIL;
    }
    size_t marker_size = 0;
    esp_err_t marker_status = nvs_get_blob(web.nvs, "server_active", NULL, &marker_size);
    if (marker_status != ESP_ERR_NVS_NOT_FOUND) {
        unsigned slot = 0;
        web.server_identity = malloc(sizeof(*web.server_identity));
        if (marker_status != ESP_OK || !web.server_identity ||
            katmed_server_journal_load(web.nvs, web.server_identity, &slot) != KATMED_SERVER_ACTIVE ||
            strcmp(web.acme_identifier, web.server_identity->dns) != 0) {
            ESP_LOGE(WEB_TAG, "HTTPS server identity journal unavailable");
            katmed_web_stop();
            return ESP_FAIL;
        }
    }
    web.auth_mutex = xSemaphoreCreateMutex();
    error = web.auth_mutex ? start_listeners() : ESP_ERR_NO_MEM;
    if (error != ESP_OK) {
        katmed_web_stop();
        return error;
    }
    ESP_LOGI(WEB_TAG, "HTTPS configuration listener ready");
    return ESP_OK;
}

void katmed_web_poll(uint64_t now_ms)
{
    web_socket_diag_sample(now_ms, false);
    if (!management_enabled) return;
    if (!web.server_quarantined && !web.started && !web.https && !web.redirect &&
        web.tls_key_id == PSA_KEY_ID_NULL && now_ms >= web.retry_due_ms) {
        esp_err_t error = web.nvs_open ? start_listeners() : katmed_web_start(&web.services);
        if (error != ESP_OK) web.retry_due_ms = now_ms + 30000;
    }
    if (!web.nvs_open) return;
    if (web.auth_mutex && xSemaphoreTake(web.auth_mutex, 0) == pdTRUE) {
        katmed_web_auth_tick(&web.auth, now_ms);
        xSemaphoreGive(web.auth_mutex);
    }
    /* The bootstrap listener has no previous journal record. */
    if (web.server_pending && web.started &&
        atomic_load_explicit(&server_probe_active, memory_order_acquire)) {
        bool served = atomic_load_explicit(&server_probe_seen, memory_order_acquire);
        if (served) {
            atomic_store_explicit(&server_probe_active, false, memory_order_release);
            if (katmed_server_journal_commit(web.nvs, web.server_pending_slot)) {
                if (web.server_previous) {
                    wipe(web.server_previous, sizeof(*web.server_previous));
                    free(web.server_previous);
                    web.server_previous = NULL;
                }
                xSemaphoreTake(web.auth_mutex, portMAX_DELAY);
                web.server_pending = NULL;
                web.server_result = "active";
                xSemaphoreGive(web.auth_mutex);
                return;
            }
            /* The marker write may be durable despite an error. Stop the
             * candidate and quarantine instead of guessing which identity is
             * active across this boot and a later reboot. */
            if (!stop_listeners()) {
                web.server_quarantined = true;
            } else {
                web.server_quarantined = true;
            }
            xSemaphoreTake(web.auth_mutex, portMAX_DELAY);
            web.server_result = "uncertain";
            xSemaphoreGive(web.auth_mutex);
            return;
        }
        if (now_ms >= web.server_probe_deadline_ms) {
            atomic_store_explicit(&server_probe_active, false, memory_order_release);
            KatmedServerRecord *candidate = web.server_pending;
            KatmedServerRecord *previous = web.server_previous;
            if (!stop_listeners()) {
                web.server_quarantined = true;
                xSemaphoreTake(web.auth_mutex, portMAX_DELAY);
                web.server_result = "uncertain";
                xSemaphoreGive(web.auth_mutex);
                return;
            }
            xSemaphoreTake(web.auth_mutex, portMAX_DELAY);
            web.server_identity = previous;
            web.server_previous = NULL;
            web.server_pending = NULL;
            web.server_result = "failed";
            xSemaphoreGive(web.auth_mutex);
            wipe(candidate, sizeof(*candidate));
            free(candidate);
            if (start_listeners() != ESP_OK) web.retry_due_ms = now_ms + 30000u;
            return;
        }
    }
    xSemaphoreTake(web.auth_mutex, portMAX_DELAY);
    bool restart_ready = web.restart_pending && now_ms >= web.restart_due_ms;
    xSemaphoreGive(web.auth_mutex);
    if (!restart_ready) return;
    if (web.services.prepare_listener_stop &&
        !web.services.prepare_listener_stop(web.services.context)) return;
    if (!stop_listeners()) {
        xSemaphoreTake(web.auth_mutex, portMAX_DELAY);
        web.restart_pending = false;
        if (web.server_pending) web.server_quarantined = true;
        xSemaphoreGive(web.auth_mutex);
        ESP_LOGE(WEB_TAG, "HTTPS listener restart blocked by failed stop");
        return;
    }
    xSemaphoreTake(web.auth_mutex, portMAX_DELAY);
    web.restart_pending = false;
    bool identity_switch = web.server_pending != NULL;
    xSemaphoreGive(web.auth_mutex);
    if (identity_switch) {
        KatmedServerRecord *previous = web.server_identity;
        KatmedServerRecord *candidate = web.server_pending;
        xSemaphoreTake(web.auth_mutex, portMAX_DELAY);
        web.server_identity = candidate;
        xSemaphoreGive(web.auth_mutex);
        atomic_store_explicit(&server_probe_seen, false, memory_order_release);
        atomic_store_explicit(&server_probe_active, true, memory_order_release);
        bool started = start_listeners() == ESP_OK;
        bool served = atomic_load_explicit(&server_probe_seen, memory_order_acquire);
        if (started && !served) {
            /* Keep the candidate online only for a bounded opportunity to
             * complete a real TLS handshake. Poll handles proof or rollback. */
            web.server_previous = previous;
            web.server_probe_deadline_ms = now_ms + 10000u;
            return;
        }
        atomic_store_explicit(&server_probe_active, false, memory_order_release);
        bool committed = started && served &&
                         katmed_server_journal_commit(web.nvs, web.server_pending_slot);
        bool resolved_old = !started;
        /* A failed marker write, commit or readback has an uncertain durable
         * result. A same-handle read cannot prove that pending NVS state will
         * not later become durable, so do not claim success or guess rollback. */
        if (committed) {
            if (previous) { wipe(previous, sizeof(*previous)); free(previous); }
            xSemaphoreTake(web.auth_mutex, portMAX_DELAY);
            web.server_pending = NULL;
            web.server_result = "active";
            xSemaphoreGive(web.auth_mutex);
            return;
        }
        if (web.https || web.redirect || web.tls_key_id != PSA_KEY_ID_NULL)
            if (!stop_listeners()) resolved_old = false;
        if (!resolved_old || web.https || web.redirect || web.tls_key_id != PSA_KEY_ID_NULL) {
            /* Marker or listener state is uncertain. Do not restart a guessed
             * identity or free buffers that a surviving listener may borrow. */
            xSemaphoreTake(web.auth_mutex, portMAX_DELAY);
            web.server_quarantined = true;
            web.server_previous = previous;
            web.server_result = "uncertain";
            xSemaphoreGive(web.auth_mutex);
            ESP_LOGE(WEB_TAG, "HTTPS identity switch requires recovery");
            return;
        }
        xSemaphoreTake(web.auth_mutex, portMAX_DELAY);
        web.server_identity = previous;
        web.server_pending = NULL;
        web.server_result = "failed";
        xSemaphoreGive(web.auth_mutex);
        wipe(candidate, sizeof(*candidate)); free(candidate);
        if (start_listeners() != ESP_OK) {
            web.retry_due_ms = now_ms + 30000;
            ESP_LOGE(WEB_TAG, "HTTPS previous identity restore failed");
        }
        return;
    }
    if (start_listeners() != ESP_OK) {
        web.retry_due_ms = now_ms + 30000;
        ESP_LOGE(WEB_TAG, "HTTPS listener restart failed");
    }
}

bool katmed_web_pairing_code(char out[7])
{
    if (!out || !web.nvs_open || !web.auth_mutex ||
        xSemaphoreTake(web.auth_mutex, 0) != pdTRUE) return false;
    const char *code = katmed_web_auth_display_code(&web.auth);
    bool visible = code != NULL;
    if (visible) memcpy(out, code, 7);
    else out[0] = '\0';
    xSemaphoreGive(web.auth_mutex);
    return visible;
}

bool katmed_web_stop(void)
{
#ifdef ESP_PLATFORM
    invalidate_bootstrap_snapshot();
#endif
    if (web.services.prepare_listener_stop &&
        !web.services.prepare_listener_stop(web.services.context)) return false;
    if (!stop_listeners()) return false;
    atomic_store_explicit(&server_probe_active, false, memory_order_release);
    if (web.auth_mutex) {
        vSemaphoreDelete(web.auth_mutex);
        web.auth_mutex = NULL;
    }
    if (web.nvs_open) {
        nvs_close(web.nvs);
        web.nvs_open = false;
    }
    wipe(&web.auth, sizeof(web.auth));
    wipe(&web.identity, sizeof(web.identity));
    if (web.server_pending == web.server_identity) web.server_pending = NULL;
    if (web.server_identity) {
        wipe(web.server_identity, sizeof(*web.server_identity));
        free(web.server_identity);
        web.server_identity = NULL;
    }
    if (web.server_pending) {
        wipe(web.server_pending, sizeof(*web.server_pending));
        free(web.server_pending);
        web.server_pending = NULL;
    }
    if (web.server_previous) {
        wipe(web.server_previous, sizeof(*web.server_previous));
        free(web.server_previous);
        web.server_previous = NULL;
    }
    web.server_quarantined = false;
    web.restart_pending = false;
    return true;
}

httpd_handle_t katmed_web_acme_http_server(void)
{
    return web.started ? web.redirect : NULL;
}
