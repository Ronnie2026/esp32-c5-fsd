#ifndef FIRMWARE_SLOTS_H
#define FIRMWARE_SLOTS_H

#include "esp_http_server.h"

esp_err_t firmware_ota_status_handler(httpd_req_t *request);
esp_err_t firmware_ota_slot_handler(httpd_req_t *request);
esp_err_t firmware_ota_switch_handler(httpd_req_t *request);

#endif
