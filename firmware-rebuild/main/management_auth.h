#ifndef MANAGEMENT_AUTH_H
#define MANAGEMENT_AUTH_H

#include "esp_http_server.h"
#include <stdbool.h>

void management_auth_init(void);
bool management_auth_is_authenticated(httpd_req_t *request);

esp_err_t management_auth_login_handler(httpd_req_t *request);
esp_err_t management_auth_logout_handler(httpd_req_t *request);
esp_err_t management_auth_status_handler(httpd_req_t *request);
esp_err_t management_auth_settings_handler(httpd_req_t *request);
esp_err_t management_ota_authorize_handler(httpd_req_t *request);
esp_err_t management_ota_authorize_status_handler(httpd_req_t *request);
esp_err_t device_identity_handler(httpd_req_t *request);

#endif
