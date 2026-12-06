#include "firmware_online_status.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_ota_ops.h"
#include "esp_timer.h"
#include "firmware_manifest_verify.h"
#include "firmware_release.h"
#include "firmware_upload.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "json_text.h"
#include "management_network.h"
#include "management_restart.h"
#include "psa/crypto.h"
#include "station_uplink.h"
#include "system_status.h"

#define TAG "online_ota"
#define MANIFEST_MAX_BYTES 8192
#define OTA_HTTP_TIMEOUT_MS 10000
#define OTA_DOWNLOAD_BUF_SIZE 2048

typedef enum {
    JOB_NONE = 0,
    JOB_CHECK_P4,
    JOB_CHECK_MADRID,
    JOB_INSTALL_P4,
} online_job_t;

typedef struct {
    bool latest_valid;
    bool busy;
    bool installing;
    bool madrid_mode;
    char state[24];
    char error[48];
    char latest_version[32];
    char latest_sha[65];
    char image_url[192];
    size_t expected_bytes;
    size_t bytes_downloaded;
    bool connection_checked;
    bool dns_resolved;
    int open_error;
    int http_status;
    uint32_t header_elapsed_ms;
} online_ota_state_t;

static portMUX_TYPE state_lock = portMUX_INITIALIZER_UNLOCKED;
static online_ota_state_t ota_state = {.state = "idle"};
static TaskHandle_t worker_handle;

static const char *configured_origin(void)
{
#ifdef CONFIG_P4_ONLINE_OTA_ORIGIN
    return CONFIG_P4_ONLINE_OTA_ORIGIN;
#else
    return "";
#endif
}

static bool valid_https_origin(const char *origin)
{
    if (origin == NULL || strncmp(origin, "https://", 8) != 0) return false;
    const char *host = origin + 8;
    if (*host == '\0' || strpbrk(host, "/?#@") != NULL) return false;
    const char *colon = strchr(host, ':');
    size_t host_len = colon != NULL ? (size_t)(colon - host) : strlen(host);
    if (host_len == 0 || host_len >= 96 || host[0] == '.' || host[host_len - 1] == '.') return false;
    if (strstr(host, "..") != NULL) return false;
    for (size_t i = 0; i < host_len; ++i) {
        unsigned char c = (unsigned char)host[i];
        if (!isalnum(c) && c != '.' && c != '-') return false;
    }
    if (colon != NULL) {
        const char *port_str = colon + 1;
        if (*port_str == '\0') return false;
        unsigned long port = 0;
        for (const char *p = port_str; *p != '\0'; ++p) {
            if (!isdigit((unsigned char)*p)) return false;
            port = port * 10 + (unsigned long)(*p - '0');
            if (port > 65535) return false;
        }
        return port > 0;
    }
    return true;
}

static void get_device_id(char out[13])
{
    uint8_t mac[6] = {0};
    if (esp_efuse_mac_get_default(mac) != ESP_OK) {
        snprintf(out, 13, "000000000000");
        return;
    }
    for (size_t i = 0; i < sizeof(mac); ++i) {
        snprintf(out + i * 2, 3, "%02x", (unsigned)mac[i]);
    }
}

static bool valid_hex_string(const char *s, size_t expected_len)
{
    if (s == NULL || strlen(s) != expected_len) return false;
    for (size_t i = 0; i < expected_len; ++i) {
        if (!isxdigit((unsigned char)s[i])) return false;
    }
    return true;
}

static void set_state_error(const char *state_name, const char *err_name)
{
    taskENTER_CRITICAL(&state_lock);
    snprintf(ota_state.state, sizeof(ota_state.state), "%s", state_name);
    snprintf(ota_state.error, sizeof(ota_state.error), "%s", err_name);
    ota_state.busy = false;
    ota_state.installing = false;
    taskEXIT_CRITICAL(&state_lock);
}

