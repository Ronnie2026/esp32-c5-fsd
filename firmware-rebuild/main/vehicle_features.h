#ifndef VEHICLE_FEATURES_H
#define VEHICLE_FEATURES_H

#include "esp_http_server.h"
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint8_t assist_mode;
    uint8_t v14_activation_mode;
    bool fsd_activation_enabled;
    bool fsd_auto_start;
    bool rear_fog_enabled;
    bool speed_target_enabled;
    uint8_t target_speed_kph;
} vehicle_feature_flags_t;

void vehicle_features_init(void);
vehicle_feature_flags_t vehicle_features_get_flags(void);

esp_err_t assist_mode_config_handler(httpd_req_t *request);
esp_err_t v14_activation_mode_config_handler(httpd_req_t *request);
esp_err_t fsd_activation_config_handler(httpd_req_t *request);
esp_err_t fsd_auto_start_master_handler(httpd_req_t *request);
esp_err_t speed_target_config_handler(httpd_req_t *request);
esp_err_t speed_target_save_handler(httpd_req_t *request);
esp_err_t rear_fog_config_handler(httpd_req_t *request);
esp_err_t rear_fog_runtime_handler(httpd_req_t *request);
esp_err_t torque_nag_status_handler(httpd_req_t *request);
esp_err_t ap_features_config_handler(httpd_req_t *request);
esp_err_t ap_features_save_handler(httpd_req_t *request);
esp_err_t autopark_status_handler(httpd_req_t *request);
esp_err_t autopark_control_handler(httpd_req_t *request);

#endif
