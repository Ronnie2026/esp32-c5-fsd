#pragma once

#include "esp_http_server.h"

esp_err_t management_onboarding_status(httpd_req_t *request);
esp_err_t management_onboarding_complete(httpd_req_t *request);
esp_err_t management_onboarding_clear(void);
