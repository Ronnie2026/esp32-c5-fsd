#ifndef WIFI_SCAN_H
#define WIFI_SCAN_H

#include "esp_http_server.h"
#include <stdbool.h>
#include <stdint.h>

#define WIFI_SSID_JSON_CAPACITY (32 * 6 + 1)

void wifi_escape_ssid(const uint8_t *ssid, char output[WIFI_SSID_JSON_CAPACITY]);
bool wifi_scan_active(void);
esp_err_t wifi_scan_request(httpd_req_t *request);
esp_err_t wifi_scan_send_status(httpd_req_t *request, const char *management_error);

#endif
