#pragma once

#include "esp_http_server.h"

void management_factory_reset_init(void);
esp_err_t management_factory_reset_status(httpd_req_t *request);
esp_err_t management_factory_reset_submit(httpd_req_t *request);
