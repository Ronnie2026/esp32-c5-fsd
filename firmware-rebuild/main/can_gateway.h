#ifndef CAN_GATEWAY_H
#define CAN_GATEWAY_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint32_t total_rx;
    uint32_t whitelisted_rx;
    uint32_t dropped_rx;
    uint32_t stale_dropped;
    uint32_t dup_dropped;
    uint32_t forwarded_tx;
    uint32_t forward_blocked;
    uint32_t forward_failed;
    uint32_t bus_matched[3];
} can_gateway_stats_t;

void can_gateway_init(void);
int8_t can_gateway_slot_for(uint8_t bus, uint32_t id);
bool can_gateway_is_whitelisted(uint8_t bus, uint32_t id);
can_gateway_stats_t can_gateway_snapshot(void);

#endif
