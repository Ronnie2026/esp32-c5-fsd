#include "can_gateway.h"

#include "can_bus.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "vehicle_cabin.h"
#include <string.h>

#define TAG "can_gw"
#define GW_SLOT_COUNT 8
#define GW_WINDOW_MS 2500u
#define GW_WINDOW_US 2500000LL
// Binary audit of p4-import.elf (callers 0x4812857a & 0x481598f6) proved FUN_ram_4807c66a
// is an RX dedup/freshness filter, NOT an indiscriminate cross-bus broadcaster.
// Keep active cross-bus TX disabled to prevent CAN arbitration collisions / loops on shared IDs.
#define GW_ENABLE_BLIND_BRIDGE_TX 0

typedef struct {
    bool valid;
    int64_t last_frame_ts_us;
    uint32_t last_accept_ms;
} gw_slot_state_t;

typedef struct {
    bool active;
    int64_t last_bus_ts_us;
    uint32_t last_bus_ms;
} gw_bus_state_t;

#if GW_ENABLE_BLIND_BRIDGE_TX
#define GW_FWD_QUEUE_DEPTH 16
typedef struct {
    uint8_t src_bus;
    uint8_t dlc;
    uint32_t id;
    uint8_t data[8];
} gw_fwd_item_t;
#endif

static portMUX_TYPE gw_lock = portMUX_INITIALIZER_UNLOCKED;
static can_gateway_stats_t stats;
static gw_slot_state_t gw_slots[CAN_BUS_COUNT][GW_SLOT_COUNT];
static gw_bus_state_t gw_buses[CAN_BUS_COUNT];

#if GW_ENABLE_BLIND_BRIDGE_TX
static QueueHandle_t gw_fwd_queue = NULL;
static StaticQueue_t gw_fwd_queue_buf;
static uint8_t gw_fwd_queue_storage[GW_FWD_QUEUE_DEPTH * sizeof(gw_fwd_item_t)];
#endif

int8_t IRAM_ATTR can_gateway_slot_for(uint8_t bus, uint32_t id)
{
    // Aligned verbatim with FUN_ram_4807c66a slot mapping:
    if (bus == 0) {
        switch (id) {
            case 0x679u: return 0;
            case 0x145u: return 1;
            case 0x255u: return 2;
            case 0x3EEu: return 3;
            case 0x3E8u: return 4;
            case 0x045u: return 5;
            case 0x2F8u: return 6;
            case 0x39Bu: return 7;
            default:     return -1;
        }
    }
    if (bus == 1) {
        switch (id) {
            case 0x679u: return 0;
            case 0x145u: return 1;
            case 0x255u: return 2;
            case 0x213u: return 3;
            case 0x339u: return 6;
            case 0x284u: return 7;
            default:     return -1;
        }
    }
    if (bus == 2) {
        switch (id) {
            case 0x679u: return 0;
            case 0x145u: return 1;
            case 0x255u: return 2;
            case 0x399u:
            case 0x39Bu: return 4;
            case 0x12Bu: return 5;
            default:     return -1;
        }
    }
    return -1;
}

bool IRAM_ATTR can_gateway_is_whitelisted(uint8_t bus, uint32_t id)
{
    return can_gateway_slot_for(bus, id) >= 0;
}

