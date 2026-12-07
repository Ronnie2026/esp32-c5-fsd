#!/usr/bin/env python3
"""Native host-compiled C unit tests for real firmware-rebuild/main/*.c files.

Unlike the Python-only simulation scripts, this harness compiles the actual C
source files (can_tx_encoder.c, can_helpers.c, can_gateway.c, board_error_log.c)
with the host C compiler (`cc`) in a temporary directory using thin ESP-IDF
stubs and executes bit-exact assertions against the compiled C object code.
"""

from __future__ import annotations

import pathlib
import shutil
import subprocess
import tempfile
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
MAIN_DIR = ROOT / "main"

STUB_HEADERS = {
    "esp_err.h": """
#pragma once
#include <stdint.h>
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL -1
#define ESP_ERR_INVALID_ARG 0x102
#define ESP_ERR_INVALID_STATE 0x103
#define ESP_ERR_NOT_SUPPORTED 0x106
""",
    "esp_attr.h": "#pragma once\n#define IRAM_ATTR\n",
    "esp_log.h": """
#pragma once
#include <stdarg.h>
typedef int (*vprintf_like_t)(const char *, va_list);
static inline vprintf_like_t esp_log_set_vprintf(vprintf_like_t func) { (void)func; return 0; }
#define ESP_LOGI(tag, fmt, ...) ((void)0)
#define ESP_LOGW(tag, fmt, ...) ((void)0)
#define ESP_LOGE(tag, fmt, ...) ((void)0)
""",
    "esp_timer.h": """
#pragma once
#include <stdint.h>
extern int64_t g_mock_now_us;
static inline int64_t esp_timer_get_time(void) { return g_mock_now_us; }
""",
    "esp_spiffs.h": """
#pragma once
#include <stdbool.h>
static inline bool esp_spiffs_mounted(const char *label) { (void)label; return false; }
""",
    "esp_twai_types.h": """
#pragma once
#include <stdint.h>
typedef struct {
    struct {
        uint32_t id;
        uint8_t dlc;
        uint8_t ide;
        uint8_t rtr;
    } header;
    uint8_t *buffer;
} twai_frame_t;
""",
    "esp_netif.h": "#pragma once\ntypedef struct esp_netif_obj esp_netif_t;\n",
    "esp_http_server.h": """
#pragma once
#include "esp_err.h"
#include <stddef.h>
#include <sys/types.h>
typedef void *httpd_handle_t;
typedef struct httpd_req {
    int method;
    size_t content_len;
} httpd_req_t;
#define HTTP_GET 1
#define HTTP_POST 3
#define HTTPD_500_INTERNAL_SERVER_ERROR "500 Internal Server Error"
static inline esp_err_t httpd_resp_set_status(httpd_req_t *r, const char *s) { (void)r; (void)s; return 0; }
static inline esp_err_t httpd_resp_set_type(httpd_req_t *r, const char *t) { (void)r; (void)t; return 0; }
static inline esp_err_t httpd_resp_set_hdr(httpd_req_t *r, const char *k, const char *v) { (void)r; (void)k; (void)v; return 0; }
static inline esp_err_t httpd_resp_sendstr(httpd_req_t *r, const char *s) { (void)r; (void)s; return 0; }
static inline esp_err_t httpd_resp_send_chunk(httpd_req_t *r, const char *b, ssize_t l) { (void)r; (void)b; (void)l; return 0; }
static inline esp_err_t httpd_resp_send_err(httpd_req_t *r, const char *c, const char *m) { (void)r; (void)c; (void)m; return 0; }
static inline size_t httpd_req_get_url_query_len(httpd_req_t *r) { (void)r; return 0; }
static inline esp_err_t httpd_req_get_url_query_str(httpd_req_t *r, char *b, size_t l) { (void)r; (void)b; (void)l; return -1; }
static inline esp_err_t httpd_query_key_value(const char *q, const char *k, char *v, size_t l) { (void)q; (void)k; (void)v; (void)l; return -1; }
""",
    "freertos/FreeRTOS.h": """
#pragma once
#include <stdint.h>
typedef int BaseType_t;
typedef uint32_t TickType_t;
typedef int portMUX_TYPE;
#define pdFALSE 0
#define pdTRUE 1
#define portMUX_INITIALIZER_UNLOCKED 0
#define pdMS_TO_TICKS(ms) (ms)
#define taskENTER_CRITICAL(x) ((void)(x))
#define taskEXIT_CRITICAL(x) ((void)(x))
#define taskENTER_CRITICAL_ISR(x) ((void)(x))
#define taskEXIT_CRITICAL_ISR(x) ((void)(x))
#define portYIELD_FROM_ISR() ((void)0)
static inline BaseType_t xPortInIsrContext(void) { return 0; }
""",
    "freertos/task.h": """
#pragma once
#include "freertos/FreeRTOS.h"
typedef void *TaskHandle_t;
static inline BaseType_t xTaskCreate(void (*fn)(void *), const char *n, uint32_t s, void *p, int pr, TaskHandle_t *h) {
    (void)fn; (void)n; (void)s; (void)p; (void)pr;
    if (h) *h = (TaskHandle_t)1;
    return 1;
}
static inline void xTaskNotifyGive(TaskHandle_t h) { (void)h; }
static inline uint32_t ulTaskNotifyTake(BaseType_t c, TickType_t w) { (void)c; (void)w; return 0; }
""",
    "freertos/queue.h": """
#pragma once
#include "freertos/FreeRTOS.h"
typedef void *QueueHandle_t;
typedef int StaticQueue_t;
static inline QueueHandle_t xQueueCreateStatic(uint32_t d, uint32_t sz, uint8_t *s, StaticQueue_t *b) {
    (void)d; (void)sz; (void)s; (void)b; return (QueueHandle_t)1;
}
static inline BaseType_t xQueueSendFromISR(QueueHandle_t q, const void *i, BaseType_t *w) {
    (void)q; (void)i; (void)w; return 1;
}
static inline BaseType_t xQueueReceive(QueueHandle_t q, void *i, TickType_t w) {
    (void)q; (void)i; (void)w; return 0;
}
""",
    "freertos/semphr.h": """
#pragma once
#include "freertos/FreeRTOS.h"
typedef void *SemaphoreHandle_t;
static inline SemaphoreHandle_t xSemaphoreCreateMutex(void) { return (SemaphoreHandle_t)1; }
static inline BaseType_t xSemaphoreTake(SemaphoreHandle_t m, TickType_t w) { (void)m; (void)w; return 1; }
static inline void xSemaphoreGive(SemaphoreHandle_t m) { (void)m; }
""",
}

