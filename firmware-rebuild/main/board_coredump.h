#pragma once

#include "esp_http_server.h"

esp_err_t board_coredump_info(httpd_req_t *request);
esp_err_t board_coredump_download_handler(httpd_req_t *request);
