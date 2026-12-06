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

static inline uint8_t tesla_can_checksum(uint32_t id, const uint8_t *d, uint8_t csum_idx)
{
    uint8_t sum = (uint8_t)((id & 0xFFu) + ((id >> 8) & 0xFFu));
    for (uint8_t i = 0; i < 8; ++i) {
        if (i != csum_idx) sum = (uint8_t)(sum + d[i]);
    }
    return sum;
}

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
            // DI_systemStatus (bus mask 0x01): DLC 3..8, valid bus generation, gear = min(d[2] >> 5, 5), per FUN_ram_4815910c
            uint32_t gen0 = can_bus_generation(0);
            if (dlc >= 3 && dlc <= 8 && d != NULL && gen0 != 0) {
                uint8_t g = (uint8_t)(d[2] >> 5);
                if (g > 5) g = 5;
                state.gear = g;
                state.gear_ts_us = ts_us;
                state.gear_gen = gen0;
                state.gear_valid = true;
            }
        } else if (id == 0x293) {
            state.id_293_count++;
            state.id_293_csum_ok = (dlc == 8 && d != NULL && d[7] == tesla_can_checksum(0x293, d, 7));
        } else if (id == 0x399) {
            state.id_399_count++;
            if (dlc >= 1 && d != NULL) {
                state.das_raw_b0 = d[0];
            }
            bool ok = (dlc == 8 && d != NULL && d[7] == tesla_can_checksum(0x399, d, 7));
            state.id_399_csum_ok = ok;
            if (ok) {
                state.das_b3_bit0 = d[3] & 0x01;
                state.das_b3_bit1 = (d[3] >> 1) & 0x01;
                state.das_b3_bit2 = (d[3] >> 2) & 0x01;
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
            uint32_t gen1 = can_bus_generation(1);
            if (dlc >= 1 && d != NULL && gen1 != 0) {
                uint8_t a = d[0] & 0x07;
                uint8_t b = (d[0] >> 3) & 0x03;
                bool valid_31a = (dlc == 8) && ((d[0] & 0x06) == 0) && ((d[0] & 0x10) == 0);
                state.state_31a_a = a;
                state.state_31a_b = b;
                state.state_31a_valid = valid_31a;
                state.state_31a_mode = valid_31a ? ((a == 1 && b == 1) ? 1 : ((a == 0 && b == 0) ? 2 : 0)) : 0;
                state.state_31a_ts_us = ts_us;
                state.state_31a_gen = gen1;
            }
        } else if (id == 0x3FD) {
            state.id_3fd_count++;
        } else if (id == 0x273) {
            state.id_273_count++;
            // Per FUN_ram_4805803c: DLC == 8, bit0 of payload byte 5 (param_2 + 10), 2500ms generation-scoped window
            uint32_t gen1 = can_bus_generation(1);
            if (dlc == 8 && d != NULL && gen1 != 0) {
                uint8_t bit = d[5] & 0x01;
                if (state.bit_273_valid && state.bit_273_gen == gen1 &&
                    (ts_us - state.bit_273_ts_us) < 2500000 && bit != state.bit_273) {
                    state.edge_273_count++;
                }
                state.bit_273 = bit;
                state.bit_273_ts_us = ts_us;
                state.bit_273_gen = gen1;
                state.bit_273_valid = true;
            }
        } else if (id == 0x3C2) {
            state.id_3c2_count++;
        }
    } else if (bus == 2) {
        if (id == 0x3FD) {
            state.id_3fd_count++;
        } else if (id == 0x286) {
            state.id_286_count++;
            bool ok = (dlc == 8 && d != NULL && d[0] == tesla_can_checksum(0x286, d, 0));
            state.id_286_csum_ok = ok;
            if (ok) {
                state.state_286_nibble = (uint8_t)((d[3] >> 1) & 0x0F);
            }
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
    int64_t now_us = esp_timer_get_time();
    uint32_t gen0 = can_bus_generation(0);
    uint32_t gen1 = can_bus_generation(1);
    snap.gear_valid = snap.gear_valid && snap.gear_gen != 0 && snap.gear_gen == gen0 &&
                      (now_us - snap.gear_ts_us) <= 300000;
    snap.state_31a_valid = snap.state_31a_valid && snap.state_31a_gen != 0 && snap.state_31a_gen == gen1 &&
                           (now_us - snap.state_31a_ts_us) <= 500000;
    snap.bit_273_valid = snap.bit_273_valid && snap.bit_273_gen != 0 && snap.bit_273_gen == gen1 &&
                         (now_us - snap.bit_273_ts_us) <= 2500000;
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

    char body[1024];
    snprintf(body, sizeof(body),
        "{\"ok\":true,\"canTxAllowed\":%s,\"gearValid\":%s,\"gear\":%u,\"gearName\":\"%s\","
        "\"state31aValid\":%s,\"state31aA\":%u,\"state31aB\":%u,\"state31aMode\":%u,"
        "\"bit273Valid\":%s,\"bit273\":%u,\"edge273Count\":%lu,"
        "\"id293CsumOk\":%s,\"id399CsumOk\":%s,\"dasB3Bits\":[%u,%u,%u],"
        "\"id286CsumOk\":%s,\"state286Nibble\":%u,"
        "\"lastFrameAgeMs\":%lu,\"counts\":{\"id118\":%lu,\"id293\":%lu,\"id31a\":%lu,\"id399\":%lu,"
        "\"id3f5\":%lu,\"id3fd\":%lu,\"id273\":%lu,\"id3c2\":%lu,\"id286\":%lu},"
        "\"dasRawB0\":%u,\"lightingB0\":%u}",
        can_bus_tx_allowed() ? "true" : "false",
        s.gear_valid ? "true" : "false", (unsigned)s.gear, gear_name(s.gear_valid, s.gear),
        s.state_31a_valid ? "true" : "false", (unsigned)s.state_31a_a,
        (unsigned)s.state_31a_b, (unsigned)s.state_31a_mode,
        s.bit_273_valid ? "true" : "false", (unsigned)s.bit_273, (unsigned long)s.edge_273_count,
        s.id_293_csum_ok ? "true" : "false", s.id_399_csum_ok ? "true" : "false",
        (unsigned)s.das_b3_bit0, (unsigned)s.das_b3_bit1, (unsigned)s.das_b3_bit2,
        s.id_286_csum_ok ? "true" : "false", (unsigned)s.state_286_nibble,
        (unsigned long)age_ms, (unsigned long)s.id_118_count, (unsigned long)s.id_293_count,
        (unsigned long)s.id_31a_count, (unsigned long)s.id_399_count, (unsigned long)s.id_3f5_count,
        (unsigned long)s.id_3fd_count, (unsigned long)s.id_273_count, (unsigned long)s.id_3c2_count,
        (unsigned long)s.id_286_count, (unsigned)s.das_raw_b0, (unsigned)s.lighting_b0);

    httpd_resp_set_type(request, "application/json");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    return httpd_resp_sendstr(request, body);
}
