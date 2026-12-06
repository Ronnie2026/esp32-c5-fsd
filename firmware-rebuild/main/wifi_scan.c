#include "wifi_scan.h"
#include "json_text.h"

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "station_uplink.h"
#include "management_network.h"

#define SCAN_LIMIT 12

typedef struct {
    uint8_t ssid[33];
    int8_t rssi;
    bool secure;
} scan_network_t;

static atomic_bool scanning;
static portMUX_TYPE results_lock = portMUX_INITIALIZER_UNLOCKED;
static scan_network_t results[SCAN_LIMIT];
static uint16_t result_count;
static esp_err_t scan_error;

bool wifi_scan_active(void)
{
    return atomic_load(&scanning);
}

static void scan_worker(void *context)
{
    wifi_ap_record_t records[SCAN_LIMIT];
    uint16_t count = SCAN_LIMIT;
    esp_err_t error = esp_wifi_scan_start(NULL, true);
    if (error == ESP_OK) {
        error = esp_wifi_scan_get_ap_records(&count, records);
        if (error != ESP_OK) {
            esp_wifi_clear_ap_list();
        }
    }
    portENTER_CRITICAL(&results_lock);
    result_count = error == ESP_OK && count <= SCAN_LIMIT ? count : 0;
    scan_error = error;
    for (uint16_t i = 0; i < result_count; i++) {
        memcpy(results[i].ssid, records[i].ssid, sizeof(results[i].ssid));
        results[i].rssi = records[i].rssi;
        results[i].secure = records[i].authmode != WIFI_AUTH_OPEN;
    }
    portEXIT_CRITICAL(&results_lock);
    atomic_store(&scanning, false);
    vTaskDelete(NULL);
}

static esp_err_t scan_unavailable(httpd_req_t *request, const char *message)
{
    esp_err_t error = httpd_resp_set_status(request, "503 Service Unavailable");
    return error == ESP_OK ? httpd_resp_sendstr(request, message) : error;
}

esp_err_t wifi_scan_request(httpd_req_t *request)
{
    size_t origin_length = httpd_req_get_hdr_value_len(request, "Origin");
    char origin[32];
    if (origin_length != 0 &&
        (origin_length >= sizeof(origin) ||
         httpd_req_get_hdr_value_str(request, "Origin", origin, sizeof(origin)) != ESP_OK ||
         strcmp(origin, "http://100.100.1.1") != 0)) {
        return httpd_resp_send_err(request, HTTPD_403_FORBIDDEN, "Unexpected origin");
    }
    if (request->content_len != 0) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Scan request must be empty");
    }
    wifi_mode_t mode;
    if (esp_wifi_get_mode(&mode) != ESP_OK || mode != WIFI_MODE_APSTA) {
        return scan_unavailable(request, "Scan unavailable");
    }
    station_uplink_status_t station = station_uplink_status();
    if (station.connecting || station.apply_pending || management_network_ap_update_pending() ||
        atomic_exchange(&scanning, true)) {
        return scan_unavailable(request, "Wi-Fi busy");
    }
    if (xTaskCreate(scan_worker, "wifi_scan", 6144, NULL, 3, NULL) != pdPASS) {
        atomic_store(&scanning, false);
        return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "Cannot start scan");
    }
    esp_err_t error = httpd_resp_set_type(request, "application/json");
    return error == ESP_OK ? httpd_resp_sendstr(request, "{\"ok\":true}") : error;
}

esp_err_t wifi_scan_send_status(httpd_req_t *request, const char *management_error)
{
    scan_network_t snapshot[SCAN_LIMIT];
    portENTER_CRITICAL(&results_lock);
    uint16_t count = result_count;
    esp_err_t scan_result = scan_error;
    memcpy(snapshot, results, count * sizeof(snapshot[0]));
    portEXIT_CRITICAL(&results_lock);

    char chunk[272];
    bool active = wifi_scan_active();
    snprintf(chunk, sizeof(chunk), ",\"scanState\":\"%s\",\"error\":\"%s\",\"networks\":[",
             active ? "scanning" : "idle",
             management_error != NULL ? management_error :
                 (active || scan_result == ESP_OK ? "" : "scan_failed"));
    esp_err_t error = httpd_resp_sendstr_chunk(request, chunk);
    for (uint16_t i = 0; error == ESP_OK && i < count; i++) {
        char ssid[JSON_TEXT32_CAPACITY];
        json_escape_text32(snapshot[i].ssid, ssid);
        snprintf(chunk, sizeof(chunk), "%s{\"ssid\":\"%s\",\"rssi\":%d,\"secure\":%s}",
                 i == 0 ? "" : ",", ssid, snapshot[i].rssi,
                 snapshot[i].secure ? "true" : "false");
        error = httpd_resp_sendstr_chunk(request, chunk);
    }
    if (error == ESP_OK) {
        error = httpd_resp_sendstr_chunk(request, "]}");
    }
    return error == ESP_OK ? httpd_resp_send_chunk(request, NULL, 0) : error;
}
