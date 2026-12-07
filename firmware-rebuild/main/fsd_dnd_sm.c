#include "fsd_dnd_sm.h"

#include <string.h>

static uint16_t clamp_round_100ms(uint16_t ms)
{
    uint32_t v = ms;
    if (v > 10000u) v = 10000u;
    if (v < 1000u) v = 1000u;
    return (uint16_t)(((v + 50u) / 100u) * 100u);
}

static uint16_t pick_window_ms(uint16_t min_ms, uint16_t max_ms, uint32_t rand_seed)
{
    uint16_t a = clamp_round_100ms(min_ms);
    uint16_t b = clamp_round_100ms(max_ms);
    uint16_t lo = (a <= b) ? a : b;
    uint16_t hi = (a <= b) ? b : a;
    uint32_t steps = (uint32_t)((hi - lo) / 100u) + 1u;
    uint32_t offset = (steps != 0u) ? (rand_seed % steps) : 0u;
    return (uint16_t)(lo + offset * 100u);
}

static void reset_active_window(fsd_dnd_sm_ctx_t *ctx)
{
    ctx->active = false;
    ctx->waiting = false;
    ctx->fault_hold = false;
    ctx->subphase = 0u;
    ctx->seq_idx = 0u;
    ctx->active_since_ms = 0u;
    ctx->hold_until_ms = 0u;
    ctx->window_ms = 0u;
}

void fsd_dnd_sm_init(fsd_dnd_sm_ctx_t *ctx)
{
    if (ctx != NULL) {
        memset(ctx, 0, sizeof(*ctx));
    }
}

