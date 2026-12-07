#include "can_control_loop.h"

#include "can_bus.h"
#include "can_helpers.h"
#include "can_tx_encoder.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "fsd_dnd_sm.h"
#include "tesla_can.h"
#include "vehicle_cabin.h"
#include "vehicle_features.h"
#include <stdio.h>
#include <string.h>

#define TAG "can_ctrl"
#define CTRL_QUEUE_DEPTH 24
#define CTRL_GEAR_STALE_US 300000LL
#define CTRL_DAS_STALE_US 500000LL
#define CTRL_273_FRESH_US 300000LL
#define CTRL_273_HOLD_A_US 500000LL
#define CTRL_273_HOLD_B_US 2000000LL
#define CTRL_273_CONFIRM_US 250000LL
#define CTRL_SCHED_HOLD_US 2000000LL
#define CTRL_SCHED_RESEND_US 100000LL
#define CTRL_3C2_CONFIRM_WINDOW_US 2500000LL
#define CTRL_3C2_RETRY_WINDOW_US 600000LL
#define CTRL_DEFAULT_INHIBIT_MS 5000u
#define CTRL_CACHE_SLOTS 7

typedef struct {
    can_tx_frame_t frame;
    int64_t ts_us;
} ctrl_rx_item_t;

typedef struct {
    bool valid;
    can_tx_frame_t frame;
    int64_t last_rx_us;
    int64_t hold_until_us;
    int64_t last_tx_us;
} sched_cache_slot_t;

static portMUX_TYPE ctrl_lock = portMUX_INITIALIZER_UNLOCKED;
static QueueHandle_t ctrl_queue = NULL;
static StaticQueue_t ctrl_queue_buf;
static uint8_t ctrl_queue_storage[CTRL_QUEUE_DEPTH * sizeof(ctrl_rx_item_t)];

static can_control_status_t ctrl_status = {
    .armed = false,
    .session_epoch = 1u,
    .tx_seq24 = 0u,
    .last_tx_token = 0u,
    .last_tx_id = 0u,
    .rewritten_count = 0u,
    .tx_submitted_count = 0u,
    .tx_failed_count = 0u,
    .periodic_tx_count = 0u,
    .helper_tx_count = 0u,
    .tx_blocked_listen_only = 0u,
    .tx_blocked_safety = 0u,
    .last_action_mask = 0u,
    .sub_state_mask = 0u,
    .feedback_flags = 0u,
    .block_reason = "init",
};
static int64_t inhibit_until_us = 0LL;

// Sub-state machines per FUN_ram_480c7882 (A), FUN_ram_48107100 (B), FUN_ram_4811667c (C)
static uint32_t prev_273_edge_count = 0u;
static int64_t sub_a_until_us = 0LL;
static int64_t sub_b_until_us = 0LL;
static uint8_t sub_b_toggle = 0u;
static int64_t sub_b_last_toggle_us = 0LL;
static int64_t sub_c_until_us = 0LL;

// 0x3C2 activation confirmation sub-machine (FUN_ram_4811d968 state 0..6)
static uint8_t c3c2_state = CAN_CTRL_3C2_IDLE;
static uint8_t c3c2_fail_streak = 0u;
static uint8_t c3c2_retry_budget = 0u;
static int64_t c3c2_confirm_until_us = 0LL;
static int64_t c3c2_retry_window_us = 0LL;

// Transcribed FSD auto-start & DND torque state machines (FUN_ram_48113b22 / 4807cbd2 / 4805a48c)
static fsd_dnd_sm_ctx_t dnd_sm_ctx;
static fsd_auto_start_ctx_t fsd_auto_ctx;
static fsd_dnd_0x3c2_plan_t dnd_0x3c2_plan;

static sched_cache_slot_t sched_cache[CTRL_CACHE_SLOTS];

static int cache_slot_for(uint8_t bus, uint32_t id)
{
    if (bus == 0u) {
        if (id == 0x350u) return 0;
        if (id == 0x439u) return 1;
        if (id == 0x43Au) return 2;
    } else if (bus == 1u) {
        if (id == 0x3C2u) return 3;
        if (id == 0x102u) return 4;
        if (id == 0x36Bu) return 5;
        if (id == 0x3A1u) return 6;
    }
    return -1;
}

