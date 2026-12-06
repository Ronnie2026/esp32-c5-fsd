#include "tesla_can.h"

#include <stdio.h>
#include <string.h>
#include "can_bus.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define TAG "tesla_can"

static portMUX_TYPE tesla_lock = portMUX_INITIALIZER_UNLOCKED;
static tesla_can_state_t state;

static void IRAM_ATTR tesla_rx_tap(uint8_t bus, const twai_frame_t *frame, int64_t ts_us)
{
    if (frame == NULL || frame->header.ide || frame->header.rtr) return;
    uint32_t id = frame->header.id;
    uint8_t dlc = frame->header.dlc > 8 ? 8 : (uint8_t)frame->header.dlc;
    const uint8_t *d = frame->buffer;

    taskENTER_CRITICAL_ISR(&tesla_lock);
    state.last_frame_us = ts_us;

    if (bus == 0) {
        if (id == 0x118) {
            state.id_118_count++;
            // DI_systemStatus: gear bits in byte 2 >> 5 (clamped 0..5, per FUN_ram_4815910c)
            if (dlc >= 3 && d != NULL) {
                uint8_t g = (uint8_t)(d[2] >> 5);
                if (g > 5) g = 5;
                state.gear = g;
                state.gear_valid = true;
            }
        } else if (id == 0x399) {
            state.id_399_count++;
            if (dlc >= 1 && d != NULL) {
                state.das_raw_b0 = d[0];
            }
        } else if (id == 0x3F5) {
            state.id_3f5_count++;
            if (dlc >= 1 && d != NULL) {
                state.lighting_b0 = d[0];
            }
        }
    } else if (bus == 1) {
        if (id == 0x31A) {
            state.id_31a_count++;
            if (dlc >= 1 && d != NULL) {
                state.state_31a_a = d[0] & 0x07;
                state.state_31a_b = (d[0] >> 3) & 0x03;
            }
        } else if (id == 0x3FD) {
            state.id_3fd_count++;
        } else if (id == 0x273) {
            state.id_273_count++;
        } else if (id == 0x3C2) {
            state.id_3c2_count++;
        }
    } else if (bus == 2) {
        if (id == 0x3FD) {
            state.id_3fd_count++;
        } else if (id == 0x286) {
            state.id_286_count++;
        }
    }
    taskEXIT_CRITICAL_ISR(&tesla_lock);
}

void tesla_can_init(void)
{
    can_bus_register_rx_tap(tesla_rx_tap);
    ESP_LOGI(TAG, "Tesla CAN RX decoder registered (0x118/0x31A/0x399/0x3F5/0x3FD/0x273/0x3C2/0x286)");
}

tesla_can_state_t tesla_can_snapshot(void)
{
    tesla_can_state_t snap;
    taskENTER_CRITICAL(&tesla_lock);
    snap = state;
    taskEXIT_CRITICAL(&tesla_lock);
    return snap;
}

static const char *gear_name(bool valid, uint8_t g)
{
    if (!valid) return "unknown";
    switch (g) {
        case 0: return "invalid";
        case 1: return "P";
        case 2: return "R";
        case 3: return "N";
        case 4: return "D";
        case 5: return "SNA";
        default: return "unknown";
    }
}

esp_err_t tesla_can_telemetry_handler(httpd_req_t *request)
{
    tesla_can_state_t s = tesla_can_snapshot();
    int64_t now_us = esp_timer_get_time();
    uint32_t age_ms = s.last_frame_us > 0 ? (uint32_t)((now_us - s.last_frame_us) / 1000) : 0;

    char body[512];
    snprintf(body, sizeof(body),
        "{\"ok\":true,\"gearValid\":%s,\"gear\":%u,\"gearName\":\"%s\","
        "\"lastFrameAgeMs\":%lu,\"counts\":{\"id118\":%lu,\"id31a\":%lu,\"id399\":%lu,"
        "\"id3f5\":%lu,\"id3fd\":%lu,\"id273\":%lu,\"id3c2\":%lu,\"id286\":%lu},"
        "\"dasRawB0\":%u,\"lightingB0\":%u,\"state31aA\":%u,\"state31aB\":%u}",
        s.gear_valid ? "true" : "false", (unsigned)s.gear, gear_name(s.gear_valid, s.gear),
        (unsigned long)age_ms, (unsigned long)s.id_118_count, (unsigned long)s.id_31a_count,
        (unsigned long)s.id_399_count, (unsigned long)s.id_3f5_count, (unsigned long)s.id_3fd_count,
        (unsigned long)s.id_273_count, (unsigned long)s.id_3c2_count, (unsigned long)s.id_286_count,
        (unsigned)s.das_raw_b0, (unsigned)s.lighting_b0,
        (unsigned)s.state_31a_a, (unsigned)s.state_31a_b);

    httpd_resp_set_type(request, "application/json");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    return httpd_resp_sendstr(request, body);
}