static esp_err_t attach_auth_headers(esp_http_client_handle_t client, const char *device_id)
{
    esp_err_t err = esp_http_client_set_header(client, "Cache-Control", "no-store");
    if (err == ESP_OK) err = esp_http_client_set_header(client, "X-Device-Id", device_id);
#ifdef CONFIG_P4_ONLINE_OTA_TOKEN
    if (err == ESP_OK && CONFIG_P4_ONLINE_OTA_TOKEN[0] != '\0') {
        char bearer[160];
        snprintf(bearer, sizeof(bearer), "Bearer %s", CONFIG_P4_ONLINE_OTA_TOKEN);
        err = esp_http_client_set_header(client, "Authorization", bearer);
    }
#endif
    return err;
}

static const char *skip_ws(const char *p)
{
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') ++p;
    return p;
}

static const char *find_json_value(const char *json, const char *key)
{
    char pattern[48];
    snprintf(pattern, sizeof(pattern), "\"%s\"", key);
    const char *p = json;
    while ((p = strstr(p, pattern)) != NULL) {
        p += strlen(pattern);
        p = skip_ws(p);
        if (*p == ':') {
            return skip_ws(p + 1);
        }
    }
    return NULL;
}

static bool extract_json_string(const char *json, const char *key, char *out, size_t cap)
{
    const char *v = find_json_value(json, key);
    if (v == NULL || *v != '"') return false;
    ++v;
    size_t i = 0;
    while (*v != '\0' && *v != '"') {
        if (*v == '\\') {
            ++v;
            if (*v == '\0') return false;
        }
        if (i + 1 >= cap) return false;
        out[i++] = *v++;
    }
    if (*v != '"') return false;
    out[i] = '\0';
    return true;
}

static bool extract_json_size(const char *json, const char *key, size_t *out)
{
    const char *v = find_json_value(json, key);
    if (v == NULL || !isdigit((unsigned char)*v)) return false;
    char *end = NULL;
    unsigned long val = strtoul(v, &end, 10);
    if (end == v || val == 0) return false;
    *out = (size_t)val;
    return true;
}

static bool extract_json_bool(const char *json, const char *key, bool *out)
{
    const char *v = find_json_value(json, key);
    if (v == NULL) return false;
    if (strncmp(v, "true", 4) == 0 && !isalnum((unsigned char)v[4])) {
        *out = true;
        return true;
    }
    if (strncmp(v, "false", 5) == 0 && !isalnum((unsigned char)v[5])) {
        *out = false;
        return true;
    }
    return false;
}

static bool parse_and_validate_manifest(const char *json_text, bool madrid, const char *origin,
                                        const char *device_id, online_ota_state_t *out)
{
    bool ok_flag = false;
    if (!extract_json_bool(json_text, "ok", &ok_flag) || !ok_flag) return false;

    const char *rel = find_json_value(json_text, "release");
    if (rel == NULL || *rel != '{') return false;

    char fam[16] = {0};
    if (extract_json_string(rel, "family", fam, sizeof(fam))) {
        if (strcmp(fam, madrid ? "madrid" : "p4") != 0) return false;
    }

    char ver[32] = {0}, sha[65] = {0}, rel_id[65] = {0}, app_sha[65] = {0}, url[192] = {0};
    size_t size = 0;
    if (!extract_json_string(rel, "firmware_version", ver, sizeof(ver)) ||
        !extract_json_string(rel, "image_sha256", sha, sizeof(sha)) ||
        !extract_json_string(rel, "release_id", rel_id, sizeof(rel_id)) ||
        !extract_json_string(rel, "app_elf_sha256", app_sha, sizeof(app_sha)) ||
        !extract_json_string(rel, "image_url", url, sizeof(url)) ||
        !extract_json_size(rel, "size", &size)) {
        return false;
    }
    if (!valid_hex_string(sha, 64) || !valid_hex_string(app_sha, 64) || strcmp(rel_id, sha) != 0) {
        return false;
    }

    char expected_url[192];
    int url_len = snprintf(expected_url, sizeof(expected_url), "%s/api/p4/ota/%simages/%s.bin?device_id=%s",
                           origin, madrid ? "madrid/" : "", sha, device_id);
    if (url_len <= 0 || (size_t)url_len >= sizeof(expected_url) || strcmp(url, expected_url) != 0) {
        return false;
    }

    bool sig_checked = false;
    char sig_b64[256] = {0};
    extract_json_string(rel, "signature", sig_b64, sizeof(sig_b64));
    if (!firmware_manifest_verify_signature((const uint8_t *)sha, strlen(sha), sig_b64, &sig_checked)) {
        return false;
    }
    if (madrid) {
        firmware_manifest_set_madrid_state(true, false, "manifest_verified");
    }

    snprintf(out->latest_version, sizeof(out->latest_version), "%s", ver);
    snprintf(out->latest_sha, sizeof(out->latest_sha), "%s", sha);
    snprintf(out->image_url, sizeof(out->image_url), "%s", url);
    out->expected_bytes = size;
    out->latest_valid = true;
    return true;
}