static bool IRAM_ATTR is_control_loop_candidate(uint8_t bus, uint32_t id, uint8_t dlc)
{
    if (dlc > 8u) {
        return false;
    }
    if (bus == 0u) {
        return id == 0x350u || id == 0x439u || id == 0x43Au ||
               id == 0x3EEu || id == 0x3E8u || id == 0x257u ||
               id == 0x2F8u || id == 0x39Bu || id == 0x399u ||
               id == 0x045u || id == 0x346u;
    }
    if (bus == 1u) {
        return id == 0x3C2u || id == 0x102u || id == 0x36Bu || id == 0x3A1u ||
               id == 0x229u || id == 0x249u || id == 0x255u;
    }
    if (bus == 2u) {
        return id == 0x255u || id == 0x12Bu;
    }
    return false;
}

static void IRAM_ATTR can_control_rx_tap(uint8_t bus, const twai_frame_t *frame, int64_t ts_us)
{
    if (frame == NULL || frame->header.ide || frame->header.rtr || ctrl_queue == NULL) {
        return;
    }
    uint8_t dlc = frame->header.dlc > 8 ? 8 : (uint8_t)frame->header.dlc;
    if (!is_control_loop_candidate(bus, frame->header.id, dlc)) {
        return;
    }

    ctrl_rx_item_t item;
    item.frame.id = frame->header.id;
    item.frame.dlc = dlc;
    item.frame.bus = bus;
    memcpy(item.frame.data, frame->buffer, 8);
    item.ts_us = ts_us;

    BaseType_t woken = pdFALSE;
    xQueueSendFromISR(ctrl_queue, &item, &woken);
    if (woken == pdTRUE) {
        portYIELD_FROM_ISR();
    }
}

static uint8_t evaluate_0x273_substates(int64_t now_us, const tesla_can_state_t *s,
                                        const vehicle_feature_flags_t *flags)
{
    bool fresh_273 = s->bit_273_valid && s->bit_273_gen != 0u &&
                     ((now_us - s->bit_273_ts_us) <= CTRL_273_FRESH_US);
    bool edge_rise = (s->edge_273_count != prev_273_edge_count);
    if (edge_rise) {
        prev_273_edge_count = s->edge_273_count;
    }

    if (inhibit_until_us > now_us || !s->gear_valid) {
        sub_a_until_us = 0LL;
        sub_b_until_us = 0LL;
        sub_c_until_us = 0LL;
        return 0u;
    }

    // Action A (FUN_ram_480c7882): active on 0x273 edge/level with 500ms hold when FSD & auto-start enabled
    if (!flags->fsd_activation_enabled) {
        sub_a_until_us = 0LL;
        sub_c_until_us = 0LL;
    } else if (fresh_273 && (edge_rise || s->bit_273 != 0u) && flags->fsd_auto_start) {
        sub_a_until_us = now_us + CTRL_273_HOLD_A_US;
    }

    // Action B (FUN_ram_48107100): 250ms edge toggle with 2000ms hold & 500ms debounce
    if (fresh_273 && edge_rise && flags->speed_target_enabled) {
        if ((now_us - sub_b_last_toggle_us) <= (CTRL_273_CONFIRM_US * 2LL)) {
            sub_b_toggle = (sub_b_toggle == 0u) ? 1u : 0u;
        } else {
            sub_b_toggle = 1u;
        }
        sub_b_last_toggle_us = now_us;
        if (sub_b_toggle != 0u) {
            sub_b_until_us = now_us + CTRL_273_HOLD_B_US;
        } else {
            sub_b_until_us = 0LL;
        }
    }

    // Action C (FUN_ram_4811667c): Drive (gear==4) + valid 0x3A1 + 250ms confirmation hold.
    // Note: Do not bind rear_fog_enabled here (no binary evidence linking rear fog to 0x102/0x3A1 bit2).
    if (flags->fsd_activation_enabled && fresh_273 && s->gear == 4u && s->id_3a1_csum_ok &&
        flags->fsd_auto_start && flags->assist_mode >= 2u) {
        sub_c_until_us = now_us + CTRL_273_CONFIRM_US;
    }

    uint8_t sub_mask = 0u;
    if (sub_a_until_us > now_us) sub_mask |= CAN_CTRL_SUB_ACTION_A;
    if (sub_b_until_us > now_us) sub_mask |= CAN_CTRL_SUB_ACTION_B;
    if (sub_c_until_us > now_us) sub_mask |= CAN_CTRL_SUB_ACTION_C;
    return sub_mask;
}

