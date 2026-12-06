#include "management_factory_reset.h"

#include <stdio.h>
#include <string.h>
#include "board_boot.h"
#include "esp_mac.h"
#include "esp_ota_ops.h"
#include "esp_random.h"
#include "firmware_online_status.h"
#include "firmware_upload.h"
#include "management_network.h"
#include "management_onboarding.h"
#include "management_restart.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "station_uplink.h"
#include "wifi_scan.h"

enum { RESET_IDLE, RESET_PENDING, RESET_COMPLETED, RESET_FAILED };
#define REQUEST_PREFIX "factory-reset-"
enum { REQUEST_CAPACITY = sizeof(REQUEST_PREFIX) + 16 };

static struct {
    uint8_t phase;
    char requested_boot[17];
} record;
static bool available;
static char device_id[13];
static char token[33];

static esp_err_t store_record(void)
{
    nvs_handle_t settings;
    esp_err_t error = nvs_open("p4_reset", NVS_READWRITE, &settings);
    if (error != ESP_OK) return error;
    error = nvs_set_blob(settings, "request_v1", &record, sizeof(record));
    if (error == ESP_OK) error = nvs_commit(settings);
    nvs_close(settings);
    return error;
}

static bool record_is_valid(void)
{
    if (record.phase < RESET_PENDING || record.phase > RESET_FAILED ||
        record.requested_boot[16] != '\0') return false;
    return strspn(record.requested_boot, "0123456789abcdef") == 16;
}

static esp_err_t clear_nvs_namespace(const char *ns)
{
    nvs_handle_t settings;
    esp_err_t error = nvs_open(ns, NVS_READWRITE, &settings);
    if (error == ESP_ERR_NVS_NOT_FOUND) return ESP_OK;
    if (error != ESP_OK) return error;
    error = nvs_erase_all(settings);
    if (error == ESP_OK) error = nvs_commit(settings);
    nvs_close(settings);
    return error;
}

void management_factory_reset_init(void)
{
    uint8_t mac[6];
    if (esp_efuse_mac_get_default(mac) != ESP_OK || nvs_flash_init() != ESP_OK) return;
    for (size_t i = 0; i < sizeof(mac); ++i) snprintf(device_id + i * 2, 3, "%02x", (unsigned)mac[i]);

    nvs_handle_t settings;
    esp_err_t error = nvs_open("p4_reset", NVS_READONLY, &settings);
    if (error == ESP_OK) {
        size_t length = sizeof(record);
        error = nvs_get_blob(settings, "request_v1", &record, &length);
        nvs_close(settings);
        if (error == ESP_OK && (length != sizeof(record) || !record_is_valid())) return;
    }
    if (error != ESP_OK && error != ESP_ERR_NVS_NOT_FOUND) return;

    if (record.phase == RESET_PENDING && strcmp(record.requested_boot, board_boot_session_id()) != 0) {
        esp_err_t onboard_err = management_onboarding_clear();
        esp_err_t mgmt_err = clear_nvs_namespace("p4_mgmt");
        record.phase = (onboard_err == ESP_OK && mgmt_err == ESP_OK) ? RESET_COMPLETED : RESET_FAILED;
        if (store_record() != ESP_OK) record.phase = RESET_FAILED;
    }
    available = true;
}

static esp_err_t send_json(httpd_req_t *request, const char *status, const char *body)
{
    esp_err_t error = httpd_resp_set_status(request, status);
    if (error == ESP_OK) error = httpd_resp_set_type(request, "application/json");
    if (error == ESP_OK) error = httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    return error == ESP_OK ? httpd_resp_sendstr(request, body) : error;
}

static esp_err_t send_unavailable(httpd_req_t *request)
{
    return send_json(request, "503 Service Unavailable", "{\"ok\":false,\"error\":\"storage_unavailable\"}");
}

static void request_id(char output[REQUEST_CAPACITY], const char *boot)
{
    snprintf(output, REQUEST_CAPACITY, REQUEST_PREFIX "%s", boot);
}

