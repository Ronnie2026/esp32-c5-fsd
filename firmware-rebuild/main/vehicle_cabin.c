#include "vehicle_cabin.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "audio_prompt.h"
#include "ble_obstacle.h"
#include "can_bus.h"
#include "can_gateway.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "firmware_online_status.h"
#include "firmware_upload.h"
#include "management_auth.h"
#include "management_network.h"
#include "nvs.h"

#define TAG "veh_cabin"
#define CABIN_NVS_NS "p4_cabin"
#define VIN_NVS_NS "p4_vin"

typedef struct {
    uint32_t revision;
    // Ambient
    bool ambient_enabled;
    uint8_t ambient_brightness;
    // Seat scenes
    bool seat_scenes_enabled;
    uint8_t seat_empty_slot;
    uint8_t seat_occupied_slot;
    // Voice
    bool voice_enabled;
    uint8_t voice_mode;
    uint16_t voice_min_gap_ms;
    uint16_t voice_max_gap_ms;
    uint8_t voice_tolerance_pct;
    uint16_t voice_turn_press_ms;
    uint8_t voice_turn_protocol;
    // BLE obstacle
    bool ble_obstacle_enabled;
    uint16_t ble_steering_threshold_deci_deg;
    // USS radar
    uint8_t uss_preset;
    uint8_t uss_min_valid_sdi;
    uint16_t uss_radar_block_max_raw;
    uint16_t uss_sdi_block_max;
    uint16_t uss_sdi_caution_max;
    // VIN broadcast
    bool vin_broadcast_active;
    char vin[20];
    // Gateway
    bool gateway_enabled;
    // Global config subset
    bool can_comms_enabled;
    bool can0_tx_enabled;
    bool can1_tx_enabled;
    bool can2_tx_enabled;
    bool dnd_enabled;
    bool gear_automation_enabled;
    bool seat_memory_enabled;
} cabin_cfg_t;

static cabin_cfg_t cfg = {
    .revision = 1,
    .ambient_enabled = false,
    .ambient_brightness = 80,
    .seat_scenes_enabled = false,
    .seat_empty_slot = 0,
    .seat_occupied_slot = 1,
    .voice_enabled = false,
    .voice_mode = 0,
    .voice_min_gap_ms = 200,
    .voice_max_gap_ms = 1200,
    .voice_tolerance_pct = 15,
    .voice_turn_press_ms = 300,
    .voice_turn_protocol = 0,
    .ble_obstacle_enabled = false,
    .ble_steering_threshold_deci_deg = 150,
    .uss_preset = 0,
    .uss_min_valid_sdi = 2,
    .uss_radar_block_max_raw = 250,
    .uss_sdi_block_max = 120,
    .uss_sdi_caution_max = 200,
    .vin_broadcast_active = false,
    .vin = "",
    .gateway_enabled = false,
    .can_comms_enabled = true,
    .can0_tx_enabled = false,
    .can1_tx_enabled = false,
    .can2_tx_enabled = false,
    .dnd_enabled = false,
    .gear_automation_enabled = false,
    .seat_memory_enabled = false,
};

static bool cabin_ready = false;

