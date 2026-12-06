#include "can_recorder.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "can_bus.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "management_network.h"

#define TAG "can_rec"
#define REC_RING_CAPACITY 16384

typedef struct {
    uint32_t ts_ms;
    uint32_t id;
    uint8_t bus;
    uint8_t dlc;
    uint8_t flags; // bit0=ide, bit1=rtr
    uint8_t data[8];
} rec_frame_t;

static portMUX_TYPE rec_lock = portMUX_INITIALIZER_UNLOCKED;
static rec_frame_t *ring_buf = NULL;
static size_t ring_head = 0;
static size_t ring_count = 0;
static uint32_t dropped_count = 0;
static uint32_t bus_rx_count[CAN_BUS_COUNT] = {0};
static bool rec_active = false;
static bool rec_saved = false;
static uint8_t bus_mask = 0x07;
static int64_t start_us = 0;
static int64_t stop_us = 0;
static uint32_t max_duration_ms = 0;

static void IRAM_ATTR recorder_rx_tap(uint8_t bus, const twai_frame_t *frame, int64_t ts_us)
{
    if (!rec_active || ring_buf == NULL || bus >= CAN_BUS_COUNT) return;
    if ((bus_mask & (1u << bus)) == 0) return;

    taskENTER_CRITICAL_ISR(&rec_lock);
    if (!rec_active) {
        taskEXIT_CRITICAL_ISR(&rec_lock);
        return;
    }
    if (max_duration_ms > 0 && ((ts_us - start_us) / 1000) >= (int64_t)max_duration_ms) {
        rec_active = false;
        rec_saved = (ring_count > 0);
        stop_us = ts_us;
        taskEXIT_CRITICAL_ISR(&rec_lock);
        return;
    }
    if (ring_count >= REC_RING_CAPACITY) {
        dropped_count++;
        taskEXIT_CRITICAL_ISR(&rec_lock);
        return;
    }

    size_t idx = (ring_head + ring_count) % REC_RING_CAPACITY;
    rec_frame_t *slot = &ring_buf[idx];
    slot->ts_ms = (uint32_t)((ts_us - start_us) / 1000);
    slot->id = frame->header.id;
    slot->bus = bus;
    uint8_t len = frame->header.dlc > 8 ? 8 : (uint8_t)frame->header.dlc;
    slot->dlc = len;
    slot->flags = (uint8_t)((frame->header.ide ? 1u : 0u) | (frame->header.rtr ? 2u : 0u));
    if (len > 0 && frame->buffer != NULL) {
        memcpy(slot->data, frame->buffer, len);
    }
    if (len < 8) {
        memset(slot->data + len, 0, 8 - len);
    }
    ring_count++;
    bus_rx_count[bus]++;
    taskEXIT_CRITICAL_ISR(&rec_lock);
}

