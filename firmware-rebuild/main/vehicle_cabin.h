#ifndef VEHICLE_CABIN_H
#define VEHICLE_CABIN_H

#include "esp_http_server.h"

void vehicle_cabin_init(void);
bool vehicle_cabin_gateway_enabled(void);

esp_err_t ambient_config_handler(httpd_req_t *request);
esp_err_t seat_scenes_handler(httpd_req_t *request);
esp_err_t seat_action_handler(httpd_req_t *request);
esp_err_t voice_config_handler(httpd_req_t *request);
esp_err_t ble_obstacle_config_handler(httpd_req_t *request);
esp_err_t uss_radar_config_handler(httpd_req_t *request);
esp_err_t driver_profiles_handler(httpd_req_t *request);
esp_err_t vin_broadcast_handler(httpd_req_t *request);
esp_err_t gateway_status_handler(httpd_req_t *request);
esp_err_t gateway_config_handler(httpd_req_t *request);
esp_err_t global_config_handler(httpd_req_t *request);
esp_err_t global_save_handler(httpd_req_t *request);

#endif
