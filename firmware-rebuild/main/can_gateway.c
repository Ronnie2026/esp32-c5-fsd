#include "can_gateway.h"

#include "can_bus.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define TAG "can_gw"

static portMUX_TYPE gw_lock = portMUX_INITIALIZER_UNLOCKED;
static can_gateway_stats_t stats;

bool IRAM_ATTR can_gateway_is_whitelisted(uint8_t bus, uint32_t id)
{
    // Aligned with FUN_ram_4815910c (lines 2665-2689):
    //   bus 0 (0x01): 0x45, 0x145, 0x255, 0x2F8, 0x39B, 0x3E8, 0x3EE, 0x679
    //   bus 1 (0x02): 0x145, 0x213, 0x255, 0x284, 0x339, 0x679
    //   bus 2 (0x04): 0x12B, 0x145, 0x255, 0x399, 0x39B, 0x679
    if (bus == 0) {
        return id == 0x045u || id == 0x145u || id == 0x255u || id == 0x2F8u ||
               id == 0x39Bu || id == 0x3E8u || id == 0x3EEu || id == 0x679u;
    }
    if (bus == 1) {
        return id == 0x145u || id == 0x213u || id == 0x255u || id == 0x284u ||
               id == 0x339u || id == 0x679u;
    }
    if (bus == 2) {
        return id == 0x12Bu || id == 0x145u || id == 0x255u || id == 0x399u ||
               id == 0x39Bu || id == 0x679u;
    }
    return false;
}

static void IRAM_ATTR can_gateway_rx_tap(uint8_t bus, const twai_frame_t *frame, int64_t ts_us)
{
    (void)ts_us;
    if (frame == NULL || frame->header.ide || frame->header.rtr || bus >= CAN_BUS_COUNT) {
        return;
    }
    bool match = can_gateway_is_whitelisted(bus, frame->header.id);
    taskENTER_CRITICAL_ISR(&gw_lock);
    stats.total_rx++;
    if (match) {
        stats.whitelisted_rx++;
        stats.bus_matched[bus]++;
    } else {
        stats.dropped_rx++;
    }
    taskEXIT_CRITICAL_ISR(&gw_lock);
}

void can_gateway_init(void)
{
    can_bus_register_rx_tap(can_gateway_rx_tap);
    ESP_LOGI(TAG, "CAN gateway whitelist tap registered (FUN_ram_4815910c 3-bus filter)");
}

can_gateway_stats_t can_gateway_snapshot(void)
{
    can_gateway_stats_t snap;
    taskENTER_CRITICAL(&gw_lock);
    snap = stats;
    taskEXIT_CRITICAL(&gw_lock);
    return snap;
}
