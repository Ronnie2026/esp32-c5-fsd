#ifndef BOARD_DIAGNOSTICS_H
#define BOARD_DIAGNOSTICS_H

#include "esp_http_server.h"

esp_err_t board_diagnostics_handler(httpd_req_t *request);

#endif