static void run_manifest_check(bool madrid)
{
    const char *origin = configured_origin();
    char device_id[13];
    get_device_id(device_id);

    char url[256];
    snprintf(url, sizeof(url),
             "%s/api/p4/ota/%smanifest?device_id=%s&hardware_revision=%s&hardware_profile=%s",
             origin, madrid ? "madrid/" : "", device_id,
             CONFIG_P4_HARDWARE_REVISION, CONFIG_P4_HARDWARE_PROFILE);

    esp_http_client_config_t cfg = {
        .url = url,
        .transport_type = HTTP_TRANSPORT_OVER_SSL,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = OTA_HTTP_TIMEOUT_MS,
        .disable_auto_redirect = true,
        .buffer_size = 1024,
        .buffer_size_tx = 512,
    };

    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (client == NULL) {
        set_state_error("error", "manifest_memory");
        return;
    }
    attach_auth_headers(client, device_id);

    int64_t t0 = esp_timer_get_time();
    esp_err_t err = esp_http_client_open(client, 0);
    if (err != ESP_OK) {
        taskENTER_CRITICAL(&state_lock);
        ota_state.connection_checked = true;
        ota_state.open_error = err;
        taskEXIT_CRITICAL(&state_lock);
        esp_http_client_cleanup(client);
        set_state_error("error", "manifest_connect");
        return;
    }

    int64_t content_len = esp_http_client_fetch_headers(client);
    uint32_t header_ms = (uint32_t)((esp_timer_get_time() - t0) / 1000);
    int status = esp_http_client_get_status_code(client);

    taskENTER_CRITICAL(&state_lock);
    ota_state.connection_checked = true;
    ota_state.dns_resolved = true;
    ota_state.open_error = 0;
    ota_state.http_status = status;
    ota_state.header_elapsed_ms = header_ms;
    taskEXIT_CRITICAL(&state_lock);

    if (status == 404) {
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        set_state_error("idle", "no_release");
        return;
    }
    if (status != 200 || content_len <= 0 || content_len > MANIFEST_MAX_BYTES) {
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        set_state_error("error", status != 200 ? "manifest_http" : "manifest_length");
        return;
    }

    char *buf = malloc((size_t)content_len + 1);
    if (buf == NULL) {
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        set_state_error("error", "manifest_memory");
        return;
    }

    size_t read_total = 0;
    while (read_total < (size_t)content_len) {
        int r = esp_http_client_read(client, buf + read_total, (int)((size_t)content_len - read_total));
        if (r <= 0) break;
        read_total += (size_t)r;
    }
    buf[read_total] = '\0';
    esp_http_client_close(client);
    esp_http_client_cleanup(client);

    if (read_total != (size_t)content_len) {
        free(buf);
        set_state_error("error", "manifest_incomplete");
        return;
    }

    online_ota_state_t parsed = {0};
    bool valid = parse_and_validate_manifest(buf, madrid, origin, device_id, &parsed);
    free(buf);

    if (!valid) {
        set_state_error("error", "manifest_format");
        return;
    }

    const char *rel = firmware_release_relation(parsed.latest_version, REBUILT_FIRMWARE_VERSION, "different_build");
    bool avail = strcmp(rel, "newer") == 0 || strcmp(rel, "different_build") == 0;

    taskENTER_CRITICAL(&state_lock);
    ota_state.latest_valid = true;
    ota_state.madrid_mode = madrid;
    snprintf(ota_state.latest_version, sizeof(ota_state.latest_version), "%s", parsed.latest_version);
    snprintf(ota_state.latest_sha, sizeof(ota_state.latest_sha), "%s", parsed.latest_sha);
    snprintf(ota_state.image_url, sizeof(ota_state.image_url), "%s", parsed.image_url);
    ota_state.expected_bytes = parsed.expected_bytes;
    ota_state.bytes_downloaded = 0;
    snprintf(ota_state.state, sizeof(ota_state.state), "%s", avail ? "available" : "up_to_date");
    ota_state.error[0] = '\0';
    ota_state.busy = false;
    ota_state.installing = false;
    taskEXIT_CRITICAL(&state_lock);
}

