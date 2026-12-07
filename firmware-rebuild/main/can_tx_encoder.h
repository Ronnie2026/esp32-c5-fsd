#ifndef CAN_TX_ENCODER_H
#define CAN_TX_ENCODER_H

#include "esp_err.h"
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Action bitmask bits accepted by FUN_ram_48074f78 (valid range 1..7).
 */
#define CAN_TX_ACTION_PRIMARY   0x01u
#define CAN_TX_ACTION_SECONDARY 0x02u
#define CAN_TX_ACTION_TERTIARY  0x04u

/**
 * 0-based CAN bus indices matching can_bus_transmit() and CAN_BUS_COUNT:
 *   bus 0 <-> original FUN_ram_48074f78 bus tag 1 (0x350, 0x439, 0x43A)
 *   bus 1 <-> original FUN_ram_48074f78 bus tag 2 (0x3C2, 0x102, 0x36B, 0x3A1)
 */
typedef struct {
    uint32_t id;
    uint8_t dlc;
    uint8_t bus;
    uint8_t data[8];
} can_tx_frame_t;

/**
 * Rewrite an observed 8-byte CAN frame verbatim per FUN_ram_48074f78.
 * Returns true if the frame is eligible, checksums/guards pass, and at least
 * one output payload byte differs from the input payload.
 */
bool can_tx_rewrite_frame(const can_tx_frame_t *in, can_tx_frame_t *out, uint8_t action_mask);

/**
 * Validate + rewrite an input frame via can_tx_rewrite_frame(), verify that
 * runtime/compile-time CAN TX is enabled via can_bus_tx_allowed(), and transmit
 * via can_bus_transmit().
 */
esp_err_t can_tx_submit_rewritten(const can_tx_frame_t *in, uint8_t action_mask, int timeout_ms);

/**
 * Rewrite an observed 8-byte Bus 0 0x293 autopark frame per FUN_ram_4811f5c2
 * (0x95 checksum, d[3] bit0=1, d[6] high-nibble +0x10 rolling counter).
 */
bool can_tx_rewrite_0x293_autopark(const can_tx_frame_t *in, can_tx_frame_t *out);

/**
 * Rewrite an observed 8-byte Bus 2 0x30A seatbelt frame per FUN_ram_480fca76
 * (0x0D checksum, forces occ=1/buckle=1 when not already latched, d[6] +0x10).
 */
bool can_tx_rewrite_0x30a_seatbelt(const can_tx_frame_t *in, can_tx_frame_t *out);

#ifdef __cplusplus
}
#endif

#endif
