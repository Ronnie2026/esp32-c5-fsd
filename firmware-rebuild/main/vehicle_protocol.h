#ifndef VEHICLE_PROTOCOL_H
#define VEHICLE_PROTOCOL_H

#include "esp_http_server.h"
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    int32_t revision;
    bool automatic;
    uint8_t hardware;
    uint8_t fsd;
    uint8_t activation;
    uint8_t gear;
    uint8_t turn;
    uint8_t lighting;
    uint8_t activation_count;
    uint8_t architecture;
} vehicle_protocol_config_t;

void vehicle_protocol_init(void);
vehicle_protocol_config_t vehicle_protocol_get(void);
esp_err_t vehicle_protocol_config_handler(httpd_req_t *request);

#endif