static uint8_t compute_action_mask(const vehicle_feature_flags_t *flags, const tesla_can_state_t *s,
                                     uint8_t sub_mask)
{
    uint8_t mask = 0u;
    if (flags->fsd_activation_enabled &&
        (flags->fsd_auto_start || flags->assist_mode != 0u || s->das_hos != 0u ||
         (sub_mask & (CAN_CTRL_SUB_ACTION_A | CAN_CTRL_SUB_ACTION_C)) != 0u)) {
        mask |= CAN_TX_ACTION_PRIMARY;
    }
    if (flags->speed_target_enabled || (flags->fsd_activation_enabled && (flags->assist_mode >= 2u || flags->v14_activation_mode != 0u)) ||
        (sub_mask & CAN_CTRL_SUB_ACTION_B) != 0u) {
        mask |= CAN_TX_ACTION_SECONDARY;
    }
    // Tertiary bit (0x04) rewrites 0x102 & 0x3A1 byte3 bit7; only enable from verified 0x273 Action C state,
    // never from unrelated rear-fog lighting flags.
    if (flags->fsd_activation_enabled && (sub_mask & CAN_CTRL_SUB_ACTION_C) != 0u) {
        mask |= CAN_TX_ACTION_TERTIARY;
    }
    return mask;
}

static void update_feedback_flags(const can_tx_frame_t *f)
{
    if (f->bus != 1u || f->dlc != 8u) {
        return;
    }
    uint8_t add_flags = 0u;
    if (f->id == 0x229u) {
        uint8_t nib = (uint8_t)((f->data[1] >> 4) & 0x07u);
        if (nib >= 1u && nib <= 4u) {
            add_flags |= 0x01u;
        }
    } else if (f->id == 0x249u) {
        if ((f->data[2] & 0x0Bu) == 0x02u) {
            add_flags |= 0x02u;
        }
    } else if (f->id == 0x3C2u && (f->data[0] & 0x03u) == 0x01u) {
        if ((f->data[1] & 0x30u) == 0x20u || (f->data[5] & 0x30u) != 0u) {
            add_flags |= 0x04u;
        }
    }
    if (add_flags != 0u) {
        taskENTER_CRITICAL(&ctrl_lock);
        ctrl_status.feedback_flags |= add_flags;
        taskEXIT_CRITICAL(&ctrl_lock);
    }
}

static void advance_0x3c2_confirm_sm(const can_tx_frame_t *f, int64_t now_us,
                                     const vehicle_feature_flags_t *flags, bool armed)
{
    if (!flags->fsd_activation_enabled || !armed) {
        if (c3c2_state != CAN_CTRL_3C2_IDLE) {
            c3c2_state = CAN_CTRL_3C2_IDLE;
            c3c2_fail_streak = 0u;
            c3c2_retry_budget = 0u;
            c3c2_confirm_until_us = 0LL;
        }
        goto sync_status;
    }

    if (c3c2_state == CAN_CTRL_3C2_IDLE && (flags->fsd_auto_start || flags->v14_activation_mode != 0u)) {
        c3c2_state = CAN_CTRL_3C2_ARMING;
    }

    if (c3c2_state == CAN_CTRL_3C2_CONFIRMING && c3c2_confirm_until_us > 0LL && now_us > c3c2_confirm_until_us) {
        c3c2_state = CAN_CTRL_3C2_COOLDOWN;
        c3c2_confirm_until_us = 0LL;
    }

    if (f != NULL && f->bus == 1u && f->id == 0x3C2u && f->dlc == 8u && (f->data[0] & 0x03u) == 0u) {
        if ((f->data[0] & 0x08u) != 0u) {
            if (c3c2_state != CAN_CTRL_3C2_CONFIRMED) {
                taskENTER_CRITICAL(&ctrl_lock);
                ctrl_status.c3c2_confirm_count++;
                taskEXIT_CRITICAL(&ctrl_lock);
            }
            c3c2_state = CAN_CTRL_3C2_CONFIRMED;
            c3c2_fail_streak = 0u;
        } else if (c3c2_state == CAN_CTRL_3C2_ARMING) {
            c3c2_state = CAN_CTRL_3C2_CONFIRMING;
            c3c2_confirm_until_us = now_us + CTRL_3C2_CONFIRM_WINDOW_US;
        } else if (c3c2_state == CAN_CTRL_3C2_RETRY_PENDING) {
            c3c2_state = CAN_CTRL_3C2_IDLE;
            c3c2_fail_streak = 0u;
            c3c2_retry_budget = 0u;
            c3c2_confirm_until_us = 0LL;
        }
    }

sync_status:
    taskENTER_CRITICAL(&ctrl_lock);
    ctrl_status.c3c2_confirm_state = c3c2_state;
    ctrl_status.v14_activation_mode = flags->v14_activation_mode;
    taskEXIT_CRITICAL(&ctrl_lock);
}

