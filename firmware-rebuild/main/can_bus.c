#include "can_bus.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "board_boot.h"
#include "board_runtime.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_timer.h"
#include "esp_twai.h"
#include "esp_twai_onchip.h"
#include "firmware_online_status.h"
#include "firmware_upload.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "management_auth.h"
#include "management_network.h"
#include "nvs.h"
#include "station_uplink.h"
#include "system_status.h"

#define TAG "can_bus"
#define CAN_NVS_NS "p4_can"
#define CAN_NOMINAL_BITRATE 500000
#define HOT_ID_CAPACITY 64
#define HOT_WINDOW_MS 1000

typedef struct {
    int tx;
    int rx;
} can_pin_pair_t;

// Hardware pinout extracted from P2.3.0.3 .rodata @ 0x48296b30
static const can_pin_pair_t CAN_PIN_LAYOUTS[3][CAN_BUS_COUNT] = {
    {{2, 3}, {4, 5}, {26, 27}},   // Layout A (active=0, stored=0)
    {{3, 2}, {50, 49}, {31, 30}}, // Layout B (active=1, stored=1)
    {{22, 23}, {27, 32}, {33, 46}}, // Layout C (active=2, stored=3)
};

static const char *const BUS_LOGICAL_NAMES[CAN_BUS_COUNT] = {"TWAI0", "TWAI1", "TWAI2"};

typedef struct {
    twai_node_handle_t node;
    bool installed;
    bool running;
    bool listen_only;
    bool bus_off;
    bool recovering;
    int tx_gpio;
    int rx_gpio;
    uint32_t rx_count;
    uint32_t tx_count;
    uint32_t tx_done_count;
    uint32_t tx_failed_count;
    uint32_t bus_error_count;
    uint32_t arb_lost_count;
    uint32_t bus_off_count;
    uint32_t recovery_count;
    uint32_t error_cb_count;
    uint32_t last_rx_id;
    int64_t last_rx_us;
    uint32_t generation;
    uint32_t raw_error_flags;
} can_bus_state_t;

typedef struct {
    uint8_t bus;
    uint32_t id;
    uint32_t count;
} hot_id_entry_t;

static portMUX_TYPE can_lock = portMUX_INITIALIZER_UNLOCKED;
static uint32_t bus_gen_seq[CAN_BUS_COUNT];
static can_bus_state_t buses[CAN_BUS_COUNT];
static QueueHandle_t rt_tx_queue = NULL;

typedef struct {
    uint8_t bus;
    uint32_t id;
    bool ide;
    uint8_t dlc;
    uint8_t data[8];
    int64_t queued_us;
} can_rt_tx_item_t;
static uint8_t stored_layout = 2; // 0=A, 1=B, 2=Auto, 3=C
static uint8_t active_layout = 0; // 0=A, 1=B, 2=C
static bool quiesced = false;
static bool can_ready = false;
static bool auto_detected = false;
#ifdef CONFIG_P4_ALLOW_UNVERIFIED_CAN_TX
static bool tx_enabled_runtime = true;
#else
static bool tx_enabled_runtime = false;
#endif

#define MAX_RX_TAPS 8
static can_rx_tap_cb_t rx_taps[MAX_RX_TAPS] = {NULL};
static hot_id_entry_t hot_accum[HOT_ID_CAPACITY];
static size_t hot_accum_count = 0;
static hot_id_entry_t hot_snapshot[HOT_ID_CAPACITY];
static size_t hot_snapshot_count = 0;
static uint32_t hot_snapshot_total = 0;
static uint32_t hot_snapshot_ms = 0;
static bool hot_warming_up = true;

static void IRAM_ATTR record_hot_id_isr(uint8_t bus_idx, uint32_t id)
{
    for (size_t i = 0; i < hot_accum_count; ++i) {
        if (hot_accum[i].bus == bus_idx && hot_accum[i].id == id) {
            hot_accum[i].count++;
            return;
        }
    }
    if (hot_accum_count < HOT_ID_CAPACITY) {
        hot_accum[hot_accum_count].bus = bus_idx;
        hot_accum[hot_accum_count].id = id;
        hot_accum[hot_accum_count].count = 1;
        hot_accum_count++;
    }
}

