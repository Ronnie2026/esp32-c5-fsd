#include "can_control_loop.h"

#include "can_bus.h"
#include "can_tx_encoder.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "tesla_can.h"
#include "vehicle_features.h"
#include <stdio.h>
#include <string.h>

#define TAG "can_ctrl"
#define CTRL_QUEUE_DEPTH 16
#define CTRL_GEAR_STALE_US 300000LL
#define CTRL_DAS_STALE_US 500000LL
#define CTRL_DEFAULT_INHIBIT_MS 5000u

typedef struct {
    can_tx_frame_t frame;
    int64_t ts_us;
} ctrl_rx_item_t;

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
    .tx_blocked_listen_only = 0u,
    .tx_blocked_safety = 0u,
    .last_action_mask = 0u,
    .feedback_flags = 0u,
    .block_reason = "init",
};
static int64_t inhibit_until_us = 0LL;

static bool IRAM_ATTR is_control_loop_candidate(uint8_t bus, uint32_t id, uint8_t dlc)
{
    if (dlc != 8u) {
        return false;
    }
    if (bus == 0u) {
        return id == 0x350u || id == 0x439u || id == 0x43Au;
    }
    if (bus == 1u) {
        return id == 0x3C2u || id == 0x102u || id == 0x36Bu || id == 0x3A1u ||
               id == 0x229u || id == 0x249u;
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

static uint8_t compute_action_mask(const vehicle_feature_flags_t *flags, const tesla_can_state_t *s)
{
    uint8_t mask = 0u;
    if (flags->fsd_auto_start || flags->assist_mode != 0u || s->das_hos != 0u) {
        mask |= CAN_TX_ACTION_PRIMARY;
    }
    if (flags->speed_target_enabled || flags->assist_mode >= 2u) {
        mask |= CAN_TX_ACTION_SECONDARY;
    }
    if (flags->rear_fog_enabled) {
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
        if (nib == 3u || nib == 4u || (nib >= 1u && nib <= 4u)) {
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

static bool sync_precheck_state(int64_t now_us, const tesla_can_state_t *s, const char **reason_out)
{
    const char *reason = evaluate_precheck(now_us, s);
    bool armed_now = (strcmp(reason, "armed") == 0);

    taskENTER_CRITICAL(&ctrl_lock);
    if (ctrl_status.armed && !armed_now) {
        uint32_t next_epoch = ctrl_status.session_epoch + 1u;
        ctrl_status.session_epoch = (next_epoch == 0u) ? 1u : next_epoch;
    }
    ctrl_status.armed = armed_now;
    snprintf(ctrl_status.block_reason, sizeof(ctrl_status.block_reason), "%s", reason);
    taskEXIT_CRITICAL(&ctrl_lock);

    if (reason_out != NULL) {
        *reason_out = reason;
    }
    return armed_now;
}

static void can_ctrl_task(void *arg)
{
    (void)arg;
    ctrl_rx_item_t item;
    for (;;) {
        if (xQueueReceive(ctrl_queue, &item, pdMS_TO_TICKS(100)) != pdTRUE) {
            tesla_can_state_t idle_snap = tesla_can_snapshot();
            sync_precheck_state(esp_timer_get_time(), &idle_snap, NULL);
            continue;
        }

        update_feedback_flags(&item.frame);
        if (item.frame.id == 0x229u || item.frame.id == 0x249u) {
            continue;
        }

        tesla_can_state_t snap = tesla_can_snapshot();
        vehicle_feature_flags_t flags = vehicle_features_get_flags();
        uint8_t mask = compute_action_mask(&flags, &snap);
        int64_t now_us = esp_timer_get_time();

        const char *reason = NULL;
        bool armed = sync_precheck_state(now_us, &snap, &reason);

        can_tx_frame_t out;
        if (mask == 0u || !can_tx_rewrite_frame(&item.frame, &out, mask)) {
            continue;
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
            continue;
        }

        uint32_t next_seq = (ctrl_status.tx_seq24 + 1u) & 0xFFFFFFu;
        if (next_seq == 0u) {
            next_seq = 1u;
        }
        ctrl_status.tx_seq24 = next_seq;
        uint32_t token = ((uint32_t)mask << 24) | next_seq;
        ctrl_status.last_tx_token = token;
        ctrl_status.last_tx_id = out.id;
        taskEXIT_CRITICAL(&ctrl_lock);

        esp_err_t tx_err = can_tx_submit_rewritten(&item.frame, mask, 5);
        taskENTER_CRITICAL(&ctrl_lock);
        if (tx_err == ESP_OK) {
            ctrl_status.tx_submitted_count++;
        } else {
            ctrl_status.tx_failed_count++;
        }
        taskEXIT_CRITICAL(&ctrl_lock);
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
    ctrl_queue = xQueueCreateStatic(CTRL_QUEUE_DEPTH, sizeof(ctrl_rx_item_t),
                                    ctrl_queue_storage, &ctrl_queue_buf);
    can_bus_register_rx_tap(can_control_rx_tap);
    xTaskCreate(can_ctrl_task, "can_ctrl", 4096, NULL, 5, NULL);
    ESP_LOGI(TAG, "Core CAN control loop started (FUN_ram_4811d176 + FUN_ram_4807d7d4)");
}

can_control_status_t can_control_status_snapshot(void)
{
    can_control_status_t snap;
    taskENTER_CRITICAL(&ctrl_lock);
    snap = ctrl_status;
    taskEXIT_CRITICAL(&ctrl_lock);
    return snap;
}
