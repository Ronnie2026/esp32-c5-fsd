#pragma once

#include <stdbool.h>

#include "esp_http_server.h"

bool board_tasks_requested(httpd_req_t *request);
esp_err_t board_tasks_finish_response(httpd_req_t *request, const char *body, size_t length);
