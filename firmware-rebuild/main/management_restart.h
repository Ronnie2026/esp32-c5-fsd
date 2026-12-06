#pragma once

#include "esp_http_server.h"

esp_err_t management_restart_handler(httpd_req_t *request);
esp_err_t management_restart_schedule(void);