static bool IRAM_ATTR on_twai_rx_done(twai_node_handle_t handle, const twai_rx_done_event_data_t *edata, void *user_ctx)
{
    (void)edata;
    size_t idx = (size_t)(uintptr_t)user_ctx;
    if (idx >= CAN_BUS_COUNT) return false;

    uint8_t data[64];
    twai_frame_t frame = {.buffer = data, .buffer_len = sizeof(data)};
    if (twai_node_receive_from_isr(handle, &frame) == ESP_OK) {
        int64_t now = esp_timer_get_time();
        taskENTER_CRITICAL_ISR(&can_lock);
        buses[idx].rx_count++;
        buses[idx].last_rx_id = frame.header.id;
        buses[idx].last_rx_us = now;
        record_hot_id_isr((uint8_t)idx, frame.header.id);
        taskEXIT_CRITICAL_ISR(&can_lock);
        for (size_t t = 0; t < MAX_RX_TAPS; ++t) {
            can_rx_tap_cb_t tap = rx_taps[t];
            if (tap != NULL) {
                tap((uint8_t)idx, &frame, now);
            }
        }
    }
    return false;
}

static bool IRAM_ATTR on_twai_tx_done(twai_node_handle_t handle, const twai_tx_done_event_data_t *edata, void *user_ctx)
{
    (void)handle;
    size_t idx = (size_t)(uintptr_t)user_ctx;
    if (idx >= CAN_BUS_COUNT) return false;
    taskENTER_CRITICAL_ISR(&can_lock);
    if (edata != NULL && edata->is_tx_success) {
        buses[idx].tx_done_count++;
    } else {
        buses[idx].tx_failed_count++;
    }
    taskEXIT_CRITICAL_ISR(&can_lock);
    return false;
}

static bool IRAM_ATTR on_twai_state_change(twai_node_handle_t handle, const twai_state_change_event_data_t *edata, void *user_ctx)
{
    (void)handle;
    size_t idx = (size_t)(uintptr_t)user_ctx;
    if (idx >= CAN_BUS_COUNT || edata == NULL) return false;
    taskENTER_CRITICAL_ISR(&can_lock);
    buses[idx].bus_off = (edata->new_sta == TWAI_ERROR_BUS_OFF);
    if (edata->new_sta == TWAI_ERROR_BUS_OFF) {
        buses[idx].bus_off_count++;
    } else if (edata->old_sta == TWAI_ERROR_BUS_OFF && edata->new_sta == TWAI_ERROR_ACTIVE) {
        buses[idx].recovering = false;
        buses[idx].recovery_count++;
    }
    taskEXIT_CRITICAL_ISR(&can_lock);
    return false;
}

static bool IRAM_ATTR on_twai_error(twai_node_handle_t handle, const twai_error_event_data_t *edata, void *user_ctx)
{
    (void)handle;
    size_t idx = (size_t)(uintptr_t)user_ctx;
    if (idx >= CAN_BUS_COUNT || edata == NULL) return false;
    taskENTER_CRITICAL_ISR(&can_lock);
    buses[idx].error_cb_count++;
    buses[idx].bus_error_count++;
    buses[idx].raw_error_flags = edata->err_flags.val;
    if (edata->err_flags.arb_lost) {
        buses[idx].arb_lost_count++;
    }
    taskEXIT_CRITICAL_ISR(&can_lock);
    return false;
}

static uint8_t resolve_active_layout(uint8_t stored)
{
    if (stored == 0) return 0; // A
    if (stored == 1) return 1; // B
    if (stored == 3) return 2; // C
    return 0;                  // Auto -> fallback A
}

static const char *active_layout_name(uint8_t act)
{
    switch (act) {
        case 0: return "A";
        case 1: return "B";
        case 2: return "C";
        default: return "Unknown";
    }
}

static const char *stored_layout_name(uint8_t st)
{
    switch (st) {
        case 0: return "A";
        case 1: return "B";
        case 2: return "Auto";
        case 3: return "C";
        default: return "Unknown";
    }
}

static void uninstall_all_buses(void)
{
    for (size_t i = 0; i < CAN_BUS_COUNT; ++i) {
        if (buses[i].installed) {
            if (buses[i].running) {
                twai_node_disable(buses[i].node);
                buses[i].running = false;
            }
            twai_node_delete(buses[i].node);
            buses[i].node = NULL;
            buses[i].installed = false;
            taskENTER_CRITICAL(&can_lock);
            buses[i].generation = 0;
            taskEXIT_CRITICAL(&can_lock);
        }
    }
}

