#pragma once

#include "esp_http_server.h"

esp_err_t firmware_online_status_handler(httpd_req_t *request);
esp_err_t firmware_online_check_handler(httpd_req_t *request);