void can_recorder_init(void)
{
    ring_buf = heap_caps_malloc(REC_RING_CAPACITY * sizeof(rec_frame_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (ring_buf == NULL) {
        ESP_LOGW(TAG, "PSRAM recorder ring buffer unavailable");
        return;
    }
    can_bus_register_rx_tap(recorder_rx_tap);
    ESP_LOGI(TAG, "PSRAM recorder ready (%zu bytes, %u frames)",
             REC_RING_CAPACITY * sizeof(rec_frame_t), REC_RING_CAPACITY);
}

static esp_err_t send_json(httpd_req_t *request, const char *status, const char *body)
{
    esp_err_t error = httpd_resp_set_status(request, status);
    if (error == ESP_OK) error = httpd_resp_set_type(request, "application/json");
    if (error == ESP_OK) error = httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    return error == ESP_OK ? httpd_resp_sendstr(request, body) : error;
}

static uint32_t current_elapsed_ms(void)
{
    if (start_us == 0) return 0;
    int64_t end = rec_active ? esp_timer_get_time() : stop_us;
    if (end <= start_us) return 0;
    return (uint32_t)((end - start_us) / 1000);
}

esp_err_t rec_status_handler(httpd_req_t *request)
{
    taskENTER_CRITICAL(&rec_lock);
    bool active = rec_active;
    bool saved = rec_saved;
    size_t count = ring_count;
    uint32_t dropped = dropped_count;
    uint32_t b0 = bus_rx_count[0], b1 = bus_rx_count[1], b2 = bus_rx_count[2];
    uint32_t dur = max_duration_ms;
    uint8_t mask = bus_mask;
    uint32_t elapsed = current_elapsed_ms();
    taskEXIT_CRITICAL(&rec_lock);

    char body[512];
    snprintf(body, sizeof(body),
        "{\"ok\":true,\"ready\":%s,\"active\":%s,\"saved\":%s,\"source\":\"psram\","
        "\"format\":\"csv\",\"formatVersion\":2,\"count\":%zu,\"dropped\":%lu,"
        "\"bytes\":%zu,\"duration\":%lu,\"elapsed\":%lu,\"buses\":%u,"
        "\"busRx\":[%lu,%lu,%lu],\"rxEnabled\":true,\"txEnabled\":false}",
        ring_buf != NULL ? "true" : "false", active ? "true" : "false",
        saved ? "true" : "false", count, (unsigned long)dropped,
        count * sizeof(rec_frame_t), (unsigned long)dur, (unsigned long)elapsed,
        (unsigned)mask, (unsigned long)b0, (unsigned long)b1, (unsigned long)b2);
    return send_json(request, "200 OK", body);
}

esp_err_t rec_start_handler(httpd_req_t *request)
{
    if (!management_request_is_local(request)) {
        return send_json(request, "403 Forbidden", "{\"ok\":false,\"error\":\"unexpected_origin\"}");
    }
    if (ring_buf == NULL) {
        return send_json(request, "503 Service Unavailable", "{\"ok\":false,\"error\":\"recorder_unavailable\"}");
    }
    if (can_bus_is_quiesced()) {
        return send_json(request, "409 Conflict", "{\"ok\":false,\"error\":\"can_quiesced\"}");
    }

    uint32_t dur = 0;
    uint8_t mask = 0x07;
    char query[96] = {0}, val[16] = {0};
    if (httpd_req_get_url_query_len(request) > 0 &&
        httpd_req_get_url_query_len(request) < sizeof(query) &&
        httpd_req_get_url_query_str(request, query, sizeof(query)) == ESP_OK) {
        if (httpd_query_key_value(query, "duration", val, sizeof(val)) == ESP_OK) {
            dur = (uint32_t)strtoul(val, NULL, 10);
        }
        if (httpd_query_key_value(query, "buses", val, sizeof(val)) == ESP_OK) {
            unsigned m = (unsigned)strtoul(val, NULL, 10);
            if (m >= 1 && m <= 7) mask = (uint8_t)m;
        }
    }

    taskENTER_CRITICAL(&rec_lock);
    if (rec_active) {
        taskEXIT_CRITICAL(&rec_lock);
        return send_json(request, "409 Conflict", "{\"ok\":false,\"error\":\"already_recording\"}");
    }
    ring_head = 0;
    ring_count = 0;
    dropped_count = 0;
    bus_rx_count[0] = bus_rx_count[1] = bus_rx_count[2] = 0;
    bus_mask = mask;
    max_duration_ms = dur;
    start_us = esp_timer_get_time();
    stop_us = 0;
    rec_saved = false;
    rec_active = true;
    taskEXIT_CRITICAL(&rec_lock);

    return rec_status_handler(request);
}

esp_err_t rec_stop_handler(httpd_req_t *request)
{
    if (!management_request_is_local(request)) {
        return send_json(request, "403 Forbidden", "{\"ok\":false,\"error\":\"unexpected_origin\"}");
    }
    taskENTER_CRITICAL(&rec_lock);
    if (rec_active) {
        rec_active = false;
        stop_us = esp_timer_get_time();
        rec_saved = (ring_count > 0);
    }
    taskEXIT_CRITICAL(&rec_lock);
    return rec_status_handler(request);
}

esp_err_t rec_clear_handler(httpd_req_t *request)
{
    if (!management_request_is_local(request)) {
        return send_json(request, "403 Forbidden", "{\"ok\":false,\"error\":\"unexpected_origin\"}");
    }
    taskENTER_CRITICAL(&rec_lock);
    if (rec_active) {
        taskEXIT_CRITICAL(&rec_lock);
        return send_json(request, "409 Conflict", "{\"ok\":false,\"error\":\"recording_active\"}");
    }
    ring_head = 0;
    ring_count = 0;
    dropped_count = 0;
    bus_rx_count[0] = bus_rx_count[1] = bus_rx_count[2] = 0;
    start_us = 0;
    stop_us = 0;
    rec_saved = false;
    taskEXIT_CRITICAL(&rec_lock);
    return rec_status_handler(request);
}

esp_err_t rec_download_handler(httpd_req_t *request)
{
    taskENTER_CRITICAL(&rec_lock);
    bool active = rec_active;
    size_t count = ring_count;
    size_t head = ring_head;
    taskEXIT_CRITICAL(&rec_lock);

    if (active) {
        return send_json(request, "409 Conflict", "{\"ok\":false,\"error\":\"Stop recording before download\"}");
    }
    if (ring_buf == NULL || count == 0) {
        return send_json(request, "404 Not Found", "{\"ok\":false,\"error\":\"No recording saved yet\"}");
    }

    httpd_resp_set_type(request, "text/csv; charset=utf-8");
    httpd_resp_set_hdr(request, "Content-Disposition", "attachment; filename=\"p4_can_recording.csv\"");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");

    static const char header[] = "formatVersion,tsMs,bus,id,ide,rtr,dlc,d0,d1,d2,d3,d4,d5,d6,d7\n";
    if (httpd_resp_send_chunk(request, header, sizeof(header) - 1) != ESP_OK) return ESP_FAIL;

    char line[128];
    for (size_t i = 0; i < count; ++i) {
        const rec_frame_t *f = &ring_buf[(head + i) % REC_RING_CAPACITY];
        int len = snprintf(line, sizeof(line),
            "2,%lu,TWAI%u,0x%03lX,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u\n",
            (unsigned long)f->ts_ms, (unsigned)f->bus, (unsigned long)f->id,
            (unsigned)(f->flags & 1u), (unsigned)((f->flags >> 1) & 1u), (unsigned)f->dlc,
            (unsigned)f->data[0], (unsigned)f->data[1], (unsigned)f->data[2], (unsigned)f->data[3],
            (unsigned)f->data[4], (unsigned)f->data[5], (unsigned)f->data[6], (unsigned)f->data[7]);
        if (len > 0 && httpd_resp_send_chunk(request, line, (size_t)len) != ESP_OK) {
            return ESP_FAIL;
        }
    }
    return httpd_resp_send_chunk(request, NULL, 0);
}