static bool install_and_start_buses(uint8_t layout_idx, bool listen_only)
{
    if (layout_idx >= 3) return false;
    bool any_ok = false;
    for (size_t i = 0; i < CAN_BUS_COUNT; ++i) {
        int tx = CAN_PIN_LAYOUTS[layout_idx][i].tx;
        int rx = CAN_PIN_LAYOUTS[layout_idx][i].rx;
        buses[i].tx_gpio = tx;
        buses[i].rx_gpio = rx;
        buses[i].listen_only = listen_only;

        twai_onchip_node_config_t cfg = {
            .io_cfg = {
                .tx = (gpio_num_t)tx,
                .rx = (gpio_num_t)rx,
                .quanta_clk_out = GPIO_NUM_NC,
                .bus_off_indicator = GPIO_NUM_NC,
            },
            .bit_timing = {.bitrate = CAN_NOMINAL_BITRATE},
            .fail_retry_cnt = -1,
            .tx_queue_depth = 16,
            .flags.enable_listen_only = listen_only ? 1 : 0,
        };
        if (twai_new_node_onchip(&cfg, &buses[i].node) != ESP_OK) {
            ESP_LOGW(TAG, "TWAI%u install failed (TX=%d RX=%d)", (unsigned)i, tx, rx);
            continue;
        }
        twai_event_callbacks_t cbs = {
            .on_tx_done = on_twai_tx_done,
            .on_rx_done = on_twai_rx_done,
            .on_state_change = on_twai_state_change,
            .on_error = on_twai_error,
        };
        twai_node_register_event_callbacks(buses[i].node, &cbs, (void *)(uintptr_t)i);
        buses[i].installed = true;
        if (twai_node_enable(buses[i].node) == ESP_OK) {
            taskENTER_CRITICAL(&can_lock);
            uint32_t gen = ++bus_gen_seq[i];
            if (gen == 0) gen = ++bus_gen_seq[i];
            buses[i].generation = gen;
            buses[i].running = true;
            taskEXIT_CRITICAL(&can_lock);
            any_ok = true;
            ESP_LOGI(TAG, "[P4] TWAI%u %s TX=%d RX=%d bitrate=%lu mode=%s",
                     (unsigned)i, BUS_LOGICAL_NAMES[i], tx, rx,
                     (unsigned long)CAN_NOMINAL_BITRATE, listen_only ? "listen" : "normal");
        }
    }
    return any_ok;
}

static void can_bg_task(void *arg)
{
    (void)arg;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(HOT_WINDOW_MS));
        if (!quiesced) {
            for (size_t i = 0; i < CAN_BUS_COUNT; ++i) {
                if (buses[i].installed && buses[i].running && buses[i].bus_off && !buses[i].recovering) {
                    buses[i].recovering = true;
                    twai_node_recover(buses[i].node);
                }
            }
        }

        // Snapshot and sort hot IDs for the 1s window
        hot_id_entry_t temp[HOT_ID_CAPACITY];
        size_t count = 0;
        taskENTER_CRITICAL(&can_lock);
        count = hot_accum_count;
        if (count > 0) memcpy(temp, hot_accum, count * sizeof(hot_id_entry_t));
        hot_accum_count = 0;
        taskEXIT_CRITICAL(&can_lock);

        for (size_t i = 0; i < count; ++i) {
            for (size_t j = i + 1; j < count; ++j) {
                if (temp[j].count > temp[i].count) {
                    hot_id_entry_t swap = temp[i];
                    temp[i] = temp[j];
                    temp[j] = swap;
                }
            }
        }

        uint32_t total = 0;
        for (size_t i = 0; i < count; ++i) total += temp[i].count;

        uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
        taskENTER_CRITICAL(&can_lock);
        hot_snapshot_count = count;
        if (count > 0) memcpy(hot_snapshot, temp, count * sizeof(hot_id_entry_t));
        hot_snapshot_total = total;
        hot_snapshot_ms = now_ms;
        hot_warming_up = false;
        taskEXIT_CRITICAL(&can_lock);
    }
}

void can_bus_register_rx_tap(can_rx_tap_cb_t cb)
{
    if (cb == NULL) return;
    taskENTER_CRITICAL(&can_lock);
    for (size_t i = 0; i < MAX_RX_TAPS; ++i) {
        if (rx_taps[i] == cb) {
            taskEXIT_CRITICAL(&can_lock);
            return;
        }
        if (rx_taps[i] == NULL) {
            rx_taps[i] = cb;
            taskEXIT_CRITICAL(&can_lock);
            return;
        }
    }
    taskEXIT_CRITICAL(&can_lock);
}