static void run_online_install(void)
{
    online_ota_state_t snap;
    taskENTER_CRITICAL(&state_lock);
    snap = ota_state;
    ota_state.bytes_downloaded = 0;
    snprintf(ota_state.state, sizeof(ota_state.state), "downloading");
    taskEXIT_CRITICAL(&state_lock);

    const esp_partition_t *target = esp_ota_get_next_update_partition(NULL);
    if (target == NULL || snap.expected_bytes == 0 || snap.expected_bytes > target->size) {
        set_state_error("error", "partition_unavailable");
        return;
    }

    char device_id[13];
    get_device_id(device_id);
    esp_http_client_config_t cfg = {
        .url = snap.image_url,
        .transport_type = HTTP_TRANSPORT_OVER_SSL,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = OTA_HTTP_TIMEOUT_MS,
        .disable_auto_redirect = true,
        .buffer_size = 2048,
        .buffer_size_tx = 512,
    };

    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (client == NULL) {
        set_state_error("error", "download_memory");
        return;
    }
    attach_auth_headers(client, device_id);

    if (esp_http_client_open(client, 0) != ESP_OK) {
        esp_http_client_cleanup(client);
        set_state_error("error", "download_connect");
        return;
    }
    int64_t content_len = esp_http_client_fetch_headers(client);
    int status = esp_http_client_get_status_code(client);
    if (status != 200 || (content_len > 0 && (size_t)content_len != snap.expected_bytes)) {
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        set_state_error("error", status != 200 ? "download_http" : "download_length");
        return;
    }

    esp_ota_handle_t ota_handle = 0;
    if (esp_ota_begin(target, snap.expected_bytes, &ota_handle) != ESP_OK) {
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        set_state_error("error", "ota_begin_failed");
        return;
    }

    uint8_t *buf = malloc(OTA_DOWNLOAD_BUF_SIZE);
    if (buf == NULL) {
        esp_ota_abort(ota_handle);
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        set_state_error("error", "download_memory");
        return;
    }

    psa_hash_operation_t hash = PSA_HASH_OPERATION_INIT;
    if (psa_crypto_init() != PSA_SUCCESS || psa_hash_setup(&hash, PSA_ALG_SHA_256) != PSA_SUCCESS) {
        psa_hash_abort(&hash);
        free(buf);
        esp_ota_abort(ota_handle);
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        set_state_error("error", "sha256_init_failed");
        return;
    }

    size_t total = 0;
    bool write_ok = true;
    while (total < snap.expected_bytes) {
        size_t want = snap.expected_bytes - total;
        if (want > OTA_DOWNLOAD_BUF_SIZE) want = OTA_DOWNLOAD_BUF_SIZE;
        int r = esp_http_client_read(client, (char *)buf, (int)want);
        if (r <= 0) {
            write_ok = false;
            break;
        }
        if (esp_ota_write(ota_handle, buf, (size_t)r) != ESP_OK ||
            psa_hash_update(&hash, buf, (size_t)r) != PSA_SUCCESS) {
            write_ok = false;
            break;
        }
        total += (size_t)r;
        taskENTER_CRITICAL(&state_lock);
        ota_state.bytes_downloaded = total;
        taskEXIT_CRITICAL(&state_lock);
    }

    free(buf);
    esp_http_client_close(client);
    esp_http_client_cleanup(client);

    uint8_t digest[32];
    size_t digest_size = 0;
    bool sha_ok = psa_hash_finish(&hash, digest, sizeof(digest), &digest_size) == PSA_SUCCESS &&
                  digest_size == sizeof(digest);
    psa_hash_abort(&hash);

    char actual_sha[65] = {0};
    if (sha_ok) {
        for (size_t i = 0; i < sizeof(digest); ++i) {
            snprintf(actual_sha + i * 2, 3, "%02x", (unsigned)digest[i]);
        }
    }

    if (!write_ok || !sha_ok || total != snap.expected_bytes || strcmp(actual_sha, snap.latest_sha) != 0) {
        esp_ota_abort(ota_handle);
        set_state_error("error", strcmp(actual_sha, snap.latest_sha) != 0 ? "sha256_mismatch" : "download_incomplete");
        return;
    }

    if (esp_ota_end(ota_handle) != ESP_OK || esp_ota_set_boot_partition(target) != ESP_OK) {
        set_state_error("error", "ota_commit_failed");
        return;
    }

    taskENTER_CRITICAL(&state_lock);
    snprintf(ota_state.state, sizeof(ota_state.state), "rebooting");
    ota_state.error[0] = '\0';
    ota_state.busy = false;
    ota_state.installing = false;
    taskEXIT_CRITICAL(&state_lock);

    if (management_restart_schedule() != ESP_OK) {
        ESP_LOGW(TAG, "Reboot schedule unavailable after online OTA");
    }
}