static void note_0x3c2_tx_failure(int64_t now_us)
{
    c3c2_fail_streak++;
    if (c3c2_fail_streak <= 3u) {
        return;
    }
    if (c3c2_retry_budget < 3u && c3c2_retry_window_us != 0LL &&
        (now_us - c3c2_retry_window_us) <= CTRL_3C2_RETRY_WINDOW_US) {
        c3c2_retry_budget++;
        c3c2_fail_streak = 0u;
        c3c2_state = CAN_CTRL_3C2_RETRY_PENDING;
        taskENTER_CRITICAL(&ctrl_lock);
        ctrl_status.c3c2_retry_count++;
        ctrl_status.c3c2_confirm_state = c3c2_state;
        taskEXIT_CRITICAL(&ctrl_lock);
    } else {
        c3c2_state = CAN_CTRL_3C2_COOLDOWN;
        c3c2_fail_streak = 0u;
        taskENTER_CRITICAL(&ctrl_lock);
        ctrl_status.c3c2_confirm_state = c3c2_state;
        taskEXIT_CRITICAL(&ctrl_lock);
    }
}

static const char *evaluate_precheck(int64_t now_us, const tesla_can_state_t *s)
{
    if (can_bus_is_quiesced()) {
        return "quiesced";
    }
    if (!can_bus_tx_allowed()) {
        return "tx_disabled_listen_only";
    }
    for (uint8_t b = 0; b < CAN_BUS_COUNT; ++b) {
        if (can_bus_generation(b) == 0u) {
            return "bus_offline";
        }
    }
    if (inhibit_until_us > now_us) {
        return "inhibit_cooldown";
    }
    if (!s->gear_valid || (now_us - s->gear_ts_us) > CTRL_GEAR_STALE_US) {
        return "gear_stale";
    }
    if (s->gear != 4u) {
        return "not_in_drive";
    }
    if (s->id_399_count == 0u || (now_us - s->last_frame_us) > CTRL_DAS_STALE_US) {
        return "das_stale";
    }
    if (!s->id_399_csum_ok) {
        return "das_bad_checksum";
    }
    return "armed";
}

static bool sync_precheck_state(int64_t now_us, const tesla_can_state_t *s,
                                uint8_t sub_mask, const char **reason_out)
{
    const char *reason = evaluate_precheck(now_us, s);
    bool armed_now = (strcmp(reason, "armed") == 0);

    taskENTER_CRITICAL(&ctrl_lock);
    if (ctrl_status.armed && !armed_now) {
        uint32_t next_epoch = ctrl_status.session_epoch + 1u;
        ctrl_status.session_epoch = (next_epoch == 0u) ? 1u : next_epoch;
    }
    ctrl_status.armed = armed_now;
    ctrl_status.sub_state_mask = sub_mask;
    snprintf(ctrl_status.block_reason, sizeof(ctrl_status.block_reason), "%s", reason);
    taskEXIT_CRITICAL(&ctrl_lock);

    if (reason_out != NULL) {
        *reason_out = reason;
    }
    return armed_now;
}

