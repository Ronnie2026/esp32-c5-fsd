#ifndef CAN_HELPERS_H
#define CAN_HELPERS_H

#include "can_tx_encoder.h"
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool val_257_valid;
    int32_t val_257_scaled;
    int64_t ts_257_us;

    bool speed_limit_valid;
    uint16_t speed_limit_kph;
    uint8_t lever_state_045;

    bool payload_255_valid;
    uint8_t payload_255[4];
    uint32_t seq_255;

    bool payload_12b_valid;
    uint8_t payload_12b[4];
    uint32_t seq_12b;

    bool state_346_confirmed;
    uint8_t state_346_raw;
    uint8_t state_346_mapped;
    uint32_t state_346_changes;
} can_helpers_state_t;

void can_helpers_init(void);
bool can_helper_3ee_process(uint8_t bus, uint32_t id, uint8_t dlc, const uint8_t *data,
                            int64_t ts_us, bool target_active, uint8_t target_kph,
                            can_tx_frame_t *tx_out);
void can_helper_255_process(uint8_t bus, uint32_t id, uint8_t dlc, const uint8_t *data, int64_t ts_us);
void can_helper_346_process(uint8_t bus, uint32_t id, uint8_t dlc, const uint8_t *data, int64_t ts_us);
can_helpers_state_t can_helpers_snapshot(void);

#ifdef __cplusplus
}
#endif

#endif