esp_err_t management_factory_reset_status(httpd_req_t *request)
{
    if (!available) return send_unavailable(request);
    // The HTTP task generates the token after the management radio has started.
    if (token[0] == '\0') {
        uint8_t random[16];
        esp_fill_random(random, sizeof(random));
        for (size_t i = 0; i < sizeof(random); ++i) snprintf(token + i * 2, 3, "%02x", (unsigned)random[i]);
    }
    static const char *const phases[] = {"idle", "pending_reboot", "completed", "failed"};
    char id[REQUEST_CAPACITY] = "";
    if (record.phase != RESET_IDLE) request_id(id, record.requested_boot);
    char body[280];
    snprintf(body, sizeof(body),
        "{\"ok\":true,\"device_id\":\"%s\",\"boot_id\":\"%s\",\"token\":\"%s\","
        "\"phase\":\"%s\",\"request_id\":\"%s\",\"error\":\"%s\",\"scope\":\"device_settings\"}",
        device_id, board_boot_session_id(), token, phases[record.phase], id,
        record.phase == RESET_FAILED ? "persistence_failed" : "");
    return send_json(request, "200 OK", body);
}

static bool authorized(httpd_req_t *request)
{
    char supplied[sizeof(token)] = {0};
    if (!management_request_is_local(request) || token[0] == '\0' ||
        httpd_req_get_hdr_value_len(request, "X-T2CAN-OTA-Token") != sizeof(token) - 1 ||
        httpd_req_get_hdr_value_str(request, "X-T2CAN-OTA-Token", supplied, sizeof(supplied)) != ESP_OK) {
        return false;
    }
    unsigned difference = 0;
    for (size_t i = 0; i < sizeof(token) - 1; ++i) difference |= (unsigned char)(token[i] ^ supplied[i]);
    return difference == 0;
}

static bool confirmed(httpd_req_t *request)
{
    char type[76], body[112];
    static const char mime[] = "application/x-www-form-urlencoded";
    size_t type_length = sizeof(mime) - 1;
    if (httpd_req_get_hdr_value_str(request, "Content-Type", type, sizeof(type)) != ESP_OK ||
        strncmp(type, mime, type_length) != 0 || (type[type_length] != '\0' && type[type_length] != ';') ||
        request->content_len == 0 || request->content_len >= sizeof(body)) return false;
    size_t received = 0;
    while (received < request->content_len) {
        int bytes = httpd_req_recv(request, body + received, request->content_len - received);
        if (bytes <= 0) return false;
        received += bytes;
    }
    if (memchr(body, '\0', received) != NULL) return false;
    body[received] = '\0';
    char confirmation[14], typed_id[sizeof(device_id)], id[REQUEST_CAPACITY], expected[REQUEST_CAPACITY];
    request_id(expected, board_boot_session_id());
    return httpd_query_key_value(body, "confirmation", confirmation, sizeof(confirmation)) == ESP_OK &&
        strcmp(confirmation, "factory_reset") == 0 &&
        httpd_query_key_value(body, "device_id", typed_id, sizeof(typed_id)) == ESP_OK && strcmp(typed_id, device_id) == 0 &&
        httpd_query_key_value(body, "request_id", id, sizeof(id)) == ESP_OK && strcmp(id, expected) == 0;
}

esp_err_t management_factory_reset_submit(httpd_req_t *request)
{
    if (!available) return send_unavailable(request);
    if (!authorized(request)) {
        return send_json(request, "403 Forbidden", "{\"ok\":false,\"error\":\"reset_authorization_required\"}");
    }
    if (!confirmed(request)) {
        return send_json(request, "400 Bad Request", "{\"ok\":false,\"error\":\"factory_reset_confirmation_required\"}");
    }
    if (record.phase == RESET_PENDING) return management_factory_reset_status(request);

    esp_ota_img_states_t state;
    const esp_partition_t *running = esp_ota_get_running_partition();
    bool pending_verify = running != NULL && esp_ota_get_state_partition(running, &state) == ESP_OK &&
                          state == ESP_OTA_IMG_PENDING_VERIFY;
    if (pending_verify || firmware_upload_busy() || firmware_online_busy() ||
        management_network_ap_update_pending() || station_uplink_status().apply_pending || wifi_scan_active()) {
        return send_json(request, "409 Conflict", "{\"ok\":false,\"error\":\"device_busy\"}");
    }
    record.phase = RESET_PENDING;
    snprintf(record.requested_boot, sizeof(record.requested_boot), "%s", board_boot_session_id());
    if (store_record() != ESP_OK) {
        record.phase = RESET_FAILED;
        return send_json(request, "500 Internal Server Error", "{\"ok\":false,\"error\":\"persistence_failed\"}");
    }

    bool scheduled = management_restart_schedule() == ESP_OK;
    char body[112];
    snprintf(body, sizeof(body),
        "{\"ok\":true,\"phase\":\"pending_reboot\",\"request_id\":\"" REQUEST_PREFIX "%s\",\"restartRequired\":%s}",
        record.requested_boot, scheduled ? "false" : "true");
    return send_json(request, "200 OK", body);
}
