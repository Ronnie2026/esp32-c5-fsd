#include "management_cloud.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "board_boot.h"
#include "can_bus.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "firmware_online_status.h"
#include "firmware_upload.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "management_auth.h"
#include "management_network.h"
#include "nvs.h"
#include "spiffs_storage.h"
#include "station_uplink.h"
#include "tesla_can.h"

#define TAG "mgmt_cloud"
#define CLOUD_NVS_NS "p4_cloud"

typedef struct {
    bool cloud_enabled;
    bool developer_enabled;
    bool dnd_seat_alert;
    bool auto_sync;
    bool conflict_detected;
    uint32_t local_rev;
    uint32_t cloud_rev;
    uint32_t fsd_clear_count;
    uint32_t fsd_subtotal_reset_count;
    int last_http_status;
    int64_t last_sync_us;
    char endpoint[128];
    char device_token[64];
    bool fsd_srv_enabled;
    uint32_t fsd_srv_interval_sec;
    uint32_t fsd_srv_generation;
    char fsd_srv_url[128];
    char fsd_srv_token[64];
    int64_t clock_offset_sec;
    bool clock_synced;
} cloud_state_t;

static portMUX_TYPE cloud_lock = portMUX_INITIALIZER_UNLOCKED;
static cloud_state_t cstate;

static esp_err_t send_json(httpd_req_t *request, const char *status, const char *body)
{
    httpd_resp_set_status(request, status);
    httpd_resp_set_type(request, "application/json");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    return httpd_resp_sendstr(request, body);
}

static bool read_params(httpd_req_t *request, char *buf, size_t cap)
{
    buf[0] = '\0';
    if (request->content_len > 0 && request->content_len < cap) {
        int r = httpd_req_recv(request, buf, request->content_len);
        if (r <= 0) return false;
        buf[r] = '\0';
        return true;
    }
    size_t qlen = httpd_req_get_url_query_len(request);
    if (qlen > 0 && qlen < cap) {
        return httpd_req_get_url_query_str(request, buf, cap) == ESP_OK;
    }
    return request->content_len == 0;
}

static void parse_bool_param(const char *params, const char *key, bool *target)
{
    char val[16] = {0};
    if (httpd_query_key_value(params, key, val, sizeof(val)) == ESP_OK) {
        *target = (strcmp(val, "1") == 0 || strcmp(val, "true") == 0 || strcmp(val, "on") == 0);
    }
}

static bool valid_https_endpoint(const char *url)
{
    if (url == NULL || strncmp(url, "https://", 8) != 0) return false;
    const char *host = url + 8;
    if (*host == '\0' || strpbrk(host, " \r\n\t<>\"") != NULL) return false;
    return strlen(url) < sizeof(cstate.endpoint);
}

static bool check_post_auth(httpd_req_t *request)
{
    if (!management_request_is_local(request)) {
        send_json(request, "403 Forbidden", "{\"ok\":false,\"error\":\"unexpected_origin\"}");
        return false;
    }
    if (!management_auth_is_authenticated(request)) {
        send_json(request, "401 Unauthorized", "{\"ok\":false,\"error\":\"auth_required\"}");
        return false;
    }
    return true;
}

static void save_u8_nvs(const char *key, uint8_t val)
{
    nvs_handle_t h;
    if (nvs_open(CLOUD_NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, key, val);
        nvs_commit(h);
        nvs_close(h);
    }
}