static void submit_rewritten_if_allowed(const can_tx_frame_t *in_frame, uint8_t mask,
                                        bool armed, const char *reason,
                                        bool is_periodic, int64_t now_us, int slot_idx)
{
    can_tx_frame_t out;
    if (mask == 0u || !can_tx_rewrite_frame(in_frame, &out, mask)) {
        return;
    }

    taskENTER_CRITICAL(&ctrl_lock);
    ctrl_status.rewritten_count++;
    ctrl_status.last_action_mask = mask;
    if (!armed) {
        if (strcmp(reason, "tx_disabled_listen_only") == 0) {
            ctrl_status.tx_blocked_listen_only++;
        } else {
            ctrl_status.tx_blocked_safety++;
        }
        taskEXIT_CRITICAL(&ctrl_lock);
        return;
    }

    uint32_t next_seq = (ctrl_status.tx_seq24 + 1u) & 0xFFFFFFu;
    if (next_seq == 0u) {
        next_seq = 1u;
    }
    ctrl_status.tx_seq24 = next_seq;
    ctrl_status.last_tx_token = ((uint32_t)mask << 24) | next_seq;
    ctrl_status.last_tx_id = out.id;
    taskEXIT_CRITICAL(&ctrl_lock);

    esp_err_t tx_err = can_tx_submit_rewritten(in_frame, mask, 5);
    taskENTER_CRITICAL(&ctrl_lock);
    if (tx_err == ESP_OK) {
        ctrl_status.tx_submitted_count++;
        if (is_periodic) {
            ctrl_status.periodic_tx_count++;
        }
    } else {
        ctrl_status.tx_failed_count++;
    }
    taskEXIT_CRITICAL(&ctrl_lock);

    if (tx_err != ESP_OK && in_frame->id == 0x3C2u) {
        if (c3c2_retry_window_us == 0LL) {
            c3c2_retry_window_us = now_us;
        }
        note_0x3c2_tx_failure(now_us);
    }

    if (tx_err == ESP_OK && slot_idx >= 0 && slot_idx < CTRL_CACHE_SLOTS) {
        sched_cache[slot_idx].last_tx_us = now_us;
        // Advance 0x3A1 rolling counter in cached seed so periodic resends keep monotonic counter
        if (sched_cache[slot_idx].frame.id == 0x3A1u) {
            sched_cache[slot_idx].frame.data[6] = out.data[6];
            uint8_t csum = 0xC0u;
            for (int k = 0; k < 7; ++k) {
                csum = (uint8_t)(csum + sched_cache[slot_idx].frame.data[k]);
            }
            sched_cache[slot_idx].frame.data[7] = csum;
        }
    }
}

static void run_periodic_scheduler(int64_t now_us, uint8_t mask, bool armed, const char *reason)
{
    if (!armed || mask == 0u) {
        return;
    }
    for (int i = 0; i < CTRL_CACHE_SLOTS; ++i) {
        sched_cache_slot_t *slot = &sched_cache[i];
        if (!slot->valid) {
            continue;
        }
        if (now_us > slot->hold_until_us) {
            slot->valid = false;
            continue;
        }
        if ((now_us - slot->last_tx_us) >= CTRL_SCHED_RESEND_US) {
            submit_rewritten_if_allowed(&slot->frame, mask, armed, reason, true, now_us, i);
        }
    }
}

