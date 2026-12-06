#ifndef CAN_RECORDER_H
#define CAN_RECORDER_H

#include "esp_http_server.h"

void can_recorder_init(void);

esp_err_t rec_status_handler(httpd_req_t *request);
esp_err_t rec_start_handler(httpd_req_t *request);
esp_err_t rec_stop_handler(httpd_req_t *request);
esp_err_t rec_clear_handler(httpd_req_t *request);
esp_err_t rec_download_handler(httpd_req_t *request);

#endif