static void can_rt_task(void *arg)
{
    (void)arg;
    can_rt_tx_item_t item;
    for (;;) {
        if (xQueueReceive(rt_tx_queue, &item, portMAX_DELAY) == pdTRUE) {
            if (quiesced || item.bus >= CAN_BUS_COUNT || !buses[item.bus].installed || !buses[item.bus].running) {
                continue;
            }
            twai_frame_t frame = {
                .header = {
                    .id = item.id,
                    .dlc = item.dlc > 8 ? 8 : item.dlc,
                    .ide = item.ide ? 1u : 0u,
                },
                .buffer = item.data,
                .buffer_len = item.dlc > 8 ? 8 : item.dlc,
            };
            taskENTER_CRITICAL(&can_lock);
            buses[item.bus].tx_count++;
            taskEXIT_CRITICAL(&can_lock);
            if (twai_node_transmit(buses[item.bus].node, &frame, 10) != ESP_OK) {
                taskENTER_CRITICAL(&can_lock);
                buses[item.bus].tx_failed_count++;
                taskEXIT_CRITICAL(&can_lock);
            }
        }
    }
}

esp_err_t can_bus_transmit(uint8_t bus, uint32_t id, bool ide, const uint8_t *data, uint8_t dlc, int timeout_ms)
{
    if (quiesced || bus >= CAN_BUS_COUNT || dlc > 8 || (dlc > 0 && data == NULL)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!buses[bus].installed || !buses[bus].running || rt_tx_queue == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!tx_enabled_runtime || buses[bus].listen_only) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    can_rt_tx_item_t item = {
        .bus = bus,
        .id = id,
        .ide = ide,
        .dlc = dlc,
        .queued_us = esp_timer_get_time(),
    };
    if (dlc > 0) memcpy(item.data, data, dlc);
    TickType_t ticks = timeout_ms < 0 ? portMAX_DELAY : pdMS_TO_TICKS(timeout_ms);
    return xQueueSend(rt_tx_queue, &item, ticks) == pdTRUE ? ESP_OK : ESP_ERR_TIMEOUT;
}

static bool probe_auto_layout(uint8_t *detected_out)
{
    for (uint8_t layout = 0; layout < 3; ++layout) {
        uint32_t before = 0;
        if (!install_and_start_buses(layout, true)) {
            uninstall_all_buses();
            continue;
        }
        vTaskDelay(pdMS_TO_TICKS(250));
        taskENTER_CRITICAL(&can_lock);
        for (size_t i = 0; i < CAN_BUS_COUNT; ++i) {
            before += buses[i].rx_count;
            buses[i].rx_count = 0;
        }
        taskEXIT_CRITICAL(&can_lock);
        uninstall_all_buses();
        if (before > 0) {
            *detected_out = layout;
            return true;
        }
    }
    return false;
}

