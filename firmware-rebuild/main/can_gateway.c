#include "can_gateway.h"

#include "can_bus.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define TAG "can_gw"
#define GW_SLOT_COUNT 8
#define GW_WINDOW_MS 2500u
#define GW_WINDOW_US 2500000LL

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

static portMUX_TYPE gw_lock = portMUX_INITIALIZER_UNLOCKED;
static can_gateway_stats_t stats;
static gw_slot_state_t gw_slots[CAN_BUS_COUNT][GW_SLOT_COUNT];
static gw_bus_state_t gw_buses[CAN_BUS_COUNT];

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
    taskEXIT_CRITICAL_ISR(&gw_lock);
}

void can_gateway_init(void)
{
    can_bus_register_rx_tap(can_gateway_rx_tap);
    ESP_LOGI(TAG, "CAN gateway 24-slot filter registered (FUN_ram_4807c66a freshness/monotonic/dedup)");
}

can_gateway_stats_t can_gateway_snapshot(void)
{
    can_gateway_stats_t snap;
    taskENTER_CRITICAL(&gw_lock);
    snap = stats;
    taskEXIT_CRITICAL(&gw_lock);
    return snap;
}
