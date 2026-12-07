#ifndef VEHICLE_CABIN_H
#define VEHICLE_CABIN_H

#include "esp_http_server.h"
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    bool dnd_enabled;
    uint16_t dnd_period_min_ms;
    uint16_t dnd_period_max_ms;
    bool fsd_park_start_enabled;
    bool fsd_auto_start_first_p2d;
    uint16_t fsd_auto_start_r2d_speed_kph;
    uint8_t fsd_auto_start_confirm_frames;
} vehicle_fsd_dnd_cfg_t;

void vehicle_cabin_init(void);
bool vehicle_cabin_gateway_enabled(void);
bool vehicle_cabin_dnd_enabled(void);
void vehicle_cabin_get_fsd_dnd_cfg(vehicle_fsd_dnd_cfg_t *out);
bool vehicle_cabin_build_ambient_679_frame(uint8_t zone_idx, uint8_t out_data[7]);
uint8_t vehicle_cabin_send_ambient_679_if_allowed(void);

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