void can_bus_init(void)
{
    nvs_handle_t h;
    if (nvs_open(CAN_NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        uint8_t val = 2;
        if (nvs_get_u8(h, "layout", &val) == ESP_OK && val < 4) {
            stored_layout = val;
        }
        uint8_t tx_val = 0;
        if (nvs_get_u8(h, "tx_enabled", &tx_val) == ESP_OK) {
            tx_enabled_runtime = (tx_val != 0);
        }
        nvs_close(h);
    }
    rt_tx_queue = xQueueCreate(32, sizeof(can_rt_tx_item_t));

    if (stored_layout == 2) {
        uint8_t detected = 0;
        if (probe_auto_layout(&detected)) {
            auto_detected = true;
            active_layout = detected;
        } else {
            auto_detected = false;
            active_layout = 0;
        }
    } else {
        auto_detected = false;
        active_layout = resolve_active_layout(stored_layout);
    }
    bool listen_only = (!tx_enabled_runtime) || (stored_layout == 2 && !auto_detected);

    can_ready = install_and_start_buses(active_layout, listen_only);
    xTaskCreatePinnedToCore(can_rt_task, "can_rt", 4096, NULL, 6, NULL, 1);
    xTaskCreatePinnedToCore(can_bg_task, "can_bg", 4096, NULL, 3, NULL, 0);
    ESP_LOGI(TAG, "[P4] CAN setup complete; profile=p4c5-integrated-sn65hvd230-x3 layout=%s mode=%s",
             active_layout_name(active_layout), listen_only ? "listen-only" : "normal");
}

bool can_bus_quiesce(void)
{
    if (quiesced) return true;
    for (size_t i = 0; i < CAN_BUS_COUNT; ++i) {
        if (buses[i].installed && buses[i].running) {
            if (twai_node_disable(buses[i].node) != ESP_OK) return false;
            buses[i].running = false;
        }
    }
    quiesced = true;
    return true;
}

bool can_bus_restore(void)
{
    if (!quiesced && can_ready) return true;
    uninstall_all_buses();
    active_layout = resolve_active_layout(stored_layout);
    bool listen_only = (!tx_enabled_runtime) || (stored_layout == 2 && !auto_detected);
    can_ready = install_and_start_buses(active_layout, listen_only);
    quiesced = false;
    return can_ready;
}

bool can_bus_is_quiesced(void)
{
    return quiesced;
}

uint8_t can_bus_active_layout(void)
{
    return active_layout;
}

uint32_t can_bus_generation(uint8_t bus)
{
    if (bus >= CAN_BUS_COUNT) return 0;
    return buses[bus].generation;
}

bool can_bus_tx_allowed(void)
{
    return tx_enabled_runtime;
}

static esp_err_t send_json(httpd_req_t *request, const char *status, const char *body)
{
    esp_err_t error = httpd_resp_set_status(request, status);
    if (error == ESP_OK) error = httpd_resp_set_type(request, "application/json");
    if (error == ESP_OK) error = httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    return error == ESP_OK ? httpd_resp_sendstr(request, body) : error;
}

static size_t format_pin_layout_json(char *buf, size_t cap, const char *persistence)
{
    const char *src = stored_layout != 2 ? "manual"
        : !auto_detected ? "fallback_a"
        : active_layout == 0 ? "auto_a"
        : active_layout == 1 ? "auto_b" : "auto_c";
    bool confirmed = (stored_layout != 2) || auto_detected;
    size_t pos = 0;
    pos += (size_t)snprintf(buf + pos, cap - pos,
        "{\"ok\":true,\"active\":%u,\"name\":\"%s\",\"layout\":%u,\"storedName\":\"%s\","
        "\"confirmed\":%s,\"detected\":%s,\"source\":\"%s\",\"pendingRestart\":false,\"pins\":[",
        (unsigned)active_layout, active_layout_name(active_layout),
        (unsigned)stored_layout, stored_layout_name(stored_layout),
        confirmed ? "true" : "false", auto_detected ? "true" : "false", src);
    for (size_t i = 0; i < CAN_BUS_COUNT && pos < cap; ++i) {
        pos += (size_t)snprintf(buf + pos, cap - pos, "%s{\"tx\":%d,\"rx\":%d}",
                                i == 0 ? "" : ",",
                                CAN_PIN_LAYOUTS[active_layout][i].tx,
                                CAN_PIN_LAYOUTS[active_layout][i].rx);
    }
    if (persistence != NULL) {
        pos += (size_t)snprintf(buf + pos, cap - pos, "],\"persistence\":\"%s\"}", persistence);
    } else {
        pos += (size_t)snprintf(buf + pos, cap - pos, "]}");
    }
    return pos;
}

esp_err_t can_pin_layout_handler(httpd_req_t *request)
{
    if (request->method == HTTP_GET) {
        char body[384];
        size_t len = format_pin_layout_json(body, sizeof(body), NULL);
        if (len >= sizeof(body)) {
            return send_json(request, "500 Internal Server Error", "{\"ok\":false,\"error\":\"response_unavailable\"}");
        }
        return send_json(request, "200 OK", body);
    }

    if (!management_request_is_local(request)) {
        return send_json(request, "403 Forbidden", "{\"ok\":false,\"error\":\"unexpected_origin\"}");
    }
    if (!management_auth_is_authenticated(request)) {
        return send_json(request, "401 Unauthorized", "{\"ok\":false,\"error\":\"auth_required\"}");
    }
    if (firmware_upload_busy() || firmware_online_busy()) {
        return send_json(request, "409 Conflict", "{\"ok\":false,\"error\":\"ota_busy\"}");
    }

    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t state;
    if (running != NULL && esp_ota_get_state_partition(running, &state) == ESP_OK &&
        state == ESP_OTA_IMG_PENDING_VERIFY) {
        return send_json(request, "409 Conflict", "{\"ok\":false,\"error\":\"boot_validation_pending\"}");
    }

    char query[64] = {0}, val_str[8] = {0};
    if (httpd_req_get_url_query_len(request) > 0 &&
        httpd_req_get_url_query_len(request) < sizeof(query) &&
        httpd_req_get_url_query_str(request, query, sizeof(query)) == ESP_OK) {
        httpd_query_key_value(query, "layout", val_str, sizeof(val_str));
    } else if (request->content_len > 0 && request->content_len < sizeof(query)) {
        int r = httpd_req_recv(request, query, request->content_len);
        if (r > 0) {
            query[r] = '\0';
            httpd_query_key_value(query, "layout", val_str, sizeof(val_str));
        }
    }

    if (strlen(val_str) != 1 || val_str[0] < '0' || val_str[0] > '3') {
        return send_json(request, "400 Bad Request", "{\"ok\":false,\"error\":\"invalid_layout\"}");
    }
    uint8_t new_layout = (uint8_t)(val_str[0] - '0');

    if (!can_bus_quiesce()) {
        can_bus_restore();
        return send_json(request, "503 Service Unavailable", "{\"ok\":false,\"error\":\"can_quiesce\"}");
    }

    nvs_handle_t h;
    esp_err_t err = nvs_open(CAN_NVS_NS, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_set_u8(h, "layout", new_layout);
        if (err == ESP_OK) err = nvs_commit(h);
        nvs_close(h);
    }
    if (err != ESP_OK) {
        bool restored = can_bus_restore();
        return send_json(request, restored ? "500 Internal Server Error" : "503 Service Unavailable",
                         restored ? "{\"ok\":false,\"error\":\"flash_write\"}"
                                  : "{\"ok\":false,\"error\":\"can_restore\",\"saved\":false}");
    }

    stored_layout = new_layout;
    if (!can_bus_restore()) {
        return send_json(request, "503 Service Unavailable", "{\"ok\":false,\"error\":\"can_restore\",\"saved\":true}");
    }

    char body[400];
    size_t len = format_pin_layout_json(body, sizeof(body), "stored");
    if (len >= sizeof(body)) {
        return send_json(request, "500 Internal Server Error", "{\"ok\":false,\"error\":\"response_unavailable\"}");
    }
    return send_json(request, "200 OK", body);
}

esp_err_t can_diag_handler(httpd_req_t *request)
{
    char *buf = heap_caps_malloc(2048, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (buf == NULL) buf = malloc(2048);
    if (buf == NULL) {
        return send_json(request, "503 Service Unavailable", "{\"ok\":false,\"error\":\"can_diag_buffer_unavailable\"}");
    }

    int64_t now_us = esp_timer_get_time();
    uint32_t cap_ms = (uint32_t)(now_us / 1000);
    size_t pos = 0;
    pos += (size_t)snprintf(buf + pos, 2048 - pos,
        "{\"ok\":true,\"schemaVersion\":1,\"capturedAtMs\":%lu,\"profile\":\"p4c5-integrated-sn65hvd230-x3\","
        "\"driver\":\"twai_node\",\"selectedProtocol\":14,\"selectedProtocolName\":\"V14\","
        "\"nominalBitrate\":%lu,\"quiesced\":%s,\"canTxAllowed\":%s,\"buses\":[",
        (unsigned long)cap_ms, (unsigned long)CAN_NOMINAL_BITRATE,
        quiesced ? "true" : "false", can_bus_tx_allowed() ? "true" : "false");

    for (size_t i = 0; i < CAN_BUS_COUNT && pos < 1900; ++i) {
        can_bus_state_t snap;
        taskENTER_CRITICAL(&can_lock);
        snap = buses[i];
        taskEXIT_CRITICAL(&can_lock);

        twai_node_status_t st = {0};
        twai_node_record_t rec = {0};
        if (snap.installed) {
            twai_node_get_info(snap.node, &st, &rec);
        }
        uint32_t last_rx_age_ms = snap.last_rx_us > 0 ? (uint32_t)((now_us - snap.last_rx_us) / 1000) : 0;

        pos += (size_t)snprintf(buf + pos, 2048 - pos,
            "%s{\"bus\":%u,\"logicalName\":\"%s\",\"txGpio\":%d,\"rxGpio\":%d,"
            "\"nominalBitrate\":%lu,\"running\":%s,\"listenOnly\":%s,\"busOff\":%s,"
            "\"recovering\":%s,\"rxCount\":%lu,\"txCount\":%lu,\"txDoneCount\":%lu,"
            "\"txFailedCount\":%lu,\"busErrorCount\":%lu,\"arbitrationLostCount\":%lu,"
            "\"busOffCount\":%lu,\"recoveryCount\":%lu,\"rxErrorCounter\":%u,\"txErrorCounter\":%u,"
            "\"lastRxId\":%lu,\"lastRawRxAgeMs\":%lu,\"rawErrorFlags\":%lu}",
            i == 0 ? "" : ",", (unsigned)i, BUS_LOGICAL_NAMES[i], snap.tx_gpio, snap.rx_gpio,
            (unsigned long)CAN_NOMINAL_BITRATE, snap.running ? "true" : "false",
            snap.listen_only ? "true" : "false", snap.bus_off ? "true" : "false",
            snap.recovering ? "true" : "false", (unsigned long)snap.rx_count,
            (unsigned long)snap.tx_count, (unsigned long)snap.tx_done_count,
            (unsigned long)snap.tx_failed_count, (unsigned long)rec.bus_err_num,
            (unsigned long)snap.arb_lost_count, (unsigned long)snap.bus_off_count,
            (unsigned long)snap.recovery_count, (unsigned)st.rx_error_count,
            (unsigned)st.tx_error_count, (unsigned long)snap.last_rx_id,
            (unsigned long)last_rx_age_ms, (unsigned long)snap.raw_error_flags);
    }
    snprintf(buf + pos, 2048 - pos, "]}");

    esp_err_t res = send_json(request, "200 OK", buf);
    free(buf);
    return res;
}

esp_err_t can_hot_ids_handler(httpd_req_t *request)
{
    char *buf = heap_caps_malloc(4096, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (buf == NULL) buf = malloc(4096);
    if (buf == NULL) {
        return send_json(request, "503 Service Unavailable", "{\"ok\":false,\"error\":\"can_hot_ids_buffer_unavailable\"}");
    }

    hot_id_entry_t snap[HOT_ID_CAPACITY];
    size_t count;
    uint32_t total;
    uint32_t cap_ms;
    bool warming;
    taskENTER_CRITICAL(&can_lock);
    count = hot_snapshot_count;
    if (count > 0) memcpy(snap, hot_snapshot, count * sizeof(hot_id_entry_t));
    total = hot_snapshot_total;
    cap_ms = hot_snapshot_ms;
    warming = hot_warming_up;
    taskEXIT_CRITICAL(&can_lock);

    size_t pos = 0;
    pos += (size_t)snprintf(buf + pos, 4096 - pos,
        "{\"ok\":true,\"schemaVersion\":1,\"windowMs\":%u,\"capturedAtMs\":%lu,"
        "\"warmingUp\":%s,\"activeIdCount\":%zu,\"totalRateTenths\":%lu,\"ids\":[",
        HOT_WINDOW_MS, (unsigned long)cap_ms, warming ? "true" : "false",
        count, (unsigned long)(total * 10));

    size_t limit = count > 32 ? 32 : count;
    for (size_t i = 0; i < limit && pos < 3950; ++i) {
        uint32_t rate_tenths = snap[i].count * 10;
        uint32_t share_permille = total > 0 ? (uint32_t)(((uint64_t)snap[i].count * 1000) / total) : 0;
        pos += (size_t)snprintf(buf + pos, 4096 - pos,
            "%s{\"bus\":%u,\"logicalName\":\"%s\",\"id\":%lu,\"count\":%lu,\"rateTenths\":%lu,\"sharePermille\":%lu}",
            i == 0 ? "" : ",", (unsigned)snap[i].bus, BUS_LOGICAL_NAMES[snap[i].bus],
            (unsigned long)snap[i].id, (unsigned long)snap[i].count,
            (unsigned long)rate_tenths, (unsigned long)share_permille);
    }
    snprintf(buf + pos, 4096 - pos, "]}");

    esp_err_t res = send_json(request, "200 OK", buf);
    free(buf);
    return res;
}

esp_err_t can_status_handler(httpd_req_t *request)
{
    station_uplink_status_t st = station_uplink_status();
    uint32_t total_rx = 0;
    bool any_running = false;
    taskENTER_CRITICAL(&can_lock);
    for (size_t i = 0; i < CAN_BUS_COUNT; ++i) {
        total_rx += buses[i].rx_count;
        if (buses[i].running) any_running = true;
    }
    taskEXIT_CRITICAL(&can_lock);

    char body[512];
    snprintf(body, sizeof(body),
        "{\"ok\":true,\"firmwareVersion\":\"%s\",\"bootSessionId\":\"%s\",\"uptimeMs\":%lu,"
        "\"canReady\":%s,\"canRunning\":%s,\"quiesced\":%s,\"pinLayout\":%u,\"pinLayoutName\":\"%s\","
        "\"rxCount\":%lu,\"wifiConnected\":%s,\"otaBusy\":%s}",
        REBUILT_FIRMWARE_VERSION, board_boot_session_id(),
        (unsigned long)(esp_timer_get_time() / 1000),
        can_ready ? "true" : "false", any_running ? "true" : "false", quiesced ? "true" : "false",
        (unsigned)active_layout, active_layout_name(active_layout), (unsigned long)total_rx,
        (st.associated && st.ip.addr != 0) ? "true" : "false",
        (firmware_upload_busy() || firmware_online_busy()) ? "true" : "false");
    return send_json(request, "200 OK", body);
}

esp_err_t can_runtime_status_handler(httpd_req_t *request)
{
    board_runtime_status_t rt = board_runtime_read();
    size_t free_internal = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    size_t min_internal = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    size_t free_psram = heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);

    char body[512];
    snprintf(body, sizeof(body),
        "{\"ok\":true,\"uptimeMs\":%lu,\"canReady\":%s,\"quiesced\":%s,"
        "\"freeInternal\":%zu,\"minInternal\":%zu,\"freePsram\":%zu,"
        "\"cpu0Tenths\":%u,\"cpu1Tenths\":%u,\"taskCount\":%u}",
        (unsigned long)(esp_timer_get_time() / 1000),
        can_ready ? "true" : "false", quiesced ? "true" : "false",
        free_internal, min_internal, free_psram,
        rt.core0_tenths, rt.core1_tenths, rt.task_count);
    return send_json(request, "200 OK", body);
}

esp_err_t can_tx_switch_handler(httpd_req_t *request)
{
    if (request->method == HTTP_POST) {
        if (!management_request_is_local(request)) {
            return send_json(request, "403 Forbidden", "{\"ok\":false,\"error\":\"unexpected_origin\"}");
        }
        if (!management_auth_is_authenticated(request)) {
            return send_json(request, "401 Unauthorized", "{\"ok\":false,\"error\":\"auth_required\"}");
        }
        char params[128] = {0}, val_str[16] = {0};
        if (request->content_len > 0 && request->content_len < sizeof(params)) {
            int r = httpd_req_recv(request, params, request->content_len);
            if (r <= 0) {
                return send_json(request, "400 Bad Request", "{\"ok\":false,\"error\":\"invalid_request\"}");
            }
            params[r] = '\0';
        } else if (httpd_req_get_url_query_len(request) > 0 &&
                   httpd_req_get_url_query_len(request) < sizeof(params)) {
            httpd_req_get_url_query_str(request, params, sizeof(params));
        }
        if (httpd_query_key_value(params, "enabled", val_str, sizeof(val_str)) != ESP_OK) {
            return send_json(request, "400 Bad Request", "{\"ok\":false,\"error\":\"missing_enabled\"}");
        }
        bool next_tx = (strcmp(val_str, "1") == 0 || strcmp(val_str, "true") == 0 || strcmp(val_str, "on") == 0);
        nvs_handle_t h;
        if (nvs_open(CAN_NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
            nvs_set_u8(h, "tx_enabled", next_tx ? 1 : 0);
            nvs_commit(h);
            nvs_close(h);
        }
        tx_enabled_runtime = next_tx;
        if (!quiesced) {
            uninstall_all_buses();
            bool listen_only = (!tx_enabled_runtime) || (stored_layout == 2 && !auto_detected);
            can_ready = install_and_start_buses(active_layout, listen_only);
        }
    }

    bool listen_only = (!tx_enabled_runtime) || (stored_layout == 2 && !auto_detected);
    char body[160];
    snprintf(body, sizeof(body),
             "{\"ok\":true,\"canTxAllowed\":%s,\"mode\":\"%s\",\"quiesced\":%s}",
             tx_enabled_runtime ? "true" : "false",
             listen_only ? "listen-only" : "normal",
             quiesced ? "true" : "false");
    return send_json(request, "200 OK", body);
}

esp_err_t can_country7ff_handler(httpd_req_t *request)
{
    return send_json(request, "404 Not Found", "{\"ok\":false,\"error\":\"not_found\"}");
}
