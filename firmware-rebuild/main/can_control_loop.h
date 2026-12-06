#ifndef CAN_CONTROL_LOOP_H
#define CAN_CONTROL_LOOP_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CAN_CTRL_SUB_ACTION_A 0x01u
#define CAN_CTRL_SUB_ACTION_B 0x02u
#define CAN_CTRL_SUB_ACTION_C 0x04u

typedef struct {
    bool armed;
    uint32_t session_epoch;
    uint32_t tx_seq24;
    uint32_t last_tx_token;
    uint32_t last_tx_id;
    uint32_t rewritten_count;
    uint32_t tx_submitted_count;
    uint32_t tx_failed_count;
    uint32_t periodic_tx_count;
    uint32_t helper_tx_count;
    uint32_t tx_blocked_listen_only;
    uint32_t tx_blocked_safety;
    uint8_t last_action_mask;
    uint8_t sub_state_mask;
    uint8_t feedback_flags;
    char block_reason[32];
} can_control_status_t;

void can_control_loop_init(void);
void can_control_trigger_inhibit(uint32_t duration_ms);
can_control_status_t can_control_status_snapshot(void);

#ifdef __cplusplus
}
#endif

#endif