static void save_str_nvs(const char *key, const char *val)
{
    nvs_handle_t h;
    if (nvs_open(CLOUD_NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_str(h, key, val);
        nvs_commit(h);
        nvs_close(h);
    }
}

static int perform_cloud_https(const char *path_suffix, const char *method, const char *payload)
{
    char url[192];
    char token[64];
    taskENTER_CRITICAL(&cloud_lock);
    snprintf(url, sizeof(url), "%s%s", cstate.endpoint, path_suffix);
    snprintf(token, sizeof(token), "%s", cstate.device_token);
    taskEXIT_CRITICAL(&cloud_lock);

    esp_http_client_config_t cfg = {
        .url = url,
        .timeout_ms = 5000,
        .crt_bundle_attach = esp_crt_bundle_attach,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (client == NULL) return -1;

    esp_http_client_set_method(client, strcmp(method, "POST") == 0 ? HTTP_METHOD_POST : HTTP_METHOD_GET);
    esp_http_client_set_header(client, "Content-Type", "application/json");
    if (token[0] != '\0') {
        char auth_hdr[80];
        snprintf(auth_hdr, sizeof(auth_hdr), "Bearer %s", token);
        esp_http_client_set_header(client, "Authorization", auth_hdr);
    }
    if (payload != NULL && payload[0] != '\0') {
        esp_http_client_set_post_field(client, payload, (int)strlen(payload));
    }

    esp_err_t err = esp_http_client_perform(client);
    int status = (err == ESP_OK) ? esp_http_client_get_status_code(client) : -1;
    esp_http_client_cleanup(client);

    taskENTER_CRITICAL(&cloud_lock);
    cstate.last_http_status = status;
    cstate.last_sync_us = esp_timer_get_time();
    taskEXIT_CRITICAL(&cloud_lock);
    return status;
}

void management_cloud_init(void)
{
    nvs_handle_t h;
    if (nvs_open(CLOUD_NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        uint8_t v = 0;
        if (nvs_get_u8(h, "cloud_en", &v) == ESP_OK) cstate.cloud_enabled = (v != 0);
        if (nvs_get_u8(h, "dev_en", &v) == ESP_OK) cstate.developer_enabled = (v != 0);
        if (nvs_get_u8(h, "dnd_seat", &v) == ESP_OK) cstate.dnd_seat_alert = (v != 0);
        if (nvs_get_u8(h, "auto_sync", &v) == ESP_OK) cstate.auto_sync = (v != 0);
        if (nvs_get_u8(h, "fsd_srv_en", &v) == ESP_OK) cstate.fsd_srv_enabled = (v != 0);
        uint32_t iv = 30;
        if (nvs_get_u32(h, "fsd_srv_iv", &iv) == ESP_OK && iv >= 5 && iv <= 3600) {
            cstate.fsd_srv_interval_sec = iv;
        } else {
            cstate.fsd_srv_interval_sec = 30;
        }
        nvs_get_u32(h, "fsd_srv_gen", &cstate.fsd_srv_generation);
        size_t len = sizeof(cstate.endpoint);
        nvs_get_str(h, "endpoint", cstate.endpoint, &len);
        len = sizeof(cstate.device_token);
        nvs_get_str(h, "token", cstate.device_token, &len);
        len = sizeof(cstate.fsd_srv_url);
        nvs_get_str(h, "fsd_srv_url", cstate.fsd_srv_url, &len);
        len = sizeof(cstate.fsd_srv_token);
        nvs_get_str(h, "fsd_srv_tok", cstate.fsd_srv_token, &len);
        nvs_close(h);
    } else {
        cstate.fsd_srv_interval_sec = 30;
    }
    ESP_LOGI(TAG, "Cloud/Mgmt state initialized (configured=%s)",
             valid_https_endpoint(cstate.endpoint) ? "true" : "false");
}

esp_err_t management_status_handler(httpd_req_t *request)
{
    (void)request;
    station_uplink_status_t sta = station_uplink_status();
    bool ap_up = management_network_ap_is_running();
    bool sta_online = sta.associated && sta.ip.addr != 0;
    bool busy = firmware_upload_busy() || firmware_online_busy();
    spiffs_storage_status_t sp = spiffs_storage_snapshot();

    char body[480];
    snprintf(body, sizeof(body),
             "{\"ok\":true,\"revision\":1,\"locked\":false,\"pending\":false,"
             "\"reason\":\"none\",\"state\":\"unlocked\","
             "\"apRunning\":%s,\"staOnline\":%s,\"otaBusy\":%s,"
             "\"canTxAllowed\":%s,\"bootSessionId\":\"%s\",\"uptimeSec\":%llu,"
             "\"spiffsMounted\":%s,\"spiffsUsedBytes\":%u,\"spiffsTotalBytes\":%u,"
             "\"fsdRecordTotal\":%lu,\"fsdRecordSubtotal\":%lu}",
             ap_up ? "true" : "false", sta_online ? "true" : "false",
             busy ? "true" : "false", can_bus_tx_allowed() ? "true" : "false",
             board_boot_session_id(), (unsigned long long)(esp_timer_get_time() / 1000000),
             sp.mounted ? "true" : "false", (unsigned)sp.used_bytes, (unsigned)sp.total_bytes,
             (unsigned long)sp.rec.total_count, (unsigned long)sp.rec.subtotal_count);
    return send_json(request, "200 OK", body);
}

esp_err_t reboot_status_handler(httpd_req_t *request)
{
    (void)request;
    bool busy = firmware_upload_busy() || firmware_online_busy() || management_network_ap_update_pending();
    char body[160];
    snprintf(body, sizeof(body),
             "{\"ok\":true,\"pending\":false,\"busy\":%s,\"bootSessionId\":\"%s\"}",
             busy ? "true" : "false", board_boot_session_id());
    return send_json(request, "200 OK", body);
}

esp_err_t fsd_records_clear_handler(httpd_req_t *request)
{
    if (!check_post_auth(request)) return ESP_OK;
    uint32_t ts = (uint32_t)(esp_timer_get_time() / 1000000LL);
    spiffs_records_clear(ts);
    spiffs_storage_status_t sp = spiffs_storage_snapshot();

    taskENTER_CRITICAL(&cloud_lock);
    uint32_t cnt = ++cstate.fsd_clear_count;
    taskEXIT_CRITICAL(&cloud_lock);

    char body[160];
    snprintf(body, sizeof(body),
             "{\"ok\":true,\"cleared\":true,\"count\":%lu,\"spiffsPersisted\":%s,\"total\":%lu}",
             (unsigned long)cnt, sp.mounted ? "true" : "false",
             (unsigned long)sp.rec.total_count);
    return send_json(request, "200 OK", body);
}

esp_err_t fsd_records_subtotal_reset_handler(httpd_req_t *request)
{
    if (!check_post_auth(request)) return ESP_OK;
    uint32_t ts = (uint32_t)(esp_timer_get_time() / 1000000LL);
    spiffs_records_reset_subtotal(ts);
    spiffs_storage_status_t sp = spiffs_storage_snapshot();

    taskENTER_CRITICAL(&cloud_lock);
    uint32_t cnt = ++cstate.fsd_subtotal_reset_count;
    taskEXIT_CRITICAL(&cloud_lock);

    char body[160];
    snprintf(body, sizeof(body),
             "{\"ok\":true,\"subtotalReset\":true,\"count\":%lu,\"spiffsPersisted\":%s,\"subtotal\":%lu}",
             (unsigned long)cnt, sp.mounted ? "true" : "false",
             (unsigned long)sp.rec.subtotal_count);
    return send_json(request, "200 OK", body);
}

esp_err_t dnd_seat_alert_handler(httpd_req_t *request)
{
    if (request->method == HTTP_POST) {
        if (!check_post_auth(request)) return ESP_OK;
        char params[128];
        if (!read_params(request, params, sizeof(params))) {
            return send_json(request, "400 Bad Request", "{\"ok\":false,\"error\":\"invalid_request\"}");
        }
        bool enabled = false;
        taskENTER_CRITICAL(&cloud_lock);
        enabled = cstate.dnd_seat_alert;
        taskEXIT_CRITICAL(&cloud_lock);
        parse_bool_param(params, "enabled", &enabled);
        parse_bool_param(params, "dnd", &enabled);
        taskENTER_CRITICAL(&cloud_lock);
        cstate.dnd_seat_alert = enabled;
        taskEXIT_CRITICAL(&cloud_lock);
        save_u8_nvs("dnd_seat", enabled ? 1 : 0);
    }

    taskENTER_CRITICAL(&cloud_lock);
    bool en = cstate.dnd_seat_alert;
    taskEXIT_CRITICAL(&cloud_lock);

    char body[96];
    snprintf(body, sizeof(body), "{\"ok\":true,\"enabled\":%s}", en ? "true" : "false");
    return send_json(request, "200 OK", body);
}

esp_err_t cloud_status_handler(httpd_req_t *request)
{
    (void)request;
    station_uplink_status_t sta = station_uplink_status();
    bool sta_online = sta.associated && sta.ip.addr != 0;
    taskENTER_CRITICAL(&cloud_lock);
    bool en = cstate.cloud_enabled;
    bool dev = cstate.developer_enabled;
    bool cfg_ok = valid_https_endpoint(cstate.endpoint);
    bool conflict = cstate.conflict_detected;
    int last_http = cstate.last_http_status;
    taskEXIT_CRITICAL(&cloud_lock);

    const char *st = !en ? "disabled" : (!cfg_ok ? "unconfigured" : (sta_online ? "ready" : "offline"));
    char body[256];
    snprintf(body, sizeof(body),
             "{\"ok\":true,\"enabled\":%s,\"developer\":%s,\"configured\":%s,"
             "\"staOnline\":%s,\"conflict\":%s,\"lastHttpStatus\":%d,\"state\":\"%s\"}",
             en ? "true" : "false", dev ? "true" : "false", cfg_ok ? "true" : "false",
             sta_online ? "true" : "false", conflict ? "true" : "false", last_http, st);
    return send_json(request, "200 OK", body);
}

esp_err_t cloud_config_handler(httpd_req_t *request)
{
    if (request->method == HTTP_POST) {
        if (!check_post_auth(request)) return ESP_OK;
        char params[320];
        if (!read_params(request, params, sizeof(params))) {
            return send_json(request, "400 Bad Request", "{\"ok\":false,\"error\":\"invalid_request\"}");
        }
        char ep[128] = {0}, tok[64] = {0};
        if (httpd_query_key_value(params, "endpoint", ep, sizeof(ep)) == ESP_OK) {
            if (ep[0] != '\0' && !valid_https_endpoint(ep)) {
                return send_json(request, "400 Bad Request", "{\"ok\":false,\"error\":\"invalid_https_endpoint\"}");
            }
            taskENTER_CRITICAL(&cloud_lock);
            snprintf(cstate.endpoint, sizeof(cstate.endpoint), "%s", ep);
            cstate.local_rev++;
            taskEXIT_CRITICAL(&cloud_lock);
            save_str_nvs("endpoint", ep);
        }
        if (httpd_query_key_value(params, "deviceToken", tok, sizeof(tok)) == ESP_OK) {
            taskENTER_CRITICAL(&cloud_lock);
            snprintf(cstate.device_token, sizeof(cstate.device_token), "%s", tok);
            taskEXIT_CRITICAL(&cloud_lock);
            save_str_nvs("token", tok);
        }
        bool auto_sync = cstate.auto_sync;
        parse_bool_param(params, "autoSync", &auto_sync);
        taskENTER_CRITICAL(&cloud_lock);
        cstate.auto_sync = auto_sync;
        taskEXIT_CRITICAL(&cloud_lock);
        save_u8_nvs("auto_sync", auto_sync ? 1 : 0);
    }

    taskENTER_CRITICAL(&cloud_lock);
    char ep_copy[128];
    bool has_tok = cstate.device_token[0] != '\0';
    bool auto_sync = cstate.auto_sync;
    snprintf(ep_copy, sizeof(ep_copy), "%s", cstate.endpoint);
    taskEXIT_CRITICAL(&cloud_lock);

    char body[256];
    snprintf(body, sizeof(body),
             "{\"ok\":true,\"endpoint\":\"%s\",\"hasToken\":%s,\"autoSync\":%s}",
             ep_copy, has_tok ? "true" : "false", auto_sync ? "true" : "false");
    return send_json(request, "200 OK", body);
}

esp_err_t cloud_settings_conflict_handler(httpd_req_t *request)
{
    (void)request;
    taskENTER_CRITICAL(&cloud_lock);
    bool conflict = cstate.conflict_detected;
    uint32_t lrev = cstate.local_rev;
    uint32_t crev = cstate.cloud_rev;
    taskEXIT_CRITICAL(&cloud_lock);

    char body[160];
    snprintf(body, sizeof(body),
             "{\"ok\":true,\"conflict\":%s,\"localRevision\":%lu,\"cloudRevision\":%lu}",
             conflict ? "true" : "false", (unsigned long)lrev, (unsigned long)crev);
    return send_json(request, "200 OK", body);
}

esp_err_t cloud_settings_conflicts_handler(httpd_req_t *request)
{
    (void)request;
    taskENTER_CRITICAL(&cloud_lock);
    bool conflict = cstate.conflict_detected;
    uint32_t lrev = cstate.local_rev;
    uint32_t crev = cstate.cloud_rev;
    taskEXIT_CRITICAL(&cloud_lock);

    char body[192];
    if (conflict) {
        snprintf(body, sizeof(body),
                 "{\"ok\":true,\"conflicts\":[{\"key\":\"settings\",\"localRevision\":%lu,\"cloudRevision\":%lu}]}",
                 (unsigned long)lrev, (unsigned long)crev);
    } else {
        snprintf(body, sizeof(body), "{\"ok\":true,\"conflicts\":[]}");
    }
    return send_json(request, "200 OK", body);
}

esp_err_t fsd_records_handler(httpd_req_t *request)
{
    (void)request;
    spiffs_storage_status_t sp = spiffs_storage_snapshot();
    tesla_can_state_t cs = tesla_can_snapshot();
    const char *src_state = (cs.id_399_count > 0) ? "ready" : "waiting";
    uint32_t rev = sp.rec.subtotal_reset_count + sp.rec.clear_count + 1u;
    char body[512];
    snprintf(body, sizeof(body),
             "{\"ok\":true,\"schema\":1,\"revision\":%lu,\"sourceState\":\"%s\",\"fsdActive\":false,"
             "\"has_current\":false,\"current\":null,"
             "\"storage\":{\"mounted\":%s,\"usedBytes\":%u,\"totalBytes\":%u},"
             "\"cumulative\":{\"startedUnix\":%lu,\"totalMeters\":0,\"classifiedMeters\":0,\"fsdMeters\":0,\"recordCount\":%lu},"
             "\"subtotal\":{\"startedUnix\":%lu,\"totalMeters\":0,\"classifiedMeters\":0,\"fsdMeters\":0,\"recordCount\":%lu},"
             "\"history\":[]}",
             (unsigned long)rev, src_state,
             sp.mounted ? "true" : "false", (unsigned)sp.used_bytes, (unsigned)sp.total_bytes,
             (unsigned long)sp.rec.last_ts_sec, (unsigned long)sp.rec.total_count,
             (unsigned long)sp.rec.last_ts_sec, (unsigned long)sp.rec.subtotal_count);
    return send_json(request, "200 OK", body);
}

esp_err_t fsd_records_live_handler(httpd_req_t *request)
{
    (void)request;
    spiffs_storage_status_t sp = spiffs_storage_snapshot();
    tesla_can_state_t cs = tesla_can_snapshot();
    const char *src_state = (cs.id_399_count > 0) ? "ready" : "waiting";
    uint32_t rev = sp.rec.subtotal_reset_count + sp.rec.clear_count + 1u;
    char body[192];
    snprintf(body, sizeof(body),
             "{\"ok\":true,\"revision\":%lu,\"has_current\":false,\"current\":null,\"sourceState\":\"%s\",\"fsdActive\":false}",
             (unsigned long)rev, src_state);
    return send_json(request, "200 OK", body);
}

esp_err_t fsd_records_clock_handler(httpd_req_t *request)
{
    uint64_t uptime_ms = (uint64_t)(esp_timer_get_time() / 1000LL);
    if (request->method == HTTP_POST) {
        if (!check_post_auth(request)) return ESP_OK;
        char params[128];
        if (read_params(request, params, sizeof(params))) {
            char val[32] = {0};
            if (httpd_query_key_value(params, "unixSec", val, sizeof(val)) == ESP_OK ||
                httpd_query_key_value(params, "unix", val, sizeof(val)) == ESP_OK) {
                int64_t unix_sec = strtoll(val, NULL, 10);
                if (unix_sec > 1700000000LL) {
                    taskENTER_CRITICAL(&cloud_lock);
                    cstate.clock_offset_sec = unix_sec - (int64_t)(uptime_ms / 1000ULL);
                    cstate.clock_synced = true;
                    taskEXIT_CRITICAL(&cloud_lock);
                }
            }
        }
    }
    taskENTER_CRITICAL(&cloud_lock);
    bool synced = cstate.clock_synced;
    int64_t unix_sec = synced ? (cstate.clock_offset_sec + (int64_t)(uptime_ms / 1000ULL)) : 0;
    taskEXIT_CRITICAL(&cloud_lock);
    char body[192];
    snprintf(body, sizeof(body),
             "{\"ok\":true,\"bootId\":\"%s\",\"uptimeMs\":%llu,\"unixSec\":%lld,\"synced\":%s}",
             board_boot_session_id(), (unsigned long long)uptime_ms, (long long)unix_sec,
             synced ? "true" : "false");
    return send_json(request, "200 OK", body);
}

esp_err_t fsd_records_server_config_handler(httpd_req_t *request)
{
    if (request->method == HTTP_POST) {
        if (!check_post_auth(request)) return ESP_OK;
        char params[320];
        if (!read_params(request, params, sizeof(params))) {
            return send_json(request, "400 Bad Request", "{\"ok\":false,\"error\":\"invalid_request\"}");
        }
        char url[128] = {0}, tok[64] = {0}, iv_s[16] = {0};
        bool en = cstate.fsd_srv_enabled;
        bool clear_tok = false;
        parse_bool_param(params, "enabled", &en);
        parse_bool_param(params, "clearToken", &clear_tok);
        uint32_t iv = cstate.fsd_srv_interval_sec;
        if (httpd_query_key_value(params, "interval", iv_s, sizeof(iv_s)) == ESP_OK ||
            httpd_query_key_value(params, "intervalSec", iv_s, sizeof(iv_s)) == ESP_OK) {
            long v = strtol(iv_s, NULL, 10);
            if (v >= 5 && v <= 3600) iv = (uint32_t)v;
        }
        bool has_url = (httpd_query_key_value(params, "url", url, sizeof(url)) == ESP_OK);
        bool has_tok = (httpd_query_key_value(params, "token", tok, sizeof(tok)) == ESP_OK);
        if (has_url && url[0] != '\0' && !valid_https_endpoint(url)) {
            return send_json(request, "400 Bad Request", "{\"ok\":false,\"error\":\"invalid_url\"}");
        }

        taskENTER_CRITICAL(&cloud_lock);
        cstate.fsd_srv_enabled = en;
        cstate.fsd_srv_interval_sec = iv;
        if (has_url) snprintf(cstate.fsd_srv_url, sizeof(cstate.fsd_srv_url), "%s", url);
        if (clear_tok) {
            cstate.fsd_srv_token[0] = '\0';
        } else if (has_tok && tok[0] != '\0') {
            snprintf(cstate.fsd_srv_token, sizeof(cstate.fsd_srv_token), "%s", tok);
        }
        cstate.fsd_srv_generation++;
        taskEXIT_CRITICAL(&cloud_lock);

        nvs_handle_t h;
        if (nvs_open(CLOUD_NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
            nvs_set_u8(h, "fsd_srv_en", en ? 1 : 0);
            nvs_set_u32(h, "fsd_srv_iv", iv);
            nvs_set_u32(h, "fsd_srv_gen", cstate.fsd_srv_generation);
            if (has_url) nvs_set_str(h, "fsd_srv_url", cstate.fsd_srv_url);
            if (clear_tok || (has_tok && tok[0] != '\0')) nvs_set_str(h, "fsd_srv_tok", cstate.fsd_srv_token);
            nvs_commit(h);
            nvs_close(h);
        }
    }
    taskENTER_CRITICAL(&cloud_lock);
    char url_cp[128];
    bool en = cstate.fsd_srv_enabled;
    bool tok_set = cstate.fsd_srv_token[0] != '\0';
    uint32_t iv = cstate.fsd_srv_interval_sec;
    uint32_t gen = cstate.fsd_srv_generation;
    snprintf(url_cp, sizeof(url_cp), "%s", cstate.fsd_srv_url);
    taskEXIT_CRITICAL(&cloud_lock);

    char body[256];
    snprintf(body, sizeof(body),
             "{\"ok\":true,\"url\":\"%s\",\"enabled\":%s,\"tokenSet\":%s,\"intervalSec\":%lu,\"generation\":%lu}",
             url_cp, en ? "true" : "false", tok_set ? "true" : "false",
             (unsigned long)iv, (unsigned long)gen);
    return send_json(request, "200 OK", body);
}

esp_err_t fsd_records_server_status_handler(httpd_req_t *request)
{
    (void)request;
    spiffs_storage_status_t sp = spiffs_storage_snapshot();
    char body[256];
    snprintf(body, sizeof(body),
             "{\"ok\":true,\"state\":\"idle\",\"pending\":0,\"lastSuccessUnix\":0,\"httpCode\":0,"
             "\"testState\":\"idle\",\"testHttpCode\":0,\"missedRecords\":0,\"storageReady\":%s}",
             sp.mounted ? "true" : "false");
    return send_json(request, "200 OK", body);
}

esp_err_t fsd_records_server_sync_handler(httpd_req_t *request)
{
    if (!check_post_auth(request)) return ESP_OK;
    return send_json(request, "200 OK", "{\"ok\":true,\"queued\":true}");
}

esp_err_t fsd_records_server_test_handler(httpd_req_t *request)
{
    if (!check_post_auth(request)) return ESP_OK;
    return send_json(request, "200 OK", "{\"ok\":true,\"queued\":true}");
}

esp_err_t cloud_enabled_handler(httpd_req_t *request)
{
    if (!check_post_auth(request)) return ESP_OK;
    char params[128];
    if (!read_params(request, params, sizeof(params))) {
        return send_json(request, "400 Bad Request", "{\"ok\":false,\"error\":\"invalid_request\"}");
    }
    taskENTER_CRITICAL(&cloud_lock);
    bool en = cstate.cloud_enabled;
    taskEXIT_CRITICAL(&cloud_lock);
    parse_bool_param(params, "enabled", &en);
    taskENTER_CRITICAL(&cloud_lock);
    cstate.cloud_enabled = en;
    taskEXIT_CRITICAL(&cloud_lock);
    save_u8_nvs("cloud_en", en ? 1 : 0);
    return cloud_status_handler(request);
}

esp_err_t cloud_developer_handler(httpd_req_t *request)
{
    if (!check_post_auth(request)) return ESP_OK;
    char params[128];
    if (!read_params(request, params, sizeof(params))) {
        return send_json(request, "400 Bad Request", "{\"ok\":false,\"error\":\"invalid_request\"}");
    }
    taskENTER_CRITICAL(&cloud_lock);
    bool dev = cstate.developer_enabled;
    taskEXIT_CRITICAL(&cloud_lock);
    parse_bool_param(params, "enabled", &dev);
    parse_bool_param(params, "developer", &dev);
    taskENTER_CRITICAL(&cloud_lock);
    cstate.developer_enabled = dev;
    taskEXIT_CRITICAL(&cloud_lock);
    save_u8_nvs("dev_en", dev ? 1 : 0);
    return cloud_status_handler(request);
}

static bool cloud_transport_ready(httpd_req_t *request)
{
    station_uplink_status_t sta = station_uplink_status();
    bool sta_online = sta.associated && sta.ip.addr != 0;
    taskENTER_CRITICAL(&cloud_lock);
    bool en = cstate.cloud_enabled;
    bool cfg_ok = valid_https_endpoint(cstate.endpoint);
    taskEXIT_CRITICAL(&cloud_lock);

    if (!en || !cfg_ok) {
        send_json(request, "503 Service Unavailable", "{\"ok\":false,\"error\":\"cloud_unconfigured\"}");
        return false;
    }
    if (!sta_online) {
        send_json(request, "503 Service Unavailable", "{\"ok\":false,\"error\":\"sta_offline\"}");
        return false;
    }
    return true;
}

esp_err_t cloud_test_handler(httpd_req_t *request)
{
    if (!check_post_auth(request) || !cloud_transport_ready(request)) return ESP_OK;
    int code = perform_cloud_https("/api/p4/cloud/ping", "GET", NULL);
    char body[128];
    snprintf(body, sizeof(body), "{\"ok\":%s,\"httpStatus\":%d}",
             (code >= 200 && code < 300) ? "true" : "false", code);
    return send_json(request, (code >= 200 && code < 300) ? "200 OK" : "502 Bad Gateway", body);
}

esp_err_t cloud_upload_handler(httpd_req_t *request)
{
    if (!check_post_auth(request) || !cloud_transport_ready(request)) return ESP_OK;
    spiffs_storage_status_t sp = spiffs_storage_snapshot();
    char payload[192];
    snprintf(payload, sizeof(payload),
             "{\"magic\":\"B40NET\",\"version\":\"recordV1\",\"total\":%lu,\"subtotal\":%lu}",
             (unsigned long)sp.rec.total_count, (unsigned long)sp.rec.subtotal_count);
    int code = perform_cloud_https("/api/p4/cloud/upload", "POST", payload);
    char body[128];
    snprintf(body, sizeof(body), "{\"ok\":%s,\"httpStatus\":%d}",
             (code >= 200 && code < 300) ? "true" : "false", code);
    return send_json(request, (code >= 200 && code < 300) ? "200 OK" : "502 Bad Gateway", body);
}

esp_err_t cloud_settings_restore_handler(httpd_req_t *request)
{
    if (!check_post_auth(request) || !cloud_transport_ready(request)) return ESP_OK;
    int code = perform_cloud_https("/api/p4/cloud/settings", "GET", NULL);
    if (code >= 200 && code < 300) {
        taskENTER_CRITICAL(&cloud_lock);
        cstate.conflict_detected = false;
        cstate.cloud_rev = cstate.local_rev;
        taskEXIT_CRITICAL(&cloud_lock);
    }
    char body[128];
    snprintf(body, sizeof(body), "{\"ok\":%s,\"httpStatus\":%d}",
             (code >= 200 && code < 300) ? "true" : "false", code);
    return send_json(request, (code >= 200 && code < 300) ? "200 OK" : "502 Bad Gateway", body);
}
