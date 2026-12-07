#ifndef FSD_DND_SM_H
#define FSD_DND_SM_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Transcribed from FUN_ram_4805a48c (dnd_torque_calc), FUN_ram_4807cbd2 (fsd_sub_sm_2),
// and FUN_ram_48113b22 (fsd_sub_sm_1).

typedef struct {
    bool initialized;
    bool mode_enabled;
    bool steer_seen;
    bool dir_ready;
    bool steer_and_dir;
    bool active;
    bool waiting;
    bool fault_hold;
    bool debounce_active;
    uint8_t subphase;
    uint8_t dir_latch;
    uint8_t seq_idx;
    uint32_t active_since_ms;
    uint32_t hold_until_ms;
    uint32_t debounce_until_ms;
    uint16_t window_ms;
    uint8_t reason_code;
    uint32_t enter_count;
    uint32_t exit_count;
    uint32_t debounce_reject_count;
} fsd_dnd_sm_ctx_t;

typedef struct {
    uint32_t now_ms;
    bool das_active;
    bool steer_present;
    bool dir_ready;
    bool can_ok;
    bool tx_confirmed;
    bool mode_enabled;
    uint8_t dir_choice;
    uint16_t period_min_ms;
    uint16_t period_max_ms;
    uint32_t rand_seed;
} fsd_dnd_sm_input_t;

typedef struct {
    uint8_t action;   // 0=none, 1=active, 2=release
    uint8_t dir;      // 0=none, 1=left, 2=right
    uint8_t seq_idx;
    uint8_t val_a;
    uint8_t val_b;
    uint8_t reason_code;
    uint16_t window_ms;
} fsd_dnd_sm_output_t;

typedef struct {
    bool latched;
    uint8_t action;
    uint8_t dir;
    uint8_t seq_idx;
    uint8_t val_a;
    uint8_t val_b;
    bool tx_pending;
    uint8_t byte0_mask;
    uint8_t byte1_val;
    uint8_t byte2_val;
    uint8_t byte3_val;
} fsd_dnd_0x3c2_plan_t;

typedef enum {
    FSD_AUTO_IDLE = 0,
    FSD_AUTO_ARMING = 1,
    FSD_AUTO_WAIT_CONFIRM = 2,
    FSD_AUTO_READY = 3,
    FSD_AUTO_INHIBIT = 4,
} fsd_auto_start_state_t;

typedef struct {
    fsd_auto_start_state_t state;
    uint8_t prev_gear;
    uint8_t confirm_frames;
    bool first_p2d_done;
    uint32_t state_since_ms;
} fsd_auto_start_ctx_t;

typedef struct {
    bool fsd_activation_enabled;
    bool fsd_auto_start_enabled;
    bool fsd_park_start_enabled;
    bool first_p2d_only;
    bool gear_valid;
    uint8_t gear; // 1=P, 2=R, 3=N, 4=D
    bool das_valid;
    uint8_t das_ap_state;
    uint8_t required_confirm_frames;
    uint16_t r2d_speed_limit_kph;
    uint16_t vehicle_speed_kph;
    uint32_t now_ms;
} fsd_auto_start_input_t;

void fsd_dnd_sm_init(fsd_dnd_sm_ctx_t *ctx);
fsd_dnd_sm_output_t fsd_dnd_calc_step(fsd_dnd_sm_ctx_t *ctx, const fsd_dnd_sm_input_t *in);
void fsd_dnd_evaluate_0x3c2(fsd_dnd_0x3c2_plan_t *plan, const fsd_dnd_sm_output_t *out,
                            const uint8_t rx_3c2[8], bool rx_valid, bool tx_allowed);

const char *fsd_dnd_phase_name(const fsd_dnd_sm_ctx_t *ctx, const fsd_dnd_sm_output_t *out,
                               bool tx_allowed);
const char *fsd_dnd_reason_name(uint8_t reason_code);

void fsd_auto_start_sm_init(fsd_auto_start_ctx_t *ctx);
fsd_auto_start_state_t fsd_auto_start_sm_step(fsd_auto_start_ctx_t *ctx,
                                              const fsd_auto_start_input_t *in);

#ifdef __cplusplus
}
#endif

#endif
