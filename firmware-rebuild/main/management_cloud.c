#include "management_cloud.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "board_boot.h"
#include "can_bus.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "firmware_online_status.h"
#include "firmware_upload.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "management_auth.h"
#include "management_network.h"
#include "nvs.h"
#include "station_uplink.h"

#define TAG "mgmt_cloud"
#define CLOUD_NVS_NS "p4_cloud"

typedef struct {
    bool cloud_enabled;
    bool developer_enabled;
    bool dnd_seat_alert;
    uint32_t fsd_clear_count;
    uint32_t fsd_subtotal_reset_count;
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

void management_cloud_init(void)
{
    nvs_handle_t h;
    if (nvs_open(CLOUD_NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        uint8_t v = 0;
        if (nvs_get_u8(h, "cloud_en", &v) == ESP_OK) cstate.cloud_enabled = (v != 0);
        if (nvs_get_u8(h, "dev_en", &v) == ESP_OK) cstate.developer_enabled = (v != 0);
        if (nvs_get_u8(h, "dnd_seat", &v) == ESP_OK) cstate.dnd_seat_alert = (v != 0);
        nvs_close(h);
    }
    ESP_LOGI(TAG, "Cloud/Mgmt state initialized");
}

esp_err_t management_status_handler(httpd_req_t *request)
{
    (void)request;
    station_uplink_status_t sta = station_uplink_status();
    bool ap_up = management_network_ap_is_running();
    bool sta_online = sta.associated && sta.ip.addr != 0;
    bool busy = firmware_upload_busy() || firmware_online_busy();

    char body[256];
    snprintf(body, sizeof(body),
             "{\"ok\":true,\"apRunning\":%s,\"staOnline\":%s,\"otaBusy\":%s,"
             "\"canTxAllowed\":%s,\"bootSessionId\":\"%s\",\"uptimeSec\":%llu}",
             ap_up ? "true" : "false", sta_online ? "true" : "false",
             busy ? "true" : "false", can_bus_tx_allowed() ? "true" : "false",
             board_boot_session_id(), (unsigned long long)(esp_timer_get_time() / 1000000));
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
    taskENTER_CRITICAL(&cloud_lock);
    uint32_t cnt = ++cstate.fsd_clear_count;
    taskEXIT_CRITICAL(&cloud_lock);

    char body[96];
    snprintf(body, sizeof(body), "{\"ok\":true,\"cleared\":true,\"count\":%lu}", (unsigned long)cnt);
    return send_json(request, "200 OK", body);
}

esp_err_t fsd_records_subtotal_reset_handler(httpd_req_t *request)
{
    if (!check_post_auth(request)) return ESP_OK;
    taskENTER_CRITICAL(&cloud_lock);
    uint32_t cnt = ++cstate.fsd_subtotal_reset_count;
    taskEXIT_CRITICAL(&cloud_lock);

    char body[96];
    snprintf(body, sizeof(body), "{\"ok\":true,\"subtotalReset\":true,\"count\":%lu}", (unsigned long)cnt);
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
    taskEXIT_CRITICAL(&cloud_lock);

    char body[192];
    snprintf(body, sizeof(body),
             "{\"ok\":true,\"enabled\":%s,\"developer\":%s,\"configured\":false,"
             "\"staOnline\":%s,\"state\":\"%s\"}",
             en ? "true" : "false", dev ? "true" : "false",
             sta_online ? "true" : "false", en ? "unconfigured" : "disabled");
    return send_json(request, "200 OK", body);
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

esp_err_t cloud_test_handler(httpd_req_t *request)
{
    if (!check_post_auth(request)) return ESP_OK;
    return send_json(request, "503 Service Unavailable", "{\"ok\":false,\"error\":\"cloud_unconfigured\"}");
}

esp_err_t cloud_upload_handler(httpd_req_t *request)
{
    if (!check_post_auth(request)) return ESP_OK;
    return send_json(request, "503 Service Unavailable", "{\"ok\":false,\"error\":\"cloud_unconfigured\"}");
}

esp_err_t cloud_settings_restore_handler(httpd_req_t *request)
{
    if (!check_post_auth(request)) return ESP_OK;
    return send_json(request, "503 Service Unavailable", "{\"ok\":false,\"error\":\"cloud_unconfigured\"}");
}
