#pragma once

#include "esp_http_server.h"
#include "esp_netif.h"

void firmware_boot_health_start(void);
void firmware_boot_health_publish_management(esp_netif_t *access_point, httpd_handle_t server);
