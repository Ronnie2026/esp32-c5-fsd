#include "can_experiment.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "can_bus.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "firmware_online_status.h"
#include "firmware_upload.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "management_auth.h"
#include "management_network.h"
#include "nvs.h"

#define TAG "can_exp"
#define EXP_NVS_NS "p4_exp"
#define MAX_PRESETS 8

typedef struct {
    bool used;
    uint32_t id;
    char name[24];
    uint8_t bus;
    uint32_t can_id;
    bool ide;
    uint8_t dlc;
    uint8_t data[8];
    uint32_t period_ms;
} exp_preset_t;

static portMUX_TYPE exp_lock = portMUX_INITIALIZER_UNLOCKED;
static exp_preset_t presets[MAX_PRESETS];
static uint32_t next_preset_id = 1;
static bool exp_ready = false;
static bool listening = false;
static bool source_confirmed = false;
static uint32_t confirmed_generation = 0;
static bool running = false;
static uint8_t active_bus = 0;
static uint32_t active_can_id = 0;
static bool active_ide = false;
static uint8_t active_dlc = 8;
static uint8_t active_data[8] = {0};
static uint32_t active_period_ms = 100;
static uint32_t tx_sent_count = 0;

static void exp_tx_task(void *arg)
{
    (void)arg;
    for (;;) {
        bool run_now;
        uint8_t bus, dlc, data[8];
        uint32_t can_id, period;
        bool ide;
        taskENTER_CRITICAL(&exp_lock);
        run_now = running && !can_bus_is_quiesced();
        bus = active_bus;
        can_id = active_can_id;
        ide = active_ide;
        dlc = active_dlc;
        memcpy(data, active_data, sizeof(data));
        period = active_period_ms < 10 ? 10 : active_period_ms;
        taskEXIT_CRITICAL(&exp_lock);

        if (run_now) {
            if (can_bus_transmit(bus, can_id, ide, data, dlc, 5) == ESP_OK) {
                taskENTER_CRITICAL(&exp_lock);
                tx_sent_count++;
                taskEXIT_CRITICAL(&exp_lock);
            }
            vTaskDelay(pdMS_TO_TICKS(period));
        } else {
            vTaskDelay(pdMS_TO_TICKS(50));
        }
    }
}