C_HARNESS = r"""
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "can_bus.h"
#include "can_tx_encoder.h"
#include "can_helpers.h"
#include "can_gateway.h"
#include "board_error_log.h"
#include "fsd_dnd_sm.h"
#include "management_auth.h"
#include "management_network.h"

int64_t g_mock_now_us = 1000000LL;
bool g_mock_tx_allowed = false;
uint32_t g_mock_tx_calls = 0;
uint32_t g_mock_gen[CAN_BUS_COUNT] = {1u, 1u, 1u};

bool can_bus_tx_allowed(void) { return g_mock_tx_allowed; }
bool can_bus_is_quiesced(void) { return false; }
uint32_t can_bus_generation(uint8_t bus) { return bus < CAN_BUS_COUNT ? g_mock_gen[bus] : 0u; }
esp_err_t can_bus_transmit(uint8_t bus, uint32_t id, bool ide, const uint8_t *data, uint8_t dlc, int timeout_ms) {
    (void)bus; (void)id; (void)ide; (void)data; (void)dlc; (void)timeout_ms;
    g_mock_tx_calls++;
    return g_mock_tx_allowed ? ESP_OK : ESP_ERR_NOT_SUPPORTED;
}
void can_bus_register_rx_tap(can_rx_tap_cb_t cb) { (void)cb; }
bool management_request_is_local(httpd_req_t *r) { (void)r; return true; }
bool management_auth_is_authenticated(httpd_req_t *r) { (void)r; return false; }

static uint8_t c0_sum(const uint8_t *d) {
    uint8_t s = 0xC0u;
    for (int i = 0; i < 7; ++i) s = (uint8_t)(s + d[i]);
    return s;
}

int main(void) {
    int checks = 0;

    // 1. Real C can_tx_rewrite_frame(): Bus 0 (0x350, 0x439, 0x43A) & Listen-Only gate
    can_tx_frame_t in = { .id = 0x350u, .dlc = 8u, .bus = 0u, .data = {0, 0, 0x04, 0, 0, 0, 0, 0} };
    can_tx_frame_t out;
    assert(can_tx_rewrite_frame(&in, &out, CAN_TX_ACTION_PRIMARY));
    assert(out.data[2] == 0x00u);
    assert(can_tx_submit_rewritten(&in, CAN_TX_ACTION_PRIMARY, 5) == ESP_ERR_INVALID_STATE);
    assert(g_mock_tx_calls == 0u);
    checks += 3;

    // Bus 1 0x3A1 rolling counter + checksum verification
    can_tx_frame_t f3a1 = { .id = 0x3A1u, .dlc = 8u, .bus = 1u, .data = {0x00, 0x11, 0x22, 0x00, 0x03, 0x44, 0x25, 0x00} };
    f3a1.data[7] = c0_sum(f3a1.data);
    assert(can_tx_rewrite_frame(&f3a1, &out, 0x07u));
    assert(out.data[0] == 0x80u);
    assert(out.data[3] == 0xC0u);
    assert(out.data[4] == 0x00u);
    assert(out.data[6] == 0x35u);
    assert(out.data[7] == c0_sum(out.data));
    // Bad checksum must reject
    f3a1.data[7] ^= 0x01u;
    assert(!can_tx_rewrite_frame(&f3a1, &out, 0x07u));
    checks += 7;

    // Bus 1 0x102, 0x3C2, 0x36B
    can_tx_frame_t f102 = { .id = 0x102u, .dlc = 8u, .bus = 1u, .data = {0xF0, 0x3F, 0x03, 0, 0, 0, 0, 0} };
    assert(!can_tx_rewrite_frame(&f102, &out, CAN_TX_ACTION_PRIMARY));
    assert(can_tx_rewrite_frame(&f102, &out, CAN_TX_ACTION_TERTIARY));
    assert(out.data[0] == 0xF2u && out.data[1] == 0xBFu && out.data[2] == 0x00u);
    checks += 3;

    // 2. Real C can_helper_3ee_process(): verify bit7 set on data[3], data[4] UNTOUCHED!
    can_helpers_init();
    uint8_t d2f8[8] = {0, 0, 0, 0, 0, 0, 16, 0}; // 16 * 5 = 80 kph
    assert(!can_helper_3ee_process(0, 0x2F8u, 8, d2f8, 1000000LL, true, 60, &out));
    uint8_t d3ee[8] = {0x00, 0x10, 0x20, 0x01, 0x40, 0x00, 0x00, 0x80};
    assert(can_helper_3ee_process(0, 0x3EEu, 8, d3ee, 1050000LL, true, 60, &out));
    assert(out.data[3] == (uint8_t)((((20u + 0x1Eu) * 2u) | 0x01u) | 0x80u));
    assert(out.data[4] == 0x40u); // MUST remain 0x40 (previous bug corrupted this to 0xC0)
    assert(out.data[5] == 0x41u);
    assert(out.data[6] == 0x02u);
    assert(out.data[7] == (34u | 0x80u));
    checks += 7;

    // Real C 0x346 3-sample debounce
    uint8_t d346[8] = {0};
    uint8_t seq[6] = {2, 2, 4, 4, 4, 1};
    for (int i = 0; i < 6; ++i) {
        d346[0] = (uint8_t)(seq[i] << 4);
        can_helper_346_process(0, 0x346u, 8, d346, 2000000LL + i * 20000LL);
    }
    can_helpers_state_t hs = can_helpers_snapshot();
    assert(hs.state_346_confirmed && hs.state_346_raw == 4u && hs.state_346_mapped == 2u);
    checks += 1;

    // 3. Real C can_gateway_slot_for() 24-slot table parity
    assert(can_gateway_slot_for(0, 0x3EEu) == 3);
    assert(can_gateway_slot_for(0, 0x3E8u) == 4);
    assert(can_gateway_slot_for(1, 0x213u) == 3);
    assert(can_gateway_slot_for(2, 0x399u) == 4);
    assert(can_gateway_slot_for(2, 0x12Bu) == 5);
    assert(can_gateway_slot_for(2, 0x3EEu) == -1);
    checks += 6;

    // 4. Real C board_error_log_capture_line() level filter + ring buffer
    board_error_log_clear_all();
    board_error_log_capture_line("I (100) tag: info ignored\n", 26);
    board_error_log_capture_line("W (101) tag: warn captured\n", 27);
    board_error_log_capture_line("\x1b[0;31mE (102) tag: err captured\x1b[0m\n", 37);
    char rbuf[256];
    size_t rn = board_error_log_read_ram(rbuf, sizeof(rbuf));
    assert(rn > 0);
    assert(strstr(rbuf, "info ignored") == NULL);
    assert(strstr(rbuf, "warn captured") != NULL);
    assert(strstr(rbuf, "err captured") != NULL);
    board_error_log_stats_t est = board_error_log_stats();
    assert(est.captured_lines == 2u);
    checks += 5;

    // 5. Real C fsd_dnd_sm.c (FUN_ram_4805a48c / 4807cbd2 / 48113b22)
    fsd_dnd_sm_ctx_t dctx;
    fsd_dnd_sm_init(&dctx);
    fsd_dnd_sm_input_t din = {
        .now_ms = 1000u, .das_active = false, .steer_present = false, .dir_ready = false,
        .can_ok = true, .tx_confirmed = true, .mode_enabled = true,
        .dir_choice = 0u, .period_min_ms = 849u, .period_max_ms = 1520u, .rand_seed = 3u,
    };
    fsd_dnd_sm_output_t dout = fsd_dnd_calc_step(&dctx, &din);
    assert(dout.action == 0u && !dctx.active && !dctx.waiting);

    // Waiting window rounded to 100ms in [1000, 1500]
    din.now_ms = 1100u; din.das_active = true; din.dir_ready = true;
    dout = fsd_dnd_calc_step(&dctx, &din);
    assert(dctx.waiting && dout.window_ms >= 1000u && dout.window_ms <= 1500u && (dout.window_ms % 100u) == 0u);

    // Fault hold when can_ok == false after window expires
    din.now_ms = 3000u; din.can_ok = false;
    dout = fsd_dnd_calc_step(&dctx, &din);
    assert(dctx.fault_hold && dout.reason_code == 4u && dout.action == 0u);

    // Active when can_ok && tx_confirmed && steer_rise
    din.now_ms = 3500u; din.can_ok = true; din.steer_present = true;
    dout = fsd_dnd_calc_step(&dctx, &din);
    assert(dctx.active && dout.action == 1u && dout.val_a == 1u);

    // Mode toggle off -> release action=2, exit_count=1, reason_code=3
    din.now_ms = 3600u; din.mode_enabled = false;
    dout = fsd_dnd_calc_step(&dctx, &din);
    assert(dout.action == 2u && dout.reason_code == 3u && dctx.exit_count == 1u && !dctx.active);

    // 0x3C2 plan gated by tx_allowed
    uint8_t rx3c2[8] = {0x01, 0x00, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00};
    fsd_dnd_0x3c2_plan_t plan;
    fsd_dnd_evaluate_0x3c2(&plan, &dout, rx3c2, true, false);
    assert(plan.latched && !plan.tx_pending);
    fsd_dnd_evaluate_0x3c2(&plan, &dout, rx3c2, true, true);
    assert(plan.latched && plan.tx_pending && plan.byte0_mask == 0x3Fu);

    // Auto-start confirm frames & R->D speed inhibit
    fsd_auto_start_ctx_t actx;
    fsd_auto_start_sm_init(&actx);
    fsd_auto_start_input_t ain = {
        .fsd_activation_enabled = true, .fsd_auto_start_enabled = true,
        .fsd_park_start_enabled = false, .first_p2d_only = true,
        .gear_valid = true, .gear = 1u, .das_valid = true, .das_ap_state = 1u,
        .required_confirm_frames = 3u, .r2d_speed_limit_kph = 15u, .vehicle_speed_kph = 0u,
    };
    assert(fsd_auto_start_sm_step(&actx, &ain) == FSD_AUTO_ARMING);
    ain.gear = 4u;
    assert(fsd_auto_start_sm_step(&actx, &ain) == FSD_AUTO_WAIT_CONFIRM);
    assert(fsd_auto_start_sm_step(&actx, &ain) == FSD_AUTO_WAIT_CONFIRM);
    assert(fsd_auto_start_sm_step(&actx, &ain) == FSD_AUTO_READY);

    // R->D overspeed inhibit
    ain.gear = 2u;
    assert(fsd_auto_start_sm_step(&actx, &ain) == FSD_AUTO_ARMING);
    ain.gear = 4u; ain.vehicle_speed_kph = 20u;
    assert(fsd_auto_start_sm_step(&actx, &ain) == FSD_AUTO_INHIBIT);
    checks += 12;

    // 0x293 autopark rewrite (0x95 csum, d[3] bit0=1, d[6] +0x10)
    can_tx_frame_t f293 = { .id = 0x293u, .dlc = 8u, .bus = 0u, .data = {0x10, 0x20, 0x30, 0x04, 0x08, 0x01, 0x23, 0x00} };
    uint8_t s293 = 0x95u;
    for (int i = 0; i < 7; ++i) s293 = (uint8_t)(s293 + f293.data[i]);
    f293.data[7] = s293;
    can_tx_frame_t out293;
    assert(can_tx_rewrite_0x293_autopark(&f293, &out293));
    assert((out293.data[3] & 0x03u) == 0x01u && out293.data[6] == 0x33u);
    uint8_t chk293 = 0x95u;
    for (int i = 0; i < 7; ++i) chk293 = (uint8_t)(chk293 + out293.data[i]);
    assert(out293.data[7] == chk293);
    f293.data[7] ^= 1u;
    assert(!can_tx_rewrite_0x293_autopark(&f293, &out293));

    // 0x30A seatbelt rewrite (0x0D csum, forces occ=1 & buckle=1, d[6] +0x10)
    can_tx_frame_t f30a = { .id = 0x30Au, .dlc = 8u, .bus = 2u, .data = {0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x45, 0x00} };
    uint8_t s30a = 0x0Du;
    for (int i = 0; i < 7; ++i) s30a = (uint8_t)(s30a + f30a.data[i]);
    f30a.data[7] = s30a;
    can_tx_frame_t out30a;
    assert(can_tx_rewrite_0x30a_seatbelt(&f30a, &out30a));
    assert((out30a.data[0] & 0x1Fu) == 0x09u && out30a.data[6] == 0x55u);
    uint8_t chk30a = 0x0Du;
    for (int i = 0; i < 7; ++i) chk30a = (uint8_t)(chk30a + out30a.data[i]);
    assert(out30a.data[7] == chk30a);
    // Already buckled (occ=1, buckle=1 -> 0x09) should not rewrite
    assert(!can_tx_rewrite_0x30a_seatbelt(&out30a, &out293));
    checks += 7;

    printf("test_c_native_parity: ALL %d native C assertions PASSED\n", checks);
    return 0;
}
"""


