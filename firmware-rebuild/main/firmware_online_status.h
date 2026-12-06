#ifndef FIRMWARE_ONLINE_STATUS_H
#define FIRMWARE_ONLINE_STATUS_H

#include "esp_http_server.h"
#include <stdbool.h>

bool firmware_online_busy(void);
esp_err_t firmware_online_status_handler(httpd_req_t *request);
esp_err_t firmware_online_check_handler(httpd_req_t *request);
esp_err_t firmware_online_madrid_handler(httpd_req_t *request);
esp_err_t firmware_online_install_handler(httpd_req_t *request);

#endif