static void IRAM_ATTR can_gateway_rx_tap(uint8_t bus, const twai_frame_t *frame, int64_t ts_us)
{
    if (frame == NULL || frame->header.ide || frame->header.rtr || bus >= CAN_BUS_COUNT) {
        return;
    }

    int8_t slot_idx = can_gateway_slot_for(bus, frame->header.id);
    int64_t now_us = esp_timer_get_time();
    uint32_t now_ms = (uint32_t)(now_us / 1000LL);
    uint32_t gen = can_bus_generation(bus);

    taskENTER_CRITICAL_ISR(&gw_lock);
    stats.total_rx++;

    if (slot_idx < 0 || gen == 0u) {
        stats.dropped_rx++;
        taskEXIT_CRITICAL_ISR(&gw_lock);
        return;
    }

    if ((now_us - ts_us) > GW_WINDOW_US) {
        stats.stale_dropped++;
        taskEXIT_CRITICAL_ISR(&gw_lock);
        return;
    }

    gw_bus_state_t *b = &gw_buses[bus];
    if (b->active) {
        if ((uint32_t)(now_ms - b->last_bus_ms) < GW_WINDOW_MS) {
            if (ts_us < b->last_bus_ts_us) {
                stats.dup_dropped++;
                taskEXIT_CRITICAL_ISR(&gw_lock);
                return;
            }
        } else {
            b->active = false;
        }
    }

    gw_slot_state_t *slot = &gw_slots[bus][slot_idx];
    bool accept = (!slot->valid) ||
                  ((uint32_t)(now_ms - slot->last_accept_ms) > GW_WINDOW_MS) ||
                  (ts_us > slot->last_frame_ts_us);
    if (!accept) {
        stats.dup_dropped++;
        taskEXIT_CRITICAL_ISR(&gw_lock);
        return;
    }

    slot->valid = true;
    slot->last_frame_ts_us = ts_us;
    slot->last_accept_ms = now_ms;
    b->active = true;
    b->last_bus_ts_us = ts_us;
    b->last_bus_ms = now_ms;
    stats.whitelisted_rx++;
    stats.bus_matched[bus]++;
#if GW_ENABLE_BLIND_BRIDGE_TX
    taskEXIT_CRITICAL_ISR(&gw_lock);
    if (gw_fwd_queue != NULL) {
        uint8_t dlc = frame->header.dlc > 8 ? 8 : (uint8_t)frame->header.dlc;
        gw_fwd_item_t item;
        item.src_bus = bus;
        item.dlc = dlc;
        item.id = frame->header.id;
        memcpy(item.data, frame->buffer, 8);
        BaseType_t woken = pdFALSE;
        xQueueSendFromISR(gw_fwd_queue, &item, &woken);
        if (woken == pdTRUE) {
            portYIELD_FROM_ISR();
        }
    }
#else
    // Blind cross-bus bridging is disabled; count whitelisted peer frames without auto-TX.
    for (uint8_t dst = 0; dst < CAN_BUS_COUNT; ++dst) {
        if (dst != bus && can_gateway_slot_for(dst, frame->header.id) >= 0) {
            stats.forward_blocked++;
            break;
        }
    }
    taskEXIT_CRITICAL_ISR(&gw_lock);
#endif
}

#if GW_ENABLE_BLIND_BRIDGE_TX
static void can_gw_task(void *arg)
{
    (void)arg;
    gw_fwd_item_t item;
    for (;;) {
        if (xQueueReceive(gw_fwd_queue, &item, pdMS_TO_TICKS(100)) != pdTRUE) {
            continue;
        }
        bool has_peer_target = false;
        for (uint8_t dst = 0; dst < CAN_BUS_COUNT; ++dst) {
            if (dst != item.src_bus && can_gateway_slot_for(dst, item.id) >= 0) {
                has_peer_target = true;
                break;
            }
        }
        if (!has_peer_target) {
            continue;
        }

        if (!vehicle_cabin_gateway_enabled() || can_bus_is_quiesced() || !can_bus_tx_allowed()) {
            taskENTER_CRITICAL(&gw_lock);
            stats.forward_blocked++;
            taskEXIT_CRITICAL(&gw_lock);
            continue;
        }

        for (uint8_t dst = 0; dst < CAN_BUS_COUNT; ++dst) {
            if (dst == item.src_bus || can_gateway_slot_for(dst, item.id) < 0) {
                continue;
            }
            if (can_bus_generation(dst) == 0u) {
                taskENTER_CRITICAL(&gw_lock);
                stats.forward_blocked++;
                taskEXIT_CRITICAL(&gw_lock);
                continue;
            }
            esp_err_t err = can_bus_transmit(dst, item.id, false, item.data, item.dlc, 5);
            taskENTER_CRITICAL(&gw_lock);
            if (err == ESP_OK) {
                stats.forwarded_tx++;
            } else {
                stats.forward_failed++;
            }
            taskEXIT_CRITICAL(&gw_lock);
        }
    }
}
#endif

void can_gateway_init(void)
{
#if GW_ENABLE_BLIND_BRIDGE_TX
    if (gw_fwd_queue == NULL) {
        gw_fwd_queue = xQueueCreateStatic(GW_FWD_QUEUE_DEPTH, sizeof(gw_fwd_item_t),
                                          gw_fwd_queue_storage, &gw_fwd_queue_buf);
        xTaskCreate(can_gw_task, "can_gw", 3072, NULL, 4, NULL);
    }
#endif
    can_bus_register_rx_tap(can_gateway_rx_tap);
    ESP_LOGI(TAG, "CAN gateway 24-slot RX filter registered (FUN_ram_4807c66a, blind TX disabled)");
}

can_gateway_stats_t can_gateway_snapshot(void)
{
    can_gateway_stats_t snap;
    taskENTER_CRITICAL(&gw_lock);
    snap = stats;
    taskEXIT_CRITICAL(&gw_lock);
    return snap;
}