def test_p0_source_schemas() -> int:
    vp = (MAIN_DIR / "vehicle_protocol.c").read_text(encoding="utf-8")
    for k in ('\\"formatVersion\\":4', '\\"cachedArchitecture\\":', '\\"active\\":{', '\\"resolved\\":{', '\\"persistence\\":\\"stored\\"'):
        assert k in vp, f"Missing {k} in vehicle_protocol.c"

    vc = (MAIN_DIR / "vehicle_cabin.c").read_text(encoding="utf-8")
    for k in ('\\"ambientEnabled\\":', '\\"fsdCueEnabled\\":', '\\"zones\\":[', '\\"welcomeEnabled\\":', '\\"blindSpotEnabled\\":',
              '\\"occupiedSlot\\":', '\\"emptySlot\\":', '\\"drivers\\":[', '\\"gearUssDistancePreset\\":',
              '\\"fsdEnabled\\":', '\\"fsdParkStartEnabled\\":', '\\"dndScrollEnabled\\":', '\\"dndScrollMode\\":',
              '\\"batteryPreheatEnabled\\":', '\\"batteryPreheatDurationMin\\":', '\\"canbServiceModeEnabled\\":',
              'vehicle_cabin_build_ambient_679_frame', 'vehicle_cabin_send_ambient_679_if_allowed'):
        assert k in vc, f"Missing {k} in vehicle_cabin.c"

    vf = (MAIN_DIR / "vehicle_features.c").read_text(encoding="utf-8")
    for k in ('\\"ownerPersistence\\":', '\\"ramApplied\\":true', '\\"directionSource\\":', '\\"oemFrameCount\\":'):
        assert k in vf, f"Missing {k} in vehicle_features.c"

    wd = (MAIN_DIR / "web_diagnostics.c").read_text(encoding="utf-8")
    for k in ('\\"tempValid\\":', '\\"tempLevel\\":', '\\"chipTempCx10\\":'):
        assert k in wd, f"Missing {k} in web_diagnostics.c"

    mc = (MAIN_DIR / "main.c").read_text(encoding="utf-8")
    for k in ('"/api/logs/errors"', '"/api/logs/errors/clear"', 'board_error_log_init()',
              '"/auth/logout"', '"/device/identity"', '"/cloud/settings/conflicts"',
              '"/api/can/country7ff"', '"/fsd_records"', '"/fsd_records/live"',
              '"/fsd_records/clock"', '"/fsd_records/server/config"',
              '"/fsd_records/server/status"', '"/fsd_records/server/sync"',
              '"/fsd_records/server/test"'):
        assert k in mc, f"Missing {k} in main.c"

    cl = (MAIN_DIR / "can_control_loop.c").read_text(encoding="utf-8")
    for k in ('CAN_CTRL_3C2_CONFIRMING', 'CAN_CTRL_3C2_CONFIRMED', 'CAN_CTRL_3C2_COOLDOWN',
              'flags->fsd_activation_enabled'):
        assert k in cl, f"Missing {k} in can_control_loop.c"

    tc = (MAIN_DIR / "tesla_can.c").read_text(encoding="utf-8")
    for k in ('id == 0x30A', 'id == 0x679', 'id == 0x20E || id == 0x22E',
              'driverSeatbeltConfirmed', 'ambientBrightnessRaw', 'ussFront', 'ussRear'):
        assert k in tc, f"Missing {k} in tesla_can.c"
    return 7