static void online_ota_worker(void *arg)
{
    online_job_t job = (online_job_t)(uintptr_t)arg;
    if (job == JOB_CHECK_P4) {
        run_manifest_check(false);
    } else if (job == JOB_CHECK_MADRID) {
        run_manifest_check(true);
    } else if (job == JOB_INSTALL_P4) {
        run_online_install();
    }
    taskENTER_CRITICAL(&state_lock);
    worker_handle = NULL;
    taskEXIT_CRITICAL(&state_lock);
    vTaskDelete(NULL);
}

static esp_err_t send_json(httpd_req_t *request, const char *status, const char *body)
{
    esp_err_t error = httpd_resp_set_status(request, status);
    if (error == ESP_OK) error = httpd_resp_set_type(request, "application/json");
    if (error == ESP_OK) error = httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    return error == ESP_OK ? httpd_resp_sendstr(request, body) : error;
}

static const char *read_family(httpd_req_t *request)
{
    size_t query_length = httpd_req_get_url_query_len(request);
    if (query_length == 0) return "p4";
    char query[96], family[12];
    if (query_length >= sizeof(query) ||
        httpd_req_get_url_query_str(request, query, sizeof(query)) != ESP_OK) return NULL;
    esp_err_t error = httpd_query_key_value(query, "family", family, sizeof(family));
    if (error == ESP_ERR_NOT_FOUND) return "p4";
    if (error != ESP_OK) return NULL;
    if (family[0] == '\0' || strcmp(family, "p4") == 0) return "p4";
    if (strcmp(family, "madrid") == 0) return "madrid";
    return NULL;
}

bool firmware_online_busy(void)
{
    taskENTER_CRITICAL(&state_lock);
    bool busy = ota_state.busy || ota_state.installing;
    taskEXIT_CRITICAL(&state_lock);
    return busy;
}

