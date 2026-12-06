#ifndef MANAGEMENT_NETWORK_H
#define MANAGEMENT_NETWORK_H

#include "esp_http_server.h"
#include "esp_netif.h"

esp_netif_t *management_network_start(void);
void management_network_start_ap_auto_off(httpd_handle_t server);
esp_err_t management_network_status_handler(httpd_req_t *request);
esp_err_t management_network_set_ap_auto_off(httpd_req_t *request);
esp_err_t management_network_queue_ap_password(const char *password);
bool management_network_ap_update_pending(void);
bool management_network_ap_is_running(void);
bool management_request_is_local(httpd_req_t *request);

#endif