def main() -> int:
    cc = shutil.which("cc") or shutil.which("clang") or shutil.which("gcc")
    if not cc:
        print("FAIL: no host C compiler found", file=sys.stderr)
        return 1

    with tempfile.TemporaryDirectory(prefix="p4_native_test_") as tmp:
        tmp_path = pathlib.Path(tmp)
        inc = tmp_path / "stubs"
        for rel, content in STUB_HEADERS.items():
            target = inc / rel
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_text(content, encoding="utf-8")

        harness = tmp_path / "harness.c"
        harness.write_text(C_HARNESS, encoding="utf-8")
        bin_path = tmp_path / "harness"

        cmd = [
            cc,
            "-std=c11",
            "-Wall",
            "-Wextra",
            "-Werror",
            f"-I{inc}",
            f"-I{MAIN_DIR}",
            str(harness),
            str(MAIN_DIR / "can_tx_encoder.c"),
            str(MAIN_DIR / "can_helpers.c"),
            str(MAIN_DIR / "can_gateway.c"),
            str(MAIN_DIR / "board_error_log.c"),
            str(MAIN_DIR / "fsd_dnd_sm.c"),
            "-o",
            str(bin_path),
        ]
        subprocess.run(cmd, check=True)
        res = subprocess.run([str(bin_path)], check=True, text=True, capture_output=True)
        print(res.stdout.strip())

    schema_checks = test_p0_source_schemas()
    print(f"test_c_native_parity: ALL {schema_checks} P0/P1 source schema checks PASSED")
    return 0


if __name__ == "__main__":
    sys.exit(main())