esp_err_t firmware_online_status_handler(httpd_req_t *request)
{
    const char *family = read_family(request);
    if (family == NULL) {
        return send_json(request, "400 Bad Request", "{\"ok\":false,\"error\":\"invalid_ota_family\"}");
    }
    bool madrid = strcmp(family, "madrid") == 0;
    bool supported = valid_https_origin(configured_origin());
    station_uplink_status_t station = station_uplink_status();
    bool local_busy = firmware_upload_busy();

    online_ota_state_t snap;
    taskENTER_CRITICAL(&state_lock);
    snap = ota_state;
    taskEXIT_CRITICAL(&state_lock);

    bool online_busy = snap.busy || snap.installing;
    bool resource_busy = local_busy || online_busy;
    const char *owner = !resource_busy ? ""
        : local_busy ? (strcmp(firmware_upload_state(), "rebooting") == 0 ? "reboot" : "local")
        : (snap.madrid_mode ? "madrid" : "p4");

    char build_version[JSON_TEXT32_CAPACITY];
    char elf_sha256[65];
    json_escape_text32((const uint8_t *)esp_app_get_description()->version, build_version);
    esp_app_get_elf_sha256(elf_sha256, sizeof(elf_sha256));

    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t img_state = ESP_OTA_IMG_UNDEFINED;
    bool boot_validated = running != NULL && esp_ota_get_state_partition(running, &img_state) == ESP_OK &&
                          img_state == ESP_OTA_IMG_VALID;

    const char *rel = snap.latest_valid
        ? firmware_release_relation(snap.latest_version, REBUILT_FIRMWARE_VERSION, "different_build")
        : "unknown";
    bool update_avail = snap.latest_valid &&
                        (strcmp(rel, "newer") == 0 || strcmp(rel, "different_build") == 0);
    const char *err_str = !supported ? (madrid ? "madrid_not_configured" : "p4_manifest_unavailable") : snap.error;

    firmware_manifest_sec_t msec = firmware_manifest_sec_snapshot();
    char body[1152];
    int length = snprintf(body, sizeof(body),
        "{\"family\":\"%s\",\"online\":%s,\"supported\":%s,\"madridSupported\":%s,"
        "\"madridPreinstalled\":%s,\"madridState\":\"%s\","
        "\"signatureKeyProvisioned\":%s,\"signatureChecked\":%s,\"signatureValid\":%s,"
        "\"currentVersion\":\"%s\",\"currentSha\":\"unknown\","
        "\"buildVersion\":\"%s\",\"appElfSha256\":\"%s\",\"latestVersion\":\"%s\",\"latestSha\":\"%s\","
        "\"latestValid\":%s,\"updateAvailable\":%s,\"relation\":\"%s\",\"state\":\"%s\","
        "\"busy\":%s,\"installing\":%s,\"flashBusy\":%s,\"resourceBusy\":%s,"
        "\"resourceOwner\":\"%s\",\"bytesDownloaded\":%zu,\"expectedBytes\":%zu,"
        "\"bootValidated\":%s,\"error\":\"%s\","
        "\"connection\":{\"checked\":%s,\"dnsResolved\":%s,\"openError\":%d,\"httpStatus\":%d,\"headerElapsedMs\":%lu}}",
        family, station.associated && station.ip.addr ? "true" : "false",
        supported ? "true" : "false", (supported || msec.madrid_supported) ? "true" : "false",
        msec.madrid_preinstalled ? "true" : "false", msec.madrid_state,
        msec.key_provisioned ? "true" : "false", msec.signature_checked ? "true" : "false",
        msec.signature_valid ? "true" : "false",
        REBUILT_FIRMWARE_VERSION, build_version, elf_sha256,
        snap.latest_valid ? snap.latest_version : "", snap.latest_valid ? snap.latest_sha : "",
        snap.latest_valid ? "true" : "false", update_avail ? "true" : "false",
        rel, snap.state, online_busy ? "true" : "false", snap.installing ? "true" : "false",
        (local_busy || snap.installing) ? "true" : "false", resource_busy ? "true" : "false",
        owner, snap.bytes_downloaded, snap.expected_bytes,
        boot_validated ? "true" : "false", err_str,
        snap.connection_checked ? "true" : "false", snap.dns_resolved ? "true" : "false",
        snap.open_error, snap.http_status, (unsigned long)snap.header_elapsed_ms);
    if (length < 0 || (size_t)length >= sizeof(body)) {
        return send_json(request, "500 Internal Server Error", "{\"ok\":false,\"error\":\"response_unavailable\"}");
    }
    return send_json(request, "200 OK", body);
}

