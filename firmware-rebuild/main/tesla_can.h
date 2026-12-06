#ifndef TESLA_CAN_H
#define TESLA_CAN_H

#include "esp_http_server.h"
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    bool gear_valid;
    uint8_t gear;
    uint32_t id_118_count;
    uint32_t id_31a_count;
    uint8_t state_31a_a;
    uint8_t state_31a_b;
    uint32_t id_399_count;
    uint8_t das_raw_b0;
    uint32_t id_3f5_count;
    uint8_t lighting_b0;
    uint32_t id_3fd_count;
    uint32_t id_273_count;
    uint32_t id_3c2_count;
    uint32_t id_286_count;
    int64_t last_frame_us;
} tesla_can_state_t;

void tesla_can_init(void);
tesla_can_state_t tesla_can_snapshot(void);
esp_err_t tesla_can_telemetry_handler(httpd_req_t *request);

#endif