fsd_dnd_sm_output_t fsd_dnd_calc_step(fsd_dnd_sm_ctx_t *ctx, const fsd_dnd_sm_input_t *in)
{
    fsd_dnd_sm_output_t out = {0};
    if (ctx == NULL || in == NULL) {
        return out;
    }

    // 1. Mode initialization & toggle handling (FUN_ram_4805a48c L38-L108)
    if (!ctx->initialized) {
        ctx->mode_enabled = in->mode_enabled;
        ctx->initialized = true;
    } else if (ctx->mode_enabled != in->mode_enabled) {
        bool prev_active = ctx->active;
        bool prev_waiting = ctx->waiting;
        bool prev_fault = ctx->fault_hold;
        uint8_t prev_latch = ctx->dir_latch;
        reset_active_window(ctx);
        ctx->mode_enabled = in->mode_enabled;
        ctx->steer_seen = false;
        ctx->dir_ready = false;
        ctx->steer_and_dir = false;
        if (prev_active) {
            out.action = 2u;
            out.dir = (prev_latch == 1u) ? 2u : 1u;
            ctx->reason_code = 3u;
            ctx->exit_count++;
        } else if (prev_waiting) {
            ctx->reason_code = 3u;
            ctx->exit_count++;
        } else if (prev_fault) {
            ctx->reason_code = 3u;
            ctx->exit_count++;
        }
        out.reason_code = ctx->reason_code;
        out.window_ms = ctx->window_ms;
        return out;
    }

    // 2. DAS inactive -> release or clear (FUN_ram_4805a48c L404-L466)
    if (!in->das_active) {
        ctx->steer_seen = false;
        ctx->dir_ready = false;
        ctx->steer_and_dir = false;
        if (ctx->active) {
            out.action = 2u;
            out.dir = (ctx->dir_latch == 1u) ? 2u : 1u;
            reset_active_window(ctx);
            ctx->reason_code = 2u;
            ctx->exit_count++;
        } else if (ctx->waiting || ctx->fault_hold) {
            reset_active_window(ctx);
            ctx->reason_code = 2u;
            ctx->exit_count++;
        } else {
            reset_active_window(ctx);
        }
        out.reason_code = ctx->reason_code;
        return out;
    }

    // 3. Steer / direction readiness evaluation (FUN_ram_4805a48c L127-L355)
    bool prev_steer = ctx->steer_seen;
    bool steer_rise = in->steer_present && !prev_steer;
    bool steer_fall = !in->steer_present && prev_steer;
    bool dir_rise = !ctx->dir_ready && in->dir_ready;

    ctx->steer_seen = in->steer_present;
    ctx->dir_ready = in->dir_ready;
    ctx->steer_and_dir = (in->dir_ready && in->steer_present);

    if (ctx->active) {
        if (in->can_ok && in->tx_confirmed) {
            if (!ctx->debounce_active || (uint32_t)(in->now_ms - ctx->debounce_until_ms) >= 300u) {
                ctx->dir_latch = in->dir_choice ? 1u : 0u;
                ctx->seq_idx = 0u;
                ctx->active_since_ms = in->now_ms;
                ctx->waiting = false;
                ctx->fault_hold = false;
                ctx->subphase = 0u;
                ctx->active = true;
                out.action = 1u;
                out.dir = ctx->dir_latch ? 2u : 1u;
                out.seq_idx = ctx->seq_idx;
                out.val_a = ctx->dir_latch ? 0u : 1u;
                out.val_b = ctx->dir_latch ? 1u : 0u;
            } else {
                ctx->hold_until_ms = ctx->debounce_until_ms + 300u;
                ctx->debounce_reject_count++;
                ctx->reason_code = 8u;
            }
        } else {
            ctx->reason_code = !in->can_ok ? 4u : 5u;
            ctx->hold_until_ms = in->now_ms + 250u;
            ctx->fault_hold = true;
        }
        out.reason_code = ctx->reason_code;
        out.window_ms = ctx->window_ms;
        return out;
    }

    // Not active yet: manage 1000..10000ms rounded hold window
    bool should_start_window = false;
    if (!in->dir_ready) {
        ctx->waiting = false;
        ctx->fault_hold = false;
        ctx->subphase = 0u;
        out.reason_code = ctx->reason_code;
        return out;
    }

    if (steer_fall && ctx->subphase == 1u) {
        uint16_t win = pick_window_ms(in->period_min_ms, in->period_max_ms, in->rand_seed);
        ctx->waiting = true;
        ctx->subphase = 2u;
        ctx->window_ms = win;
        ctx->hold_until_ms = in->now_ms + (uint32_t)win;
        if ((int32_t)(in->now_ms - ctx->hold_until_ms) >= 0) {
            should_start_window = true;
        }
    } else if (steer_rise || (dir_rise && in->steer_present)) {
        should_start_window = true;
    } else if (!ctx->waiting) {
        if (!in->steer_present) {
            uint16_t win = pick_window_ms(in->period_min_ms, in->period_max_ms, in->rand_seed);
            ctx->waiting = true;
            ctx->subphase = 2u;
            ctx->window_ms = win;
            ctx->hold_until_ms = in->now_ms + (uint32_t)win;
        }
    } else if ((int32_t)(in->now_ms - ctx->hold_until_ms) >= 0) {
        should_start_window = true;
    }

    if (should_start_window) {
        ctx->hold_until_ms = in->now_ms;
        ctx->enter_count++;
        ctx->waiting = true;
        ctx->subphase = 1u;

        if (in->can_ok && in->tx_confirmed) {
            if (!ctx->debounce_active || (uint32_t)(in->now_ms - ctx->debounce_until_ms) >= 300u) {
                ctx->dir_latch = in->dir_choice ? 1u : 0u;
                ctx->seq_idx = 0u;
                ctx->active_since_ms = in->now_ms;
                ctx->waiting = false;
                ctx->fault_hold = false;
                ctx->subphase = 0u;
                ctx->active = true;
                out.action = 1u;
                out.dir = ctx->dir_latch ? 2u : 1u;
                out.seq_idx = ctx->seq_idx;
                out.val_a = ctx->dir_latch ? 0u : 1u;
                out.val_b = ctx->dir_latch ? 1u : 0u;
            } else {
                ctx->hold_until_ms = ctx->debounce_until_ms + 300u;
                ctx->debounce_reject_count++;
                ctx->reason_code = 8u;
            }
        } else {
            ctx->reason_code = !in->can_ok ? 4u : 5u;
            ctx->hold_until_ms = in->now_ms + 250u;
            ctx->fault_hold = true;
        }
    }

    out.reason_code = ctx->reason_code;
    out.window_ms = ctx->window_ms;
    return out;
}

void fsd_dnd_evaluate_0x3c2(fsd_dnd_0x3c2_plan_t *plan, const fsd_dnd_sm_output_t *out,
                            const uint8_t rx_3c2[8], bool rx_valid, bool tx_allowed)
{
    if (plan == NULL || out == NULL) {
        return;
    }
    memset(plan, 0, sizeof(*plan));
    plan->action = out->action;
    plan->dir = out->dir;
    plan->seq_idx = out->seq_idx;
    plan->val_a = out->val_a;
    plan->val_b = out->val_b;

    if (out->action == 2u) {
        plan->latched = true;
        plan->byte0_mask = 0x3Fu;
        if (rx_valid && rx_3c2 != NULL) {
            uint8_t active_val = (out->dir == 1u) ? out->val_a : out->val_b;
            uint8_t b3 = (uint8_t)(rx_3c2[2] & 0xEFu);
            if (active_val == 0u) {
                b3 = (uint8_t)(rx_3c2[2] | 0x10u);
            }
            plan->byte1_val = (uint8_t)(out->val_a & 0x3Fu);
            plan->byte2_val = (uint8_t)(out->val_b & 0x3Fu);
            plan->byte3_val = b3;
            plan->tx_pending = tx_allowed;
        }
    } else if (out->action == 0u) {
        plan->latched = false;
        plan->tx_pending = false;
    } else if (out->action == 1u && rx_valid && rx_3c2 != NULL) {
        plan->latched = true;
        plan->tx_pending = tx_allowed;
    }
}