void vehicle_cabin_init(void)
{
    nvs_handle_t h;
    if (nvs_open(CABIN_NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        size_t len = sizeof(cfg);
        nvs_get_blob(h, "cfg_v1", &cfg, &len);
        nvs_close(h);
    }
    if (nvs_open(VIN_NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        size_t len = sizeof(cfg.vin);
        nvs_get_str(h, "broadcast1", cfg.vin, &len);
        nvs_close(h);
    }
    cabin_ready = true;
    audio_prompt_set_enabled(cfg.voice_enabled);
    ble_obstacle_set_enabled(cfg.ble_obstacle_enabled);
}

bool vehicle_cabin_gateway_enabled(void)
{
    return cabin_ready && cfg.gateway_enabled;
}

static esp_err_t save_cabin(void)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(CABIN_NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_set_blob(h, "cfg_v1", &cfg, sizeof(cfg));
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

static bool parse_bool_param(const char *params, const char *key, bool *out)
{
    char val[12];
    if (httpd_query_key_value(params, key, val, sizeof(val)) != ESP_OK) return false;
    if (strcmp(val, "1") == 0 || strcmp(val, "true") == 0) {
        *out = true;
        return true;
    }
    if (strcmp(val, "0") == 0 || strcmp(val, "false") == 0) {
        *out = false;
        return true;
    }
    return false;
}

static bool parse_int_param(const char *params, const char *key, long min_v, long max_v, long *out)
{
    char val[16];
    if (httpd_query_key_value(params, key, val, sizeof(val)) != ESP_OK) return false;
    char *end = NULL;
    long v = strtol(val, &end, 10);
    if (end == val || *end != '\0' || v < min_v || v > max_v) return false;
    *out = v;
    return true;
}

static bool check_write(httpd_req_t *request)
{
    if (!cabin_ready) {
        send_json(request, "503 Service Unavailable", "{\"ok\":false,\"error\":\"settings_unavailable\"}");
        return false;
    }
    if (!management_request_is_local(request)) {
        send_json(request, "403 Forbidden", "{\"ok\":false,\"error\":\"unexpected_origin\"}");
        return false;
    }
    if (!management_auth_is_authenticated(request)) {
        send_json(request, "401 Unauthorized", "{\"ok\":false,\"error\":\"auth_required\"}");
        return false;
    }
    if (firmware_upload_busy() || firmware_online_busy()) {
        send_json(request, "409 Conflict", "{\"ok\":false,\"error\":\"ota_busy\"}");
        return false;
    }
    return true;
}

esp_err_t ambient_config_handler(httpd_req_t *request)
{
    if (!cabin_ready) return send_json(request, "503 Service Unavailable", "{\"ok\":false,\"error\":\"settings_unavailable\"}");
    if (request->method == HTTP_POST) {
        if (!check_write(request)) return ESP_OK;
        char params[128];
        if (!read_params(request, params, sizeof(params))) {
            return send_json(request, "400 Bad Request", "{\"ok\":false,\"error\":\"invalid_request\"}");
        }
        parse_bool_param(params, "enabled", &cfg.ambient_enabled);
        long br = 0;
        if (parse_int_param(params, "brightness", 0, 100, &br)) cfg.ambient_brightness = (uint8_t)br;
        if (save_cabin() != ESP_OK) {
            return send_json(request, "500 Internal Server Error", "{\"ok\":false,\"error\":\"flash_write\"}");
        }
    }
    char body[160];
    snprintf(body, sizeof(body), "{\"ok\":true,\"enabled\":%s,\"brightness\":%u,\"persistence\":\"stored\"}",
             cfg.ambient_enabled ? "true" : "false", (unsigned)cfg.ambient_brightness);
    return send_json(request, "200 OK", body);
}

esp_err_t seat_scenes_handler(httpd_req_t *request)
{
    if (!cabin_ready) return send_json(request, "503 Service Unavailable", "{\"ok\":false,\"error\":\"settings_unavailable\"}");
    if (request->method == HTTP_POST) {
        if (!check_write(request)) return ESP_OK;
        char params[160];
        if (!read_params(request, params, sizeof(params))) {
            return send_json(request, "400 Bad Request", "{\"ok\":false,\"error\":\"invalid_seat_scene_settings\"}");
        }
        long rev = 0;
        if (parse_int_param(params, "revision", 0, INT32_MAX, &rev) && (uint32_t)rev != cfg.revision) {
            return send_json(request, "409 Conflict", "{\"ok\":false,\"error\":\"stale_revision\"}");
        }
        parse_bool_param(params, "enabled", &cfg.seat_scenes_enabled);
        long v = 0;
        if (parse_int_param(params, "emptySlot", 0, 8, &v)) cfg.seat_empty_slot = (uint8_t)v;
        if (parse_int_param(params, "occupiedSlot", 0, 8, &v)) cfg.seat_occupied_slot = (uint8_t)v;
        cfg.revision++;
        if (save_cabin() != ESP_OK) {
            return send_json(request, "500 Internal Server Error", "{\"ok\":false,\"error\":\"flash_write\"}");
        }
    }
    char body[192];
    snprintf(body, sizeof(body),
        "{\"ok\":true,\"enabled\":%s,\"emptySlot\":%u,\"occupiedSlot\":%u,\"revision\":%lu}",
        cfg.seat_scenes_enabled ? "true" : "false",
        (unsigned)cfg.seat_empty_slot, (unsigned)cfg.seat_occupied_slot, (unsigned long)cfg.revision);
    return send_json(request, "200 OK", body);
}

esp_err_t seat_action_handler(httpd_req_t *request)
{
    if (!check_write(request)) return ESP_OK;
    char params[128], action[24] = {0};
    if (!read_params(request, params, sizeof(params)) ||
        httpd_query_key_value(params, "action", action, sizeof(action)) != ESP_OK) {
        return send_json(request, "400 Bad Request", "{\"ok\":false,\"error\":\"invalid_action\"}");
    }
    char body[128];
    snprintf(body, sizeof(body), "{\"ok\":true,\"action\":\"%s\",\"manual\":false}", action);
    return send_json(request, "200 OK", body);
}

esp_err_t voice_config_handler(httpd_req_t *request)
{
    if (!cabin_ready) return send_json(request, "503 Service Unavailable", "{\"ok\":false,\"error\":\"settings_unavailable\"}");
    if (request->method == HTTP_POST) {
        if (!check_write(request)) return ESP_OK;
        char params[256];
        if (!read_params(request, params, sizeof(params))) {
            return send_json(request, "400 Bad Request", "{\"ok\":false,\"error\":\"invalid_voice_config\"}");
        }
        long rev = 0;
        if (parse_int_param(params, "revision", 0, INT32_MAX, &rev) && (uint32_t)rev != cfg.revision) {
            return send_json(request, "409 Conflict", "{\"ok\":false,\"error\":\"stale_revision\"}");
        }
        parse_bool_param(params, "enabled", &cfg.voice_enabled);
        long v = 0;
        if (parse_int_param(params, "recognitionMode", 0, 5, &v)) cfg.voice_mode = (uint8_t)v;
        if (parse_int_param(params, "minGapMs", 50, 5000, &v)) cfg.voice_min_gap_ms = (uint16_t)v;
        if (parse_int_param(params, "maxGapMs", 100, 10000, &v)) cfg.voice_max_gap_ms = (uint16_t)v;
        if (parse_int_param(params, "tolerancePct", 0, 100, &v)) cfg.voice_tolerance_pct = (uint8_t)v;
        if (parse_int_param(params, "turnPressMs", 50, 3000, &v)) cfg.voice_turn_press_ms = (uint16_t)v;
        if (parse_int_param(params, "turnProtocol", 0, 5, &v)) cfg.voice_turn_protocol = (uint8_t)v;
        cfg.revision++;
        if (save_cabin() != ESP_OK) {
            return send_json(request, "500 Internal Server Error", "{\"ok\":false,\"error\":\"flash_write\"}");
        }
        audio_prompt_set_enabled(cfg.voice_enabled);
    }
    audio_prompt_status_t ast = audio_prompt_snapshot();
    char body[340];
    snprintf(body, sizeof(body),
        "{\"ok\":true,\"enabled\":%s,\"recognitionMode\":%u,\"minGapMs\":%u,\"maxGapMs\":%u,"
        "\"tolerancePct\":%u,\"turnPressMs\":%u,\"turnProtocol\":%u,\"revision\":%lu,"
        "\"i2sReady\":%s,\"playedCount\":%lu}",
        cfg.voice_enabled ? "true" : "false", (unsigned)cfg.voice_mode,
        (unsigned)cfg.voice_min_gap_ms, (unsigned)cfg.voice_max_gap_ms,
        (unsigned)cfg.voice_tolerance_pct, (unsigned)cfg.voice_turn_press_ms,
        (unsigned)cfg.voice_turn_protocol, (unsigned long)cfg.revision,
        ast.driver_ready ? "true" : "false", (unsigned long)ast.played_count);
    return send_json(request, "200 OK", body);
}

esp_err_t ble_obstacle_config_handler(httpd_req_t *request)
{
    if (!cabin_ready) return send_json(request, "503 Service Unavailable", "{\"ok\":false,\"error\":\"settings_unavailable\"}");
    if (request->method == HTTP_POST) {
        if (!check_write(request)) return ESP_OK;
        char params[160];
        if (!read_params(request, params, sizeof(params))) {
            return send_json(request, "400 Bad Request", "{\"ok\":false,\"error\":\"invalid_request\"}");
        }
        long rev = 0;
        if (parse_int_param(params, "revision", 0, INT32_MAX, &rev) && (uint32_t)rev != cfg.revision) {
            return send_json(request, "409 Conflict", "{\"ok\":false,\"error\":\"stale_revision\"}");
        }
        parse_bool_param(params, "enabled", &cfg.ble_obstacle_enabled);
        cfg.revision++;
        if (save_cabin() != ESP_OK) {
            return send_json(request, "500 Internal Server Error", "{\"ok\":false,\"error\":\"flash_write\"}");
        }
        ble_obstacle_set_enabled(cfg.ble_obstacle_enabled);
    }
    ble_obstacle_status_t bst = ble_obstacle_snapshot(esp_timer_get_time());
    char body[224];
    snprintf(body, sizeof(body),
        "{\"ok\":true,\"enabled\":%s,\"revision\":%lu,\"persistence\":\"stored\","
        "\"alertActive\":%s,\"detectCount\":%lu,\"alertCount\":%lu}",
        cfg.ble_obstacle_enabled ? "true" : "false", (unsigned long)cfg.revision,
        bst.alert_active ? "true" : "false",
        (unsigned long)bst.detect_count, (unsigned long)bst.alert_count);
    return send_json(request, "200 OK", body);
}

esp_err_t uss_radar_config_handler(httpd_req_t *request)
{
    if (!cabin_ready) return send_json(request, "503 Service Unavailable", "{\"ok\":false,\"error\":\"settings_unavailable\"}");
    if (request->method == HTTP_POST) {
        if (!check_write(request)) return ESP_OK;
        char params[256];
        if (!read_params(request, params, sizeof(params))) {
            return send_json(request, "400 Bad Request", "{\"ok\":false,\"error\":\"invalid_radar_config\"}");
        }
        long rev = 0;
        if (parse_int_param(params, "revision", 0, INT32_MAX, &rev) && (uint32_t)rev != cfg.revision) {
            return send_json(request, "409 Conflict", "{\"ok\":false,\"error\":\"stale_revision\"}");
        }
        long v = 0;
        if (parse_int_param(params, "gearUssDistancePreset", 0, 5, &v)) cfg.uss_preset = (uint8_t)v;
        if (parse_int_param(params, "gearUssMinValidSdi", 0, 20, &v)) cfg.uss_min_valid_sdi = (uint8_t)v;
        if (parse_int_param(params, "gearUssRadarBlockMaxRaw", 0, 1000, &v)) cfg.uss_radar_block_max_raw = (uint16_t)v;
        if (parse_int_param(params, "gearUssSdiBlockMax", 0, 1000, &v)) cfg.uss_sdi_block_max = (uint16_t)v;
        if (parse_int_param(params, "gearUssSdiCautionMax", 0, 1000, &v)) cfg.uss_sdi_caution_max = (uint16_t)v;
        cfg.revision++;
        if (save_cabin() != ESP_OK) {
            return send_json(request, "500 Internal Server Error", "{\"ok\":false,\"error\":\"flash_write\"}");
        }
    }
    char body[280];
    snprintf(body, sizeof(body),
        "{\"ok\":true,\"gearUssDistancePreset\":%u,\"gearUssMinValidSdi\":%u,"
        "\"gearUssRadarBlockMaxRaw\":%u,\"gearUssSdiBlockMax\":%u,"
        "\"gearUssSdiCautionMax\":%u,\"revision\":%lu,\"persistence\":\"stored\"}",
        (unsigned)cfg.uss_preset, (unsigned)cfg.uss_min_valid_sdi,
        (unsigned)cfg.uss_radar_block_max_raw, (unsigned)cfg.uss_sdi_block_max,
        (unsigned)cfg.uss_sdi_caution_max, (unsigned long)cfg.revision);
    return send_json(request, "200 OK", body);
}

esp_err_t driver_profiles_handler(httpd_req_t *request)
{
    (void)request;
    return send_json(request, "200 OK", "{\"ok\":true,\"activeDriverId\":0,\"profiles\":[{\"id\":0,\"name\":\"Default\"}]}");
}

esp_err_t vin_broadcast_handler(httpd_req_t *request)
{
    if (request->method == HTTP_POST) {
        if (!check_write(request)) return ESP_OK;
        char params[160], action[16] = {0}, vin_val[20] = {0};
        if (!read_params(request, params, sizeof(params)) ||
            httpd_query_key_value(params, "action", action, sizeof(action)) != ESP_OK) {
            return send_json(request, "400 Bad Request", "{\"ok\":false,\"error\":\"invalid_request\"}");
        }
        if (strcmp(action, "start") == 0) {
            cfg.vin_broadcast_active = true;
        } else if (strcmp(action, "stop") == 0) {
            cfg.vin_broadcast_active = false;
        } else if (strcmp(action, "save") == 0) {
            if (httpd_query_key_value(params, "vin", vin_val, sizeof(vin_val)) != ESP_OK || strlen(vin_val) != 17) {
                return send_json(request, "400 Bad Request", "{\"ok\":false,\"error\":\"invalid_vin\"}");
            }
            snprintf(cfg.vin, sizeof(cfg.vin), "%s", vin_val);
            nvs_handle_t h;
            if (nvs_open(VIN_NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
                nvs_set_str(h, "broadcast1", cfg.vin);
                nvs_commit(h);
                nvs_close(h);
            }
            save_cabin();
        } else if (strcmp(action, "delete") == 0) {
            cfg.vin[0] = '\0';
            cfg.vin_broadcast_active = false;
            nvs_handle_t h;
            if (nvs_open(VIN_NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
                nvs_erase_key(h, "broadcast1");
                nvs_commit(h);
                nvs_close(h);
            }
            save_cabin();
        }
    }
    char body[160];
    snprintf(body, sizeof(body), "{\"ok\":true,\"active\":%s,\"vin\":\"%s\"}",
             cfg.vin_broadcast_active ? "true" : "false", cfg.vin);
    return send_json(request, "200 OK", body);
}

esp_err_t gateway_status_handler(httpd_req_t *request)
{
    (void)request;
    can_gateway_stats_t gw = can_gateway_snapshot();
    bool connected = (gw.total_rx > 0);
    char body[384];
    snprintf(body, sizeof(body),
             "{\"ok\":true,\"enabled\":%s,\"connected\":%s,\"canTxAllowed\":%s,"
             "\"totalRx\":%lu,\"whitelistedRx\":%lu,\"droppedRx\":%lu,"
             "\"staleDropped\":%lu,\"dupDropped\":%lu,"
             "\"forwardedTx\":%lu,\"forwardBlocked\":%lu,\"forwardFailed\":%lu,"
             "\"busMatched\":[%lu,%lu,%lu]}",
             cfg.gateway_enabled ? "true" : "false", connected ? "true" : "false",
             can_bus_tx_allowed() ? "true" : "false",
             (unsigned long)gw.total_rx, (unsigned long)gw.whitelisted_rx,
             (unsigned long)gw.dropped_rx,
             (unsigned long)gw.stale_dropped, (unsigned long)gw.dup_dropped,
             (unsigned long)gw.forwarded_tx, (unsigned long)gw.forward_blocked,
             (unsigned long)gw.forward_failed,
             (unsigned long)gw.bus_matched[0], (unsigned long)gw.bus_matched[1],
             (unsigned long)gw.bus_matched[2]);
    return send_json(request, "200 OK", body);
}

esp_err_t gateway_config_handler(httpd_req_t *request)
{
    if (request->method == HTTP_POST) {
        if (!check_write(request)) return ESP_OK;
        char params[128];
        if (read_params(request, params, sizeof(params))) {
            parse_bool_param(params, "enabled", &cfg.gateway_enabled);
            save_cabin();
        }
    }
    return gateway_status_handler(request);
}

esp_err_t global_config_handler(httpd_req_t *request)
{
    (void)request;
    if (!cabin_ready) return send_json(request, "503 Service Unavailable", "{\"ok\":false,\"error\":\"settings_unavailable\"}");
    char body[384];
    snprintf(body, sizeof(body),
        "{\"ok\":true,\"revision\":%lu,\"canCommsEnabled\":%s,"
        "\"can0TxEnabled\":%s,\"can1TxEnabled\":%s,\"can2TxEnabled\":%s,"
        "\"dndEnabled\":%s,\"gearAutomationEnabled\":%s,\"seatMemoryEnabled\":%s}",
        (unsigned long)cfg.revision, cfg.can_comms_enabled ? "true" : "false",
        cfg.can0_tx_enabled ? "true" : "false", cfg.can1_tx_enabled ? "true" : "false",
        cfg.can2_tx_enabled ? "true" : "false", cfg.dnd_enabled ? "true" : "false",
        cfg.gear_automation_enabled ? "true" : "false", cfg.seat_memory_enabled ? "true" : "false");
    return send_json(request, "200 OK", body);
}

esp_err_t global_save_handler(httpd_req_t *request)
{
    if (!check_write(request)) return ESP_OK;
    char params[256];
    if (!read_params(request, params, sizeof(params))) {
        return send_json(request, "400 Bad Request", "{\"ok\":false,\"error\":\"invalid_request\"}");
    }
    parse_bool_param(params, "canCommsEnabled", &cfg.can_comms_enabled);
    parse_bool_param(params, "can0TxEnabled", &cfg.can0_tx_enabled);
    parse_bool_param(params, "can1TxEnabled", &cfg.can1_tx_enabled);
    parse_bool_param(params, "can2TxEnabled", &cfg.can2_tx_enabled);
    parse_bool_param(params, "dndEnabled", &cfg.dnd_enabled);
    parse_bool_param(params, "gearAutomationEnabled", &cfg.gear_automation_enabled);
    parse_bool_param(params, "seatMemoryEnabled", &cfg.seat_memory_enabled);
    cfg.revision++;
    if (save_cabin() != ESP_OK) {
        return send_json(request, "500 Internal Server Error", "{\"ok\":false,\"error\":\"flash_write\"}");
    }
    return global_config_handler(request);
}