static void update_fsd_dnd_state_machines(int64_t now_us, const tesla_can_state_t *snap,
                                          const vehicle_feature_flags_t *flags,
                                          const can_tx_frame_t *rx_frame, bool armed)
{
    vehicle_fsd_dnd_cfg_t cfg = {0};
    vehicle_cabin_get_fsd_dnd_cfg(&cfg);
    uint32_t now_ms = (uint32_t)(now_us / 1000LL);
    bool das_fresh = (snap->id_399_count > 0u) && ((now_us - snap->last_frame_us) <= CTRL_DAS_STALE_US);
    bool das_ok = snap->id_399_csum_ok && das_fresh;

    can_helpers_state_t hsnap = can_helpers_snapshot();
    int32_t s257 = hsnap.val_257_scaled;
    uint32_t abs_s257 = (s257 < 0) ? (uint32_t)(-s257) : (uint32_t)s257;
    uint16_t kph_257 = hsnap.val_257_valid ? (uint16_t)(abs_s257 / 100u) : 0u;

    fsd_auto_start_input_t a_in = {
        .fsd_activation_enabled = flags->fsd_activation_enabled,
        .fsd_auto_start_enabled = flags->fsd_auto_start,
        .fsd_park_start_enabled = cfg.fsd_park_start_enabled,
        .first_p2d_only = cfg.fsd_auto_start_first_p2d,
        .gear_valid = snap->gear_valid,
        .gear = snap->gear,
        .das_valid = das_ok,
        .das_ap_state = snap->das_ap_state,
        .required_confirm_frames = cfg.fsd_auto_start_confirm_frames,
        .r2d_speed_limit_kph = cfg.fsd_auto_start_r2d_speed_kph,
        .vehicle_speed_kph = kph_257,
        .now_ms = now_ms,
    };
    fsd_auto_start_state_t auto_st = fsd_auto_start_sm_step(&fsd_auto_ctx, &a_in);

    fsd_dnd_sm_input_t d_in = {
        .now_ms = now_ms,
        .das_active = das_ok && (snap->das_ap_state >= 1u),
        .steer_present = (snap->das_hos != 0u),
        .dir_ready = snap->gear_valid && (snap->gear == 4u),
        .can_ok = das_ok && can_bus_tx_allowed() && !can_bus_is_quiesced(),
        .tx_confirmed = armed,
        .mode_enabled = cfg.dnd_enabled && flags->fsd_activation_enabled,
        .dir_choice = 0u,
        .period_min_ms = cfg.dnd_period_min_ms,
        .period_max_ms = cfg.dnd_period_max_ms,
        .rand_seed = now_ms ^ snap->id_399_count,
    };
    fsd_dnd_sm_output_t d_out = fsd_dnd_calc_step(&dnd_sm_ctx, &d_in);
    bool is_3c2 = (rx_frame != NULL && rx_frame->bus == 1u && rx_frame->id == 0x3C2u && rx_frame->dlc == 8u);
    bool tx_gate = armed && can_bus_tx_allowed() && !can_bus_is_quiesced();
    fsd_dnd_evaluate_0x3c2(&dnd_0x3c2_plan, &d_out,
                           is_3c2 ? rx_frame->data : NULL, is_3c2,
                           tx_gate);

    if (dnd_0x3c2_plan.tx_pending && is_3c2 && tx_gate && dnd_0x3c2_plan.action == 2u) {
        uint8_t dnd_tx_data[8];
        memcpy(dnd_tx_data, rx_frame->data, 8u);
        dnd_tx_data[0] = (uint8_t)(rx_frame->data[0] & dnd_0x3c2_plan.byte0_mask);
        dnd_tx_data[1] = dnd_0x3c2_plan.byte1_val;
        dnd_tx_data[2] = dnd_0x3c2_plan.byte3_val;
        dnd_tx_data[3] = dnd_0x3c2_plan.byte2_val;
        if (memcmp(dnd_tx_data, rx_frame->data, 8u) != 0) {
            esp_err_t dnd_err = can_bus_transmit(1u, 0x3C2u, false, dnd_tx_data, 8u, 5);
            taskENTER_CRITICAL(&ctrl_lock);
            if (dnd_err == ESP_OK) {
                ctrl_status.tx_submitted_count++;
                ctrl_status.last_tx_id = 0x3C2u;
            } else {
                ctrl_status.tx_failed_count++;
            }
            taskEXIT_CRITICAL(&ctrl_lock);
        }
    }

    const char *phase_s = fsd_dnd_phase_name(&dnd_sm_ctx, &d_out, can_bus_tx_allowed());
    const char *reason_s = fsd_dnd_reason_name(d_out.reason_code);

    taskENTER_CRITICAL(&ctrl_lock);
    ctrl_status.dnd_configured_enabled = cfg.dnd_enabled;
    ctrl_status.dnd_effective_enabled = d_in.mode_enabled && armed && dnd_sm_ctx.active;
    ctrl_status.dnd_window_ms = d_out.window_ms;
    ctrl_status.dnd_enter_count = dnd_sm_ctx.enter_count;
    ctrl_status.dnd_exit_count = dnd_sm_ctx.exit_count;
    ctrl_status.fsd_auto_state = (uint8_t)auto_st;
    snprintf(ctrl_status.dnd_phase, sizeof(ctrl_status.dnd_phase), "%s", phase_s);
    snprintf(ctrl_status.dnd_block_reason, sizeof(ctrl_status.dnd_block_reason), "%s", reason_s);
    taskEXIT_CRITICAL(&ctrl_lock);
}

