#ifndef WIFI_PROVISIONING_H
#define WIFI_PROVISIONING_H

#include "esp_http_server.h"
#include <stdbool.h>

typedef struct {
    char ssid[33];
    char password[64];
} wifi_credentials_t;

esp_err_t wifi_credentials_load(wifi_credentials_t *credentials, bool *enabled);
esp_err_t wifi_provisioning_save(httpd_req_t *request);
esp_err_t wifi_provisioning_disconnect(httpd_req_t *request);
esp_err_t wifi_provisioning_forget(httpd_req_t *request);
bool wifi_provisioning_has_default_ap_password(void);
esp_err_t wifi_provisioning_ap_config(httpd_req_t *request);

#endif
