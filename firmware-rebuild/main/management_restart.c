#include "management_restart.h"

#include <stdio.h>
#include "board_boot.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "firmware_upload.h"
#include "management_network.h"
#include "station_uplink.h"
#include "wifi_scan.h"

static bool restart_pending;

static void restart_device(void *context)
{
    (void)context;
    esp_restart();
}

static esp_err_t restart_conflict(httpd_req_t *request, const char *body)
{
    esp_err_t error = httpd_resp_set_status(request, "409 Conflict");
    if (error == ESP_OK) error = httpd_resp_set_type(request, "application/json");
    return error == ESP_OK ? httpd_resp_sendstr(request, body) : error;
}

esp_err_t management_restart_handler(httpd_req_t *request)
{
    if (!management_request_is_local(request)) {
        return httpd_resp_send_err(request, HTTPD_403_FORBIDDEN, "Unexpected origin");
    }
    if (request->content_len != 0) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Expected an empty request");
    }
    if (restart_pending) {
        return restart_conflict(request, "{\"ok\":false,\"error\":\"reboot_busy\"}");
    }
    if (firmware_upload_busy()) {
        return restart_conflict(request, "{\"ok\":false,\"error\":\"ota_busy\"}");
    }
    if (management_network_ap_update_pending() || station_uplink_status().apply_pending || wifi_scan_active()) {
        return restart_conflict(request, "{\"ok\":false,\"error\":\"network_busy\"}");
    }

    char body[92];
    int length = snprintf(body, sizeof(body),
        "{\"ok\":true,\"rebooting\":true,\"bootSessionId\":\"%s\"}", board_boot_session_id());
    if (length < 0 || (size_t)length >= sizeof(body)) {
        return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "Restart response unavailable");
    }
    esp_err_t error = httpd_resp_set_type(request, "application/json");
    if (error != ESP_OK) {
        return error;
    }
    error = management_restart_schedule();
    if (error != ESP_OK) {
        return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "Cannot schedule restart");
    }
    return httpd_resp_send(request, body, length);
}

esp_err_t management_restart_schedule(void)
{
    if (restart_pending) return ESP_ERR_INVALID_STATE;
    esp_timer_handle_t timer = NULL;
    const esp_timer_create_args_t args = {.callback = restart_device, .name = "mgmt_restart"};
    esp_err_t error = esp_timer_create(&args, &timer);
    if (error == ESP_OK) {
        error = esp_timer_start_once(timer, 1500000);
        if (error != ESP_OK) esp_timer_delete(timer);
    }
    if (error != ESP_OK) {
        return error;
    }
    restart_pending = true;
    firmware_upload_mark_rebooting();
    return ESP_OK;
}