static void can_ctrl_task(void *arg)
{
    (void)arg;
    ctrl_rx_item_t item;
    for (;;) {
        bool got_item = (xQueueReceive(ctrl_queue, &item, pdMS_TO_TICKS(50)) == pdTRUE);
        int64_t now_us = esp_timer_get_time();
        tesla_can_state_t snap = tesla_can_snapshot();
        vehicle_feature_flags_t flags = vehicle_features_get_flags();
        uint8_t sub_mask = evaluate_0x273_substates(now_us, &snap, &flags);
        uint8_t mask = compute_action_mask(&flags, &snap, sub_mask);
        const char *reason = NULL;
        bool armed = sync_precheck_state(now_us, &snap, sub_mask, &reason);

        if (!got_item) {
            advance_0x3c2_confirm_sm(NULL, now_us, &flags, armed);
            update_fsd_dnd_state_machines(now_us, &snap, &flags, NULL, armed);
            run_periodic_scheduler(now_us, mask, armed, reason);
            continue;
        }

        // Dispatch auxiliary helpers (FUN_ram_480fd3d8 / FUN_ram_480fcd0a / FUN_ram_480fbd8a)
        can_helper_255_process(item.frame.bus, item.frame.id, item.frame.dlc,
                               item.frame.data, item.ts_us);
        can_helper_346_process(item.frame.bus, item.frame.id, item.frame.dlc,
                               item.frame.data, item.ts_us);

        can_tx_frame_t helper_tx;
        if (can_helper_3ee_process(item.frame.bus, item.frame.id, item.frame.dlc,
                                   item.frame.data, item.ts_us,
                                   flags.speed_target_enabled, flags.target_speed_kph,
                                   &helper_tx)) {
            if (armed && can_bus_tx_allowed() && !can_bus_is_quiesced()) {
                if (can_bus_transmit(helper_tx.bus, helper_tx.id, false,
                                     helper_tx.data, helper_tx.dlc, 5) == ESP_OK) {
                    taskENTER_CRITICAL(&ctrl_lock);
                    ctrl_status.helper_tx_count++;
                    taskEXIT_CRITICAL(&ctrl_lock);
                }
            }
            continue;
        }

        update_feedback_flags(&item.frame);
        advance_0x3c2_confirm_sm(&item.frame, now_us, &flags, armed);
        update_fsd_dnd_state_machines(now_us, &snap, &flags, &item.frame, armed);
        int slot_idx = cache_slot_for(item.frame.bus, item.frame.id);
        if (slot_idx < 0) {
            run_periodic_scheduler(now_us, mask, armed, reason);
            continue;
        }

        sched_cache[slot_idx].valid = true;
        sched_cache[slot_idx].frame = item.frame;
        sched_cache[slot_idx].last_rx_us = now_us;
        sched_cache[slot_idx].hold_until_us = now_us + CTRL_SCHED_HOLD_US;
        submit_rewritten_if_allowed(&item.frame, mask, armed, reason, false, now_us, slot_idx);
        run_periodic_scheduler(now_us, mask, armed, reason);
    }
}

void can_control_trigger_inhibit(uint32_t duration_ms)
{
    uint32_t ms = duration_ms == 0u ? CTRL_DEFAULT_INHIBIT_MS : duration_ms;
    int64_t until = esp_timer_get_time() + ((int64_t)ms * 1000LL);
    taskENTER_CRITICAL(&ctrl_lock);
    if (until > inhibit_until_us) {
        inhibit_until_us = until;
    }
    taskEXIT_CRITICAL(&ctrl_lock);
}

void can_control_loop_init(void)
{
    if (ctrl_queue != NULL) {
        return;
    }
    can_helpers_init();
    fsd_dnd_sm_init(&dnd_sm_ctx);
    fsd_auto_start_sm_init(&fsd_auto_ctx);
    memset(&dnd_0x3c2_plan, 0, sizeof(dnd_0x3c2_plan));
    memset(sched_cache, 0, sizeof(sched_cache));
    ctrl_queue = xQueueCreateStatic(CTRL_QUEUE_DEPTH, sizeof(ctrl_rx_item_t),
                                    ctrl_queue_storage, &ctrl_queue_buf);
    can_bus_register_rx_tap(can_control_rx_tap);
    xTaskCreate(can_ctrl_task, "can_ctrl", 4096, NULL, 5, NULL);
    ESP_LOGI(TAG, "Core CAN control loop + helpers started (FUN_ram_4811d176 + FUN_ram_4807d7d4)");
}

can_control_status_t can_control_status_snapshot(void)
{
    can_control_status_t snap;
    taskENTER_CRITICAL(&ctrl_lock);
    snap = ctrl_status;
    taskEXIT_CRITICAL(&ctrl_lock);
    return snap;
}
