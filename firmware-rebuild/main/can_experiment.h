#ifndef CAN_EXPERIMENT_H
#define CAN_EXPERIMENT_H

#include "esp_http_server.h"

void can_experiment_init(void);

esp_err_t can_experiment_status_handler(httpd_req_t *request);
esp_err_t can_experiment_presets_handler(httpd_req_t *request);
esp_err_t can_experiment_listen_handler(httpd_req_t *request);
esp_err_t can_experiment_listen_stop_handler(httpd_req_t *request);
esp_err_t can_experiment_source_confirm_handler(httpd_req_t *request);
esp_err_t can_experiment_validate_handler(httpd_req_t *request);
esp_err_t can_experiment_start_handler(httpd_req_t *request);
esp_err_t can_experiment_stop_handler(httpd_req_t *request);

esp_err_t online_connectivity_check_handler(httpd_req_t *request);
esp_err_t online_status_html_handler(httpd_req_t *request);

#endif
