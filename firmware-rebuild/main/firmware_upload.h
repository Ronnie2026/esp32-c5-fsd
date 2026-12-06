#ifndef FIRMWARE_UPLOAD_H
#define FIRMWARE_UPLOAD_H

#include "esp_http_server.h"
#include <stdbool.h>

const char *firmware_upload_token(void);
const char *firmware_upload_state(void);
bool firmware_upload_busy(void);
bool firmware_upload_authorized(httpd_req_t *request);
void firmware_upload_mark_rebooting(void);
esp_err_t firmware_upload_start(httpd_req_t *request);
esp_err_t firmware_upload_receive(httpd_req_t *request);
esp_err_t firmware_upload_cancel(httpd_req_t *request);

#endif