void can_experiment_init(void)
{
    nvs_handle_t h;
    if (nvs_open(EXP_NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        size_t len = sizeof(presets);
        if (nvs_get_blob(h, "presets_v1", presets, &len) == ESP_OK) {
            for (size_t i = 0; i < MAX_PRESETS; ++i) {
                if (presets[i].used && presets[i].id >= next_preset_id) {
                    next_preset_id = presets[i].id + 1;
                }
            }
        }
        nvs_close(h);
        exp_ready = true;
    } else {
        exp_ready = true;
    }
    xTaskCreatePinnedToCore(exp_tx_task, "can_exp_tx", 3072, NULL, 4, NULL, 1);
}

static esp_err_t save_presets(void)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(EXP_NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_set_blob(h, "presets_v1", presets, sizeof(presets));
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}

static esp_err_t send_json(httpd_req_t *request, const char *status, const char *body)
{
    esp_err_t error = httpd_resp_set_status(request, status);
    if (error == ESP_OK) error = httpd_resp_set_type(request, "application/json");
    if (error == ESP_OK) error = httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    return error == ESP_OK ? httpd_resp_sendstr(request, body) : error;
}

static bool read_params(httpd_req_t *request, char *buf, size_t cap)
{
    buf[0] = '\0';
    if (request->content_len > 0 && request->content_len < cap) {
        int r = httpd_req_recv(request, buf, request->content_len);
        if (r <= 0) return false;
        buf[r] = '\0';
        return true;
    }
    size_t qlen = httpd_req_get_url_query_len(request);
    if (qlen > 0 && qlen < cap) {
        return httpd_req_get_url_query_str(request, buf, cap) == ESP_OK;
    }
    return request->content_len == 0;
}

static bool check_exp_write(httpd_req_t *request)
{
    if (!management_request_is_local(request)) {
        send_json(request, "403 Forbidden", "{\"ok\":false,\"error\":\"unexpected_origin\"}");
        return false;
    }
    if (!management_auth_is_authenticated(request)) {
        send_json(request, "401 Unauthorized", "{\"ok\":false,\"error\":\"auth_required\"}");
        return false;
    }
    if (can_bus_is_quiesced()) {
        send_json(request, "409 Conflict", "{\"ok\":false,\"error\":\"can_experiment_quiesced\"}");
        return false;
    }
    if (firmware_upload_busy() || firmware_online_busy()) {
        send_json(request, "409 Conflict", "{\"ok\":false,\"error\":\"ota_busy\"}");
        return false;
    }
    return true;
}

static bool parse_hex_bytes(const char *hex, uint8_t out[8], uint8_t *dlc_out)
{
    size_t len = strlen(hex);
    if (len % 2 != 0 || len > 16) return false;
    uint8_t bytes = (uint8_t)(len / 2);
    memset(out, 0, 8);
    for (uint8_t i = 0; i < bytes; ++i) {
        if (!isxdigit((unsigned char)hex[i * 2]) || !isxdigit((unsigned char)hex[i * 2 + 1])) return false;
        char pair[3] = {hex[i * 2], hex[i * 2 + 1], '\0'};
        out[i] = (uint8_t)strtoul(pair, NULL, 16);
    }
    *dlc_out = bytes;
    return true;
}

esp_err_t can_experiment_status_handler(httpd_req_t *request)
{
    (void)request;
    taskENTER_CRITICAL(&exp_lock);
    bool l = listening, s = source_confirmed, r = running;
    uint8_t b = active_bus, d = active_dlc;
    uint32_t cid = active_can_id, per = active_period_ms, sent = tx_sent_count, cgen = confirmed_generation;
    taskEXIT_CRITICAL(&exp_lock);

    char body[360];
    snprintf(body, sizeof(body),
        "{\"ok\":true,\"ready\":%s,\"quiesced\":%s,\"listening\":%s,"
        "\"sourceConfirmed\":%s,\"confirmedGeneration\":%lu,\"running\":%s,\"bus\":%u,\"canId\":%lu,"
        "\"dlc\":%u,\"periodMs\":%lu,\"txCount\":%lu}",
        exp_ready ? "true" : "false", can_bus_is_quiesced() ? "true" : "false",
        l ? "true" : "false", s ? "true" : "false", (unsigned long)cgen, r ? "true" : "false",
        (unsigned)b, (unsigned long)cid, (unsigned)d, (unsigned long)per, (unsigned long)sent);
    return send_json(request, "200 OK", body);
}

esp_err_t can_experiment_presets_handler(httpd_req_t *request)
{
    if (request->method == HTTP_POST) {
        if (!check_exp_write(request)) return ESP_OK;
        char params[256], name[24] = "preset", val[24] = {0};
        if (!read_params(request, params, sizeof(params))) {
            return send_json(request, "400 Bad Request", "{\"ok\":false,\"error\":\"invalid_request\"}");
        }
        httpd_query_key_value(params, "name", name, sizeof(name));
        long bus = 0, period = 100;
        uint32_t can_id = 0;
        uint8_t dlc = 0, data[8] = {0};
        if (httpd_query_key_value(params, "bus", val, sizeof(val)) == ESP_OK) bus = strtol(val, NULL, 10);
        if (httpd_query_key_value(params, "canId", val, sizeof(val)) == ESP_OK) can_id = (uint32_t)strtoul(val, NULL, 0);
        if (httpd_query_key_value(params, "periodMs", val, sizeof(val)) == ESP_OK) period = strtol(val, NULL, 10);
        if (httpd_query_key_value(params, "data", val, sizeof(val)) == ESP_OK) parse_hex_bytes(val, data, &dlc);
        if (bus < 0 || bus >= CAN_BUS_COUNT || period < 10) {
            return send_json(request, "400 Bad Request", "{\"ok\":false,\"error\":\"invalid_preset\"}");
        }
        size_t slot = MAX_PRESETS;
        for (size_t i = 0; i < MAX_PRESETS; ++i) {
            if (!presets[i].used) { slot = i; break; }
        }
        if (slot == MAX_PRESETS) {
            return send_json(request, "409 Conflict", "{\"ok\":false,\"error\":\"experiment_filter_capacity\"}");
        }
        presets[slot].used = true;
        presets[slot].id = next_preset_id++;
        snprintf(presets[slot].name, sizeof(presets[slot].name), "%s", name);
        presets[slot].bus = (uint8_t)bus;
        presets[slot].can_id = can_id;
        presets[slot].ide = can_id > 0x7FF;
        presets[slot].dlc = dlc;
        memcpy(presets[slot].data, data, 8);
        presets[slot].period_ms = (uint32_t)period;
        if (save_presets() != ESP_OK) {
            return send_json(request, "500 Internal Server Error", "{\"ok\":false,\"error\":\"can_experiment_persistence_unavailable\"}");
        }
    } else if (request->method == HTTP_DELETE) {
        if (!check_exp_write(request)) return ESP_OK;
        char params[64], val[16] = {0};
        if (read_params(request, params, sizeof(params)) &&
            httpd_query_key_value(params, "id", val, sizeof(val)) == ESP_OK) {
            uint32_t id = (uint32_t)strtoul(val, NULL, 10);
            for (size_t i = 0; i < MAX_PRESETS; ++i) {
                if (presets[i].used && presets[i].id == id) presets[i].used = false;
            }
        } else {
            memset(presets, 0, sizeof(presets));
        }
        save_presets();
    }

    char body[1024];
    size_t pos = (size_t)snprintf(body, sizeof(body), "{\"ok\":true,\"presets\":[");
    bool first = true;
    for (size_t i = 0; i < MAX_PRESETS && pos < sizeof(body) - 128; ++i) {
        if (!presets[i].used) continue;
        pos += (size_t)snprintf(body + pos, sizeof(body) - pos,
            "%s{\"id\":%lu,\"name\":\"%s\",\"bus\":%u,\"canId\":%lu,\"dlc\":%u,\"periodMs\":%lu}",
            first ? "" : ",", (unsigned long)presets[i].id, presets[i].name,
            (unsigned)presets[i].bus, (unsigned long)presets[i].can_id,
            (unsigned)presets[i].dlc, (unsigned long)presets[i].period_ms);
        first = false;
    }
    snprintf(body + pos, sizeof(body) - pos, "]}");
    return send_json(request, "200 OK", body);
}

esp_err_t can_experiment_listen_handler(httpd_req_t *request)
{
    if (!check_exp_write(request)) return ESP_OK;
    taskENTER_CRITICAL(&exp_lock);
    listening = true;
    taskEXIT_CRITICAL(&exp_lock);
    return can_experiment_status_handler(request);
}

esp_err_t can_experiment_listen_stop_handler(httpd_req_t *request)
{
    if (!management_request_is_local(request)) {
        return send_json(request, "403 Forbidden", "{\"ok\":false,\"error\":\"unexpected_origin\"}");
    }
    taskENTER_CRITICAL(&exp_lock);
    listening = false;
    taskEXIT_CRITICAL(&exp_lock);
    return can_experiment_status_handler(request);
}

esp_err_t can_experiment_source_confirm_handler(httpd_req_t *request)
{
    if (!check_exp_write(request)) return ESP_OK;
    taskENTER_CRITICAL(&exp_lock);
    source_confirmed = true;
    confirmed_generation++;
    if (confirmed_generation == 0) confirmed_generation = 1;
    taskEXIT_CRITICAL(&exp_lock);
    return can_experiment_status_handler(request);
}

esp_err_t can_experiment_validate_handler(httpd_req_t *request)
{
    if (!check_exp_write(request)) return ESP_OK;
    char params[192], val[24] = {0};
    if (!read_params(request, params, sizeof(params))) {
        return send_json(request, "400 Bad Request", "{\"ok\":false,\"error\":\"invalid_request\"}");
    }
    long bus = 0, period = 100;
    uint32_t can_id = 0;
    uint8_t dlc = 0, data[8] = {0};
    if (httpd_query_key_value(params, "bus", val, sizeof(val)) == ESP_OK) bus = strtol(val, NULL, 10);
    if (httpd_query_key_value(params, "canId", val, sizeof(val)) == ESP_OK) can_id = (uint32_t)strtoul(val, NULL, 0);
    if (httpd_query_key_value(params, "periodMs", val, sizeof(val)) == ESP_OK) period = strtol(val, NULL, 10);
    if (httpd_query_key_value(params, "data", val, sizeof(val)) == ESP_OK) parse_hex_bytes(val, data, &dlc);
    if (bus < 0 || bus >= CAN_BUS_COUNT || period < 10) {
        return send_json(request, "400 Bad Request", "{\"ok\":false,\"error\":\"invalid_experiment\"}");
    }
    taskENTER_CRITICAL(&exp_lock);
    active_bus = (uint8_t)bus;
    active_can_id = can_id;
    active_ide = can_id > 0x7FF;
    active_dlc = dlc;
    memcpy(active_data, data, 8);
    active_period_ms = (uint32_t)period;
    taskEXIT_CRITICAL(&exp_lock);
    return send_json(request, "200 OK", "{\"ok\":true,\"valid\":true}");
}

esp_err_t can_experiment_start_handler(httpd_req_t *request)
{
    if (!check_exp_write(request)) return ESP_OK;
    char params[128], gen_str[24] = {0};
    if (!read_params(request, params, sizeof(params)) ||
        httpd_query_key_value(params, "confirmedGeneration", gen_str, sizeof(gen_str)) != ESP_OK) {
        return send_json(request, "400 Bad Request", "{\"ok\":false,\"error\":\"generation_required\"}");
    }
    char *endp = NULL;
    unsigned long req_gen = strtoul(gen_str, &endp, 10);
    taskENTER_CRITICAL(&exp_lock);
    uint32_t cur_gen = confirmed_generation;
    bool confirmed = source_confirmed;
    taskEXIT_CRITICAL(&exp_lock);
    if (endp == gen_str || *endp != '\0' || !confirmed || cur_gen == 0 || req_gen != cur_gen) {
        return send_json(request, "409 Conflict", "{\"ok\":false,\"error\":\"generation_mismatch\"}");
    }
    if (!can_bus_tx_allowed()) {
        return send_json(request, "403 Forbidden", "{\"ok\":false,\"error\":\"can_tx_locked_listen_only\"}");
    }
    taskENTER_CRITICAL(&exp_lock);
    tx_sent_count = 0;
    running = true;
    taskEXIT_CRITICAL(&exp_lock);
    return can_experiment_status_handler(request);
}

esp_err_t can_experiment_stop_handler(httpd_req_t *request)
{
    if (!management_request_is_local(request)) {
        return send_json(request, "403 Forbidden", "{\"ok\":false,\"error\":\"unexpected_origin\"}");
    }
    taskENTER_CRITICAL(&exp_lock);
    running = false;
    taskEXIT_CRITICAL(&exp_lock);
    return can_experiment_status_handler(request);
}

esp_err_t online_connectivity_check_handler(httpd_req_t *request)
{
    httpd_resp_set_type(request, "text/plain");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    return httpd_resp_sendstr(request, "Success\n");
}

esp_err_t online_status_html_handler(httpd_req_t *request)
{
    httpd_resp_set_type(request, "text/html");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    return httpd_resp_sendstr(request, "<HTML><HEAD><TITLE>Success</TITLE></HEAD><BODY>Success</BODY></HTML>");
}
