#ifndef TESLA_CAN_H
#define TESLA_CAN_H

#include "esp_http_server.h"
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    bool gear_valid;
    uint8_t gear;
    int64_t gear_ts_us;
    uint32_t gear_gen;
    uint32_t id_118_count;
    uint32_t id_293_count;
    bool id_293_csum_ok;
    uint32_t id_31a_count;
    bool state_31a_valid;
    uint8_t state_31a_a;
    uint8_t state_31a_b;
    uint8_t state_31a_mode;
    int64_t state_31a_ts_us;
    uint32_t state_31a_gen;
    uint32_t id_399_count;
    bool id_399_csum_ok;
    uint8_t das_raw_b0;
    uint8_t das_hos;
    uint8_t das_ap_state;
    uint8_t das_b1_bit6;
    uint8_t das_b3_bit0;
    uint8_t das_b3_bit1;
    uint8_t das_b3_bit2;
    uint32_t id_3f5_count;
    uint8_t lighting_b0;
    bool state_3f5_valid;
    uint8_t turn_mask;
    uint8_t turn_steady_mask;
    int64_t state_3f5_ts_us;
    uint32_t state_3f5_gen;
    uint32_t id_3fd_count;
    bool bit_273_valid;
    uint8_t bit_273;
    uint32_t edge_273_count;
    int64_t bit_273_ts_us;
    uint32_t bit_273_gen;
    uint32_t id_273_count;
    uint32_t id_3c2_count;
    uint32_t id_3a1_count;
    bool id_3a1_csum_ok;
    uint8_t bit_3a1_b0_7;
    uint8_t bit_3a1_flag;
    uint32_t id_389_count;
    uint8_t s389_a;
    uint8_t s389_b;
    uint8_t s389_c;
    uint32_t id_2ba_count;
    uint8_t val_2ba;
    uint8_t flag_2ba;
    uint32_t id_286_count;
    bool id_286_csum_ok;
    uint8_t state_286_nibble;
    int64_t last_frame_us;
} tesla_can_state_t;

void tesla_can_init(void);
tesla_can_state_t tesla_can_snapshot(void);
esp_err_t tesla_can_telemetry_handler(httpd_req_t *request);

#endif