const char *fsd_dnd_phase_name(const fsd_dnd_sm_ctx_t *ctx, const fsd_dnd_sm_output_t *out,
                               bool tx_allowed)
{
    if (ctx == NULL || !ctx->mode_enabled) return "disabled";
    if (!tx_allowed) return "monitor-only";
    if (ctx->fault_hold) return "fault-hold";
    if (out != NULL && out->action == 1u) return "corrective";
    if (ctx->active) return "verify";
    if (ctx->waiting) return "rest";
    return "wait-das";
}

const char *fsd_dnd_reason_name(uint8_t reason_code)
{
    switch (reason_code) {
        case 2u: return "das-state";
        case 3u: return "disabled";
        case 4u: return "das-missing";
        case 5u: return "verify";
        case 8u: return "pre-corrective-pause";
        default: return "none";
    }
}

void fsd_auto_start_sm_init(fsd_auto_start_ctx_t *ctx)
{
    if (ctx != NULL) {
        memset(ctx, 0, sizeof(*ctx));
    }
}

fsd_auto_start_state_t fsd_auto_start_sm_step(fsd_auto_start_ctx_t *ctx,
                                              const fsd_auto_start_input_t *in)
{
    if (ctx == NULL || in == NULL) {
        return FSD_AUTO_IDLE;
    }
    if (!in->fsd_activation_enabled || (!in->fsd_auto_start_enabled && !in->fsd_park_start_enabled)) {
        ctx->state = FSD_AUTO_IDLE;
        ctx->confirm_frames = 0u;
        ctx->prev_gear = in->gear;
        return ctx->state;
    }
    if (!in->gear_valid || !in->das_valid) {
        ctx->state = FSD_AUTO_INHIBIT;
        ctx->confirm_frames = 0u;
        return ctx->state;
    }

    uint8_t req_frames = in->required_confirm_frames == 0u ? 1u : in->required_confirm_frames;
    bool in_drive = (in->gear == 4u);
    bool in_park = (in->gear == 1u);

    if (in_park && in->fsd_park_start_enabled) {
        if (ctx->confirm_frames < req_frames) {
            ctx->confirm_frames++;
        }
        ctx->state = (ctx->confirm_frames >= req_frames) ? FSD_AUTO_READY : FSD_AUTO_WAIT_CONFIRM;
        ctx->prev_gear = in->gear;
        return ctx->state;
    }

    if (!in_drive) {
        ctx->state = FSD_AUTO_ARMING;
        ctx->confirm_frames = 0u;
        ctx->prev_gear = in->gear;
        return ctx->state;
    }

    // Drive (gear == 4): check P->D first-only and R->D speed threshold
    bool from_r = (ctx->prev_gear == 2u);
    bool from_p = (ctx->prev_gear == 1u);
    if (from_r && in->r2d_speed_limit_kph > 0u && in->vehicle_speed_kph > in->r2d_speed_limit_kph) {
        ctx->state = FSD_AUTO_INHIBIT;
        ctx->confirm_frames = 0u;
        ctx->prev_gear = in->gear;
        return ctx->state;
    }
    if (from_p && in->first_p2d_only && ctx->first_p2d_done) {
        ctx->state = FSD_AUTO_IDLE;
        ctx->confirm_frames = 0u;
        ctx->prev_gear = in->gear;
        return ctx->state;
    }

    if (in->das_ap_state >= 1u) {
        if (ctx->confirm_frames < req_frames) {
            ctx->confirm_frames++;
        }
        if (ctx->confirm_frames >= req_frames) {
            ctx->state = FSD_AUTO_READY;
            if (from_p) {
                ctx->first_p2d_done = true;
            }
        } else {
            ctx->state = FSD_AUTO_WAIT_CONFIRM;
        }
    } else {
        ctx->state = FSD_AUTO_WAIT_CONFIRM;
        ctx->confirm_frames = 0u;
    }
    ctx->prev_gear = in->gear;
    return ctx->state;
}