static esp_err_t start_online_check(httpd_req_t *request, bool madrid)
{
    if (!management_request_is_local(request)) {
        return send_json(request, "403 Forbidden", "{\"ok\":false,\"error\":\"unexpected_origin\"}");
    }
    if (request->content_len != 0) {
        return send_json(request, "400 Bad Request", "{\"ok\":false,\"error\":\"invalid_request\"}");
    }
    if (firmware_upload_busy() || firmware_online_busy()) {
        return send_json(request, "409 Conflict", "{\"ok\":false,\"error\":\"online_ota_busy\"}");
    }
    station_uplink_status_t station = station_uplink_status();
    if (!station.associated || !station.ip.addr) {
        return send_json(request, "503 Service Unavailable", "{\"ok\":false,\"error\":\"wifi_not_connected\"}");
    }
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t state;
    if (running != NULL && esp_ota_get_state_partition(running, &state) == ESP_OK &&
        state == ESP_OTA_IMG_PENDING_VERIFY) {
        return send_json(request, "409 Conflict", "{\"ok\":false,\"error\":\"pending_boot_verification\"}");
    }
    if (!valid_https_origin(configured_origin())) {
        return send_json(request, "503 Service Unavailable",
                         madrid ? "{\"ok\":false,\"error\":\"madrid_not_configured\"}"
                                : "{\"ok\":false,\"error\":\"p4_manifest_unavailable\"}");
    }

    taskENTER_CRITICAL(&state_lock);
    ota_state.busy = true;
    ota_state.installing = false;
    ota_state.madrid_mode = madrid;
    snprintf(ota_state.state, sizeof(ota_state.state), "checking");
    ota_state.error[0] = '\0';
    taskEXIT_CRITICAL(&state_lock);

    online_job_t job = madrid ? JOB_CHECK_MADRID : JOB_CHECK_P4;
    if (xTaskCreate(online_ota_worker, "online_ota", 8192, (void *)(uintptr_t)job, 4, &worker_handle) != pdPASS) {
        set_state_error("error", "task_create");
        return send_json(request, "503 Service Unavailable", "{\"ok\":false,\"error\":\"online_ota_busy\"}");
    }
    return send_json(request, "202 Accepted", "{\"ok\":true,\"state\":\"checking\"}");
}

esp_err_t firmware_online_check_handler(httpd_req_t *request)
{
    return start_online_check(request, false);
}

esp_err_t firmware_online_madrid_handler(httpd_req_t *request)
{
    return start_online_check(request, true);
}

esp_err_t firmware_online_install_handler(httpd_req_t *request)
{
    if (!management_request_is_local(request)) {
        return send_json(request, "403 Forbidden", "{\"ok\":false,\"error\":\"unexpected_origin\"}");
    }
    if (firmware_upload_busy() || firmware_online_busy()) {
        return send_json(request, "409 Conflict", "{\"ok\":false,\"error\":\"online_ota_busy\"}");
    }
    if (!valid_https_origin(configured_origin())) {
        return send_json(request, "503 Service Unavailable", "{\"ok\":false,\"error\":\"p4_manifest_unavailable\"}");
    }

    online_ota_state_t snap;
    taskENTER_CRITICAL(&state_lock);
    snap = ota_state;
    taskEXIT_CRITICAL(&state_lock);

    if (!snap.latest_valid || strcmp(snap.state, "available") != 0) {
        return send_json(request, "409 Conflict", "{\"ok\":false,\"error\":\"update_check_required\"}");
    }
    const char *rel = firmware_release_relation(snap.latest_version, REBUILT_FIRMWARE_VERSION, "different_build");
    if (strcmp(rel, "newer") != 0 && strcmp(rel, "different_build") != 0) {
        return send_json(request, "409 Conflict", "{\"ok\":false,\"error\":\"already_current\"}");
    }

    taskENTER_CRITICAL(&state_lock);
    ota_state.busy = true;
    ota_state.installing = true;
    ota_state.bytes_downloaded = 0;
    snprintf(ota_state.state, sizeof(ota_state.state), "preparing");
    ota_state.error[0] = '\0';
    taskEXIT_CRITICAL(&state_lock);

    if (xTaskCreate(online_ota_worker, "online_ota", 8192, (void *)(uintptr_t)JOB_INSTALL_P4, 4, &worker_handle) != pdPASS) {
        set_state_error("error", "task_create");
        return send_json(request, "503 Service Unavailable", "{\"ok\":false,\"error\":\"online_ota_busy\"}");
    }
    return send_json(request, "202 Accepted", "{\"ok\":true,\"state\":\"preparing\"}");
}
