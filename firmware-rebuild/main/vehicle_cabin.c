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
    bool enabled;
    uint8_t brightness;
    uint8_t red;
    uint8_t green;
    uint8_t blue;
} ambient_zone_cfg_t;

typedef struct {
    uint32_t revision;
    // Ambient
    bool ambient_enabled;
    uint8_t ambient_brightness;
    bool ambient_fsd_cue_enabled;
    ambient_zone_cfg_t ambient_zones[6];
    bool welcome_enabled;
    uint8_t welcome_style;
    uint8_t welcome_trigger_mode;
    uint8_t welcome_brightness;
    uint8_t welcome_tempo;
    uint8_t welcome_zone_mask;
    char welcome_color[8];
    bool blind_spot_enabled;
    uint8_t blind_spot_brightness;
    uint8_t blind_spot_night_brightness;
    uint8_t blind_spot_areas;
    uint16_t blind_spot_restore_delay_ms;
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
    // Global config subset (aligned with P2.3.0.3 0x4ff66090 FSD/DND fields)
    bool can_comms_enabled;
    bool can0_tx_enabled;
    bool can1_tx_enabled;
    bool can2_tx_enabled;
    bool dnd_enabled;
    bool gear_automation_enabled;
    bool seat_memory_enabled;
    bool fsd_enabled;
    uint8_t stalk_control_version;
    bool fsd_auto_start_long_press;
    bool fsd_auto_start_first_p2d;
    uint16_t fsd_auto_start_r2d_speed_kph;
    uint8_t fsd_auto_start_confirm_frames;
    bool fsd_park_start_enabled;
    bool enhanced_autopilot_enabled;
    bool cabin_camera_disable_enabled;
    uint8_t v14_camera_disable_delay_sec;
    bool dnd_hands_on_downgrade_enabled;
    bool dnd_hands_on_24_to_1;
    bool dnd_hands_on_124_to_0;
    bool isa_chime_suppress_enabled;
    bool dnd_scroll_enabled;
    uint8_t dnd_scroll_mode;
    bool dnd_speed_periodic_enabled;
    uint16_t dnd_speed_period_min_ms;
    uint16_t dnd_speed_period_max_ms;
    bool battery_preheat_enabled;
    uint8_t battery_preheat_duration_min;
    bool canb_service_mode_enabled;
} cabin_cfg_t;

static cabin_cfg_t cfg = {
    .revision = 1,
    .ambient_enabled = true,
    .ambient_brightness = 80,
    .ambient_fsd_cue_enabled = true,
    .ambient_zones = {
        {true, 80, 47, 129, 247},
        {true, 80, 47, 129, 247},
        {true, 80, 47, 129, 247},
        {true, 80, 47, 129, 247},
        {true, 80, 47, 129, 247},
        {true, 80, 47, 129, 247},
    },
    .welcome_enabled = false,
    .welcome_style = 0,
    .welcome_trigger_mode = 0,
    .welcome_brightness = 70,
    .welcome_tempo = 1,
    .welcome_zone_mask = 63,
    .welcome_color = "#2F81F7",
    .blind_spot_enabled = false,
    .blind_spot_brightness = 80,
    .blind_spot_night_brightness = 45,
    .blind_spot_areas = 7,
    .blind_spot_restore_delay_ms = 250,
    .seat_scenes_enabled = false,
    .seat_empty_slot = 6,
    .seat_occupied_slot = 5,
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
    .fsd_enabled = true,
    .stalk_control_version = 0,
    .fsd_auto_start_long_press = false,
    .fsd_auto_start_first_p2d = false,
    .fsd_auto_start_r2d_speed_kph = 15,
    .fsd_auto_start_confirm_frames = 3,
    .fsd_park_start_enabled = false,
    .enhanced_autopilot_enabled = false,
    .cabin_camera_disable_enabled = false,
    .v14_camera_disable_delay_sec = 5,
    .dnd_hands_on_downgrade_enabled = false,
    .dnd_hands_on_24_to_1 = false,
    .dnd_hands_on_124_to_0 = false,
    .isa_chime_suppress_enabled = false,
    .dnd_scroll_enabled = false,
    .dnd_scroll_mode = 0,
    .dnd_speed_periodic_enabled = false,
    .dnd_speed_period_min_ms = 800,
    .dnd_speed_period_max_ms = 1500,
    .battery_preheat_enabled = false,
    .battery_preheat_duration_min = 45,
    .canb_service_mode_enabled = false,
};

static bool cabin_ready = false;

static bool is_valid_seat_slot(uint8_t slot)
{
    return (slot >= 5u && slot <= 9u) || slot == 255u;
}

static void sanitize_cabin_cfg(void)
{
    if (cfg.revision == 0u) cfg.revision = 1u;
    if (!is_valid_seat_slot(cfg.seat_occupied_slot)) cfg.seat_occupied_slot = 5u;
    if (!is_valid_seat_slot(cfg.seat_empty_slot)) cfg.seat_empty_slot = 6u;
    if (cfg.uss_preset > 3u) cfg.uss_preset = 0u;
    if (cfg.uss_sdi_block_max > 511u) cfg.uss_sdi_block_max = 120u;
    if (cfg.uss_sdi_caution_max > 511u) cfg.uss_sdi_caution_max = 200u;
    if (cfg.uss_min_valid_sdi > 6u) cfg.uss_min_valid_sdi = 2u;
    if (cfg.uss_radar_block_max_raw > 255u) cfg.uss_radar_block_max_raw = 250u;
    if (cfg.welcome_style > 4u) cfg.welcome_style = 0u;
    if (cfg.welcome_trigger_mode > 1u) cfg.welcome_trigger_mode = 0u;
    if (cfg.welcome_brightness < 10u || cfg.welcome_brightness > 100u) cfg.welcome_brightness = 70u;
    if (cfg.welcome_tempo > 2u) cfg.welcome_tempo = 1u;
    if (cfg.welcome_zone_mask < 1u || cfg.welcome_zone_mask > 63u) cfg.welcome_zone_mask = 63u;
    if (cfg.welcome_color[0] != '#' || strlen(cfg.welcome_color) != 7u) {
        snprintf(cfg.welcome_color, sizeof(cfg.welcome_color), "#2F81F7");
    }
    if (cfg.blind_spot_brightness < 10u || cfg.blind_spot_brightness > 100u) cfg.blind_spot_brightness = 80u;
    if (cfg.blind_spot_night_brightness < 10u || cfg.blind_spot_night_brightness > 100u) cfg.blind_spot_night_brightness = 45u;
    if (cfg.blind_spot_areas < 1u || cfg.blind_spot_areas > 7u) cfg.blind_spot_areas = 7u;
    if (cfg.blind_spot_restore_delay_ms > 1000u) cfg.blind_spot_restore_delay_ms = 250u;
    for (int i = 0; i < 6; ++i) {
        if (cfg.ambient_zones[i].brightness > 100u) cfg.ambient_zones[i].brightness = 80u;
    }
    if (cfg.battery_preheat_duration_min != 15u && cfg.battery_preheat_duration_min != 30u &&
        cfg.battery_preheat_duration_min != 45u && cfg.battery_preheat_duration_min != 60u) {
        cfg.battery_preheat_duration_min = 45u;
    }
}

bool vehicle_cabin_build_ambient_679_frame(uint8_t zone_idx, uint8_t out_data[7])
{
    if (zone_idx >= 6u || out_data == NULL || !cfg.ambient_enabled) {
        return false;
    }
    const ambient_zone_cfg_t *z = &cfg.ambient_zones[zone_idx];
    uint8_t br = z->brightness > 100u ? 100u : z->brightness;
    out_data[0] = (uint8_t)((zone_idx & 0x07u) | (z->enabled ? 0x08u : 0x00u));
    out_data[1] = z->enabled ? 0x02u : 0x00u;
    out_data[2] = z->red;
    out_data[3] = z->green;
    out_data[4] = (uint8_t)(br & 0x7Fu);
    // FUN_ram_48128e64: (((d[6] & 0x01) << 5) | (d[5] >> 3)) == 0x3F, (d[4] & 0x7F) < 101
    out_data[5] = 0xF8u;
    out_data[6] = 0x01u;
    return true;
}

uint8_t vehicle_cabin_send_ambient_679_if_allowed(void)
{
    if (!cabin_ready || !cfg.ambient_enabled || !can_bus_tx_allowed() || can_bus_is_quiesced()) {
        return 0u;
    }
    uint8_t sent = 0u;
    for (uint8_t i = 0; i < 6u; ++i) {
        if (!cfg.ambient_zones[i].enabled) {
            continue;
        }
        uint8_t frame[7];
        if (vehicle_cabin_build_ambient_679_frame(i, frame)) {
            if (can_bus_transmit(1u, 0x679u, false, frame, 7u, 5) == ESP_OK) {
                sent++;
            }
        }
    }
    return sent;
}

void vehicle_cabin_init(void)
{
    nvs_handle_t h;
    if (nvs_open(CABIN_NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        size_t len = sizeof(cfg);
        if (nvs_get_blob(h, "cfg_v3", &cfg, &len) != ESP_OK || len != sizeof(cfg)) {
            len = sizeof(cfg);
            (void)len;
        }
        nvs_close(h);
    }
    if (nvs_open(VIN_NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        size_t len = sizeof(cfg.vin);
        nvs_get_str(h, "broadcast1", cfg.vin, &len);
        nvs_close(h);
    }
    sanitize_cabin_cfg();
    cabin_ready = true;
    audio_prompt_set_enabled(cfg.voice_enabled);
    ble_obstacle_set_enabled(cfg.ble_obstacle_enabled);
}

bool vehicle_cabin_gateway_enabled(void)
{
    return cabin_ready && cfg.gateway_enabled;
}

bool vehicle_cabin_dnd_enabled(void)
{
    return cabin_ready && cfg.dnd_enabled;
}

void vehicle_cabin_get_fsd_dnd_cfg(vehicle_fsd_dnd_cfg_t *out)
{
    if (out == NULL) return;
    out->dnd_enabled = cabin_ready && cfg.dnd_enabled;
    out->dnd_period_min_ms = cfg.dnd_speed_period_min_ms;
    out->dnd_period_max_ms = cfg.dnd_speed_period_max_ms;
    out->fsd_park_start_enabled = cfg.fsd_park_start_enabled;
    out->fsd_auto_start_first_p2d = cfg.fsd_auto_start_first_p2d;
    out->fsd_auto_start_r2d_speed_kph = cfg.fsd_auto_start_r2d_speed_kph;
    out->fsd_auto_start_confirm_frames = cfg.fsd_auto_start_confirm_frames;
}

static esp_err_t save_cabin(void)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(CABIN_NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_set_blob(h, "cfg_v3", &cfg, sizeof(cfg));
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

static bool hex_byte(char hi, char lo, uint8_t *out)
{
    int a = (hi >= '0' && hi <= '9') ? (hi - '0') :
            (hi >= 'a' && hi <= 'f') ? (hi - 'a' + 10) :
            (hi >= 'A' && hi <= 'F') ? (hi - 'A' + 10) : -1;
    int b = (lo >= '0' && lo <= '9') ? (lo - '0') :
            (lo >= 'a' && lo <= 'f') ? (lo - 'a' + 10) :
            (lo >= 'A' && lo <= 'F') ? (lo - 'A' + 10) : -1;
    if (a < 0 || b < 0) return false;
    *out = (uint8_t)((a << 4) | b);
    return true;
}

static bool parse_hex_color(const char *val, char *hash_out, uint8_t *r_out, uint8_t *g_out, uint8_t *b_out)
{
    if (val == NULL) return false;
    const char *p = val;
    if (strncmp(p, "%23", 3) == 0) {
        p += 3;
    } else if (*p == '#') {
        p += 1;
    }
    if (strlen(p) != 6u) return false;
    uint8_t r = 0, g = 0, b = 0;
    if (!hex_byte(p[0], p[1], &r) || !hex_byte(p[2], p[3], &g) || !hex_byte(p[4], p[5], &b)) {
        return false;
    }
    if (r_out) *r_out = r;
    if (g_out) *g_out = g;
    if (b_out) *b_out = b;
    if (hash_out) {
        snprintf(hash_out, 8, "#%02X%02X%02X", (unsigned)r, (unsigned)g, (unsigned)b);
    }
    return true;
}

esp_err_t ambient_config_handler(httpd_req_t *request)
{
    if (!cabin_ready) return send_json(request, "503 Service Unavailable", "{\"ok\":false,\"error\":\"settings_unavailable\"}");
    long driver_id = 0;
    {
        char q[64] = {0};
        if (httpd_req_get_url_query_len(request) > 0 &&
            httpd_req_get_url_query_len(request) < sizeof(q) &&
            httpd_req_get_url_query_str(request, q, sizeof(q)) == ESP_OK) {
            parse_int_param(q, "driverId", 0, 16, &driver_id);
        }
    }
    if (request->method == HTTP_POST) {
        if (!check_write(request)) return ESP_OK;
        char *params = malloc(768);
        if (params == NULL) {
            return send_json(request, "500 Internal Server Error", "{\"ok\":false,\"error\":\"oom\"}");
        }
        if (!read_params(request, params, 768)) {
            free(params);
            return send_json(request, "400 Bad Request", "{\"ok\":false,\"error\":\"invalid_request\"}");
        }
        parse_int_param(params, "driverId", 0, 16, &driver_id);
        long rev = 0;
        if (parse_int_param(params, "revision", 0, INT32_MAX, &rev) && (uint32_t)rev != cfg.revision) {
            free(params);
            return send_json(request, "409 Conflict", "{\"ok\":false,\"error\":\"stale_revision\"}");
        }
        parse_bool_param(params, "ambientEnabled", &cfg.ambient_enabled);
        parse_bool_param(params, "enabled", &cfg.ambient_enabled);
        parse_bool_param(params, "fsdCueEnabled", &cfg.ambient_fsd_cue_enabled);
        long v = 0;
        if (parse_int_param(params, "brightness", 0, 100, &v)) cfg.ambient_brightness = (uint8_t)v;
        parse_bool_param(params, "welcomeEnabled", &cfg.welcome_enabled);
        if (parse_int_param(params, "welcomeStyle", 0, 4, &v)) cfg.welcome_style = (uint8_t)v;
        if (parse_int_param(params, "welcomeTriggerMode", 0, 1, &v)) cfg.welcome_trigger_mode = (uint8_t)v;
        if (parse_int_param(params, "welcomeBrightness", 10, 100, &v)) cfg.welcome_brightness = (uint8_t)v;
        if (parse_int_param(params, "welcomeTempo", 0, 2, &v)) cfg.welcome_tempo = (uint8_t)v;
        if (parse_int_param(params, "welcomeZoneMask", 1, 63, &v)) cfg.welcome_zone_mask = (uint8_t)v;
        char cbuf[16];
        if (httpd_query_key_value(params, "welcomeColor", cbuf, sizeof(cbuf)) == ESP_OK) {
            parse_hex_color(cbuf, cfg.welcome_color, NULL, NULL, NULL);
        }
        parse_bool_param(params, "blindSpotEnabled", &cfg.blind_spot_enabled);
        if (parse_int_param(params, "blindSpotBrightness", 10, 100, &v)) cfg.blind_spot_brightness = (uint8_t)v;
        if (parse_int_param(params, "blindSpotNightBrightness", 10, 100, &v)) cfg.blind_spot_night_brightness = (uint8_t)v;
        if (parse_int_param(params, "blindSpotAreas", 1, 7, &v)) cfg.blind_spot_areas = (uint8_t)v;
        if (parse_int_param(params, "blindSpotRestoreDelayMs", 0, 1000, &v)) cfg.blind_spot_restore_delay_ms = (uint16_t)v;
        for (int i = 0; i < 6; ++i) {
            char key[20];
            snprintf(key, sizeof(key), "z%dEnabled", i);
            parse_bool_param(params, key, &cfg.ambient_zones[i].enabled);
            snprintf(key, sizeof(key), "z%dBrightness", i);
            if (parse_int_param(params, key, 0, 100, &v)) cfg.ambient_zones[i].brightness = (uint8_t)v;
            snprintf(key, sizeof(key), "z%dColor", i);
            if (httpd_query_key_value(params, key, cbuf, sizeof(cbuf)) == ESP_OK) {
                parse_hex_color(cbuf, NULL, &cfg.ambient_zones[i].red,
                                &cfg.ambient_zones[i].green, &cfg.ambient_zones[i].blue);
            }
        }
        free(params);
        cfg.revision++;
        sanitize_cabin_cfg();
        if (save_cabin() != ESP_OK) {
            return send_json(request, "500 Internal Server Error", "{\"ok\":false,\"error\":\"flash_write\"}");
        }
        (void)vehicle_cabin_send_ambient_679_if_allowed();
    }
    char *body = malloc(1792);
    if (body == NULL) {
        return send_json(request, "500 Internal Server Error", "{\"ok\":false,\"error\":\"oom\"}");
    }
    int pos = snprintf(body, 1792,
        "{\"ok\":true,\"driverId\":%ld,\"revision\":%lu,"
        "\"ambientEnabled\":%s,\"fsdCueEnabled\":%s,"
        "\"available\":true,\"blockedReason\":\"\",\"runtimeObservationFresh\":true,"
        "\"persistence\":\"stored\","
        "\"welcomeEnabled\":%s,\"welcomeStyle\":%u,\"welcomeTriggerMode\":%u,"
        "\"welcomeBrightness\":%u,\"welcomeTempo\":%u,\"welcomeZoneMask\":%u,\"welcomeColor\":\"%s\","
        "\"blindSpotEnabled\":%s,\"blindSpotBrightness\":%u,\"blindSpotNightBrightness\":%u,"
        "\"blindSpotAreas\":%u,\"blindSpotRestoreDelayMs\":%u,\"zones\":[",
        driver_id, (unsigned long)cfg.revision,
        cfg.ambient_enabled ? "true" : "false",
        cfg.ambient_fsd_cue_enabled ? "true" : "false",
        cfg.welcome_enabled ? "true" : "false",
        (unsigned)cfg.welcome_style, (unsigned)cfg.welcome_trigger_mode,
        (unsigned)cfg.welcome_brightness, (unsigned)cfg.welcome_tempo,
        (unsigned)cfg.welcome_zone_mask, cfg.welcome_color,
        cfg.blind_spot_enabled ? "true" : "false",
        (unsigned)cfg.blind_spot_brightness, (unsigned)cfg.blind_spot_night_brightness,
        (unsigned)cfg.blind_spot_areas, (unsigned)cfg.blind_spot_restore_delay_ms);
    for (int i = 0; i < 6 && pos > 0 && pos < 1792; ++i) {
        int n = snprintf(body + pos, (size_t)(1792 - pos),
            "%s{\"enabled\":%s,\"brightness\":%u,\"red\":%u,\"green\":%u,\"blue\":%u}",
            i ? "," : "",
            cfg.ambient_zones[i].enabled ? "true" : "false",
            (unsigned)cfg.ambient_zones[i].brightness,
            (unsigned)cfg.ambient_zones[i].red,
            (unsigned)cfg.ambient_zones[i].green,
            (unsigned)cfg.ambient_zones[i].blue);
        if (n < 0) {
            pos = -1;
            break;
        }
        pos += n;
    }
    if (pos < 0 || pos + 3 >= 1792) {
        free(body);
        return send_json(request, "500 Internal Server Error", "{\"ok\":false,\"error\":\"format_overflow\"}");
    }
    snprintf(body + pos, (size_t)(1792 - pos), "]}");
    esp_err_t ret = send_json(request, "200 OK", body);
    free(body);
    return ret;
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
        if (parse_int_param(params, "emptySlot", 0, 255, &v) && is_valid_seat_slot((uint8_t)v)) {
            cfg.seat_empty_slot = (uint8_t)v;
        }
        if (parse_int_param(params, "occupiedSlot", 0, 255, &v) && is_valid_seat_slot((uint8_t)v)) {
            cfg.seat_occupied_slot = (uint8_t)v;
        }
        cfg.revision++;
        if (save_cabin() != ESP_OK) {
            return send_json(request, "500 Internal Server Error", "{\"ok\":false,\"error\":\"flash_write\"}");
        }
        (void)vehicle_cabin_send_ambient_679_if_allowed();
    }
    char body[224];
    snprintf(body, sizeof(body),
        "{\"ok\":true,\"enabled\":%s,\"emptySlot\":%u,\"occupiedSlot\":%u,"
        "\"revision\":%lu,\"persistence\":\"stored\"}",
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
        (void)vehicle_cabin_send_ambient_679_if_allowed();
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
        (void)vehicle_cabin_send_ambient_679_if_allowed();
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
        if (parse_int_param(params, "gearUssDistancePreset", 0, 3, &v)) cfg.uss_preset = (uint8_t)v;
        if (parse_int_param(params, "gearUssMinValidSdi", 0, 6, &v)) cfg.uss_min_valid_sdi = (uint8_t)v;
        if (parse_int_param(params, "gearUssRadarBlockMaxRaw", 0, 255, &v)) cfg.uss_radar_block_max_raw = (uint16_t)v;
        if (parse_int_param(params, "gearUssSdiBlockMax", 0, 511, &v)) cfg.uss_sdi_block_max = (uint16_t)v;
        if (parse_int_param(params, "gearUssSdiCautionMax", 0, 511, &v)) cfg.uss_sdi_caution_max = (uint16_t)v;
        cfg.revision++;
        if (save_cabin() != ESP_OK) {
            return send_json(request, "500 Internal Server Error", "{\"ok\":false,\"error\":\"flash_write\"}");
        }
        (void)vehicle_cabin_send_ambient_679_if_allowed();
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
    return send_json(request, "200 OK",
        "{\"ok\":true,\"activeDriverId\":1,\"activeId\":1,"
        "\"autoRecognitionEnabled\":true,\"recognitionState\":\"manual\","
        "\"drivers\":[{\"id\":1,\"name\":\"Default\",\"active\":true,\"seatSlot\":1,"
        "\"lastUseSequence\":1,\"bindingDirty\":false,"
        "\"seat\":{\"valid\":true,\"track\":0,\"backrest\":0,\"lift\":0,\"tilt\":0,\"ageMs\":0},"
        "\"features\":{\"fsdEnabled\":true,\"enhancedAutopilotEnabled\":true,"
        "\"fsdAutoStartEnabled\":false,\"autoSpeedOffsetEnabled\":false,"
        "\"dndEnabled\":false,\"gearAutomationEnabled\":false,\"seatMemoryEnabled\":false}}],"
        "\"profiles\":[{\"id\":1,\"name\":\"Default\"}]}");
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
    char body[1536];
    snprintf(body, sizeof(body),
        "{\"ok\":true,\"revision\":%lu,\"fsdConfigRevision\":%lu,\"canCommsEnabled\":%s,"
        "\"can0TxEnabled\":%s,\"can1TxEnabled\":%s,\"can2TxEnabled\":%s,"
        "\"fsdEnabled\":%s,\"stalkControlVersion\":%u,"
        "\"fsdAutoStartLongPressEnabled\":%s,\"fsdAutoStartFirstParkToDriveEnabled\":%s,"
        "\"fsdAutoStartReverseToDriveSpeedKph\":%u,\"fsdAutoStartAvailableConfirmFrames\":%u,"
        "\"fsdParkStartEnabled\":%s,\"enhancedAutopilotEnabled\":%s,"
        "\"dndEnabled\":%s,\"cabinCameraDisableEnabled\":%s,\"v14CameraDisableDelaySec\":%u,"
        "\"dndHandsOnDowngradeEnabled\":%s,\"dndHandsOn24To1Enabled\":%s,\"dndHandsOn124To0Enabled\":%s,"
        "\"isaChimeSuppressEnabled\":%s,\"dndScrollEnabled\":%s,\"dndScrollMode\":%u,"
        "\"dndSpeedPeriodicEnabled\":%s,\"dndSpeedPeriodMinMs\":%u,\"dndSpeedPeriodMaxMs\":%u,"
        "\"gearAutomationEnabled\":%s,\"seatMemoryEnabled\":%s,"
        "\"batteryPreheatEnabled\":%s,\"batteryPreheatDurationMin\":%u,\"canbServiceModeEnabled\":%s}",
        (unsigned long)cfg.revision, (unsigned long)cfg.revision,
        cfg.can_comms_enabled ? "true" : "false",
        cfg.can0_tx_enabled ? "true" : "false", cfg.can1_tx_enabled ? "true" : "false",
        cfg.can2_tx_enabled ? "true" : "false",
        cfg.fsd_enabled ? "true" : "false", (unsigned)cfg.stalk_control_version,
        cfg.fsd_auto_start_long_press ? "true" : "false",
        cfg.fsd_auto_start_first_p2d ? "true" : "false",
        (unsigned)cfg.fsd_auto_start_r2d_speed_kph,
        (unsigned)cfg.fsd_auto_start_confirm_frames,
        cfg.fsd_park_start_enabled ? "true" : "false",
        cfg.enhanced_autopilot_enabled ? "true" : "false",
        cfg.dnd_enabled ? "true" : "false",
        cfg.cabin_camera_disable_enabled ? "true" : "false",
        (unsigned)cfg.v14_camera_disable_delay_sec,
        cfg.dnd_hands_on_downgrade_enabled ? "true" : "false",
        cfg.dnd_hands_on_24_to_1 ? "true" : "false",
        cfg.dnd_hands_on_124_to_0 ? "true" : "false",
        cfg.isa_chime_suppress_enabled ? "true" : "false",
        cfg.dnd_scroll_enabled ? "true" : "false", (unsigned)cfg.dnd_scroll_mode,
        cfg.dnd_speed_periodic_enabled ? "true" : "false",
        (unsigned)cfg.dnd_speed_period_min_ms, (unsigned)cfg.dnd_speed_period_max_ms,
        cfg.gear_automation_enabled ? "true" : "false",
        cfg.seat_memory_enabled ? "true" : "false",
        cfg.battery_preheat_enabled ? "true" : "false",
        (unsigned)cfg.battery_preheat_duration_min,
        cfg.canb_service_mode_enabled ? "true" : "false");
    return send_json(request, "200 OK", body);
}

esp_err_t global_save_handler(httpd_req_t *request)
{
    if (!check_write(request)) return ESP_OK;
    char params[1024];
    if (!read_params(request, params, sizeof(params))) {
        return send_json(request, "400 Bad Request", "{\"ok\":false,\"error\":\"invalid_request\"}");
    }
    parse_bool_param(params, "canCommsEnabled", &cfg.can_comms_enabled);
    parse_bool_param(params, "can0TxEnabled", &cfg.can0_tx_enabled);
    parse_bool_param(params, "can1TxEnabled", &cfg.can1_tx_enabled);
    parse_bool_param(params, "can2TxEnabled", &cfg.can2_tx_enabled);
    parse_bool_param(params, "fsdEnabled", &cfg.fsd_enabled);
    parse_bool_param(params, "fsdAutoStartLongPressEnabled", &cfg.fsd_auto_start_long_press);
    parse_bool_param(params, "fsdAutoStartFirstParkToDriveEnabled", &cfg.fsd_auto_start_first_p2d);
    parse_bool_param(params, "fsdParkStartEnabled", &cfg.fsd_park_start_enabled);
    parse_bool_param(params, "enhancedAutopilotEnabled", &cfg.enhanced_autopilot_enabled);
    parse_bool_param(params, "dndEnabled", &cfg.dnd_enabled);
    parse_bool_param(params, "cabinCameraDisableEnabled", &cfg.cabin_camera_disable_enabled);
    parse_bool_param(params, "dndHandsOnDowngradeEnabled", &cfg.dnd_hands_on_downgrade_enabled);
    parse_bool_param(params, "dndHandsOn24To1Enabled", &cfg.dnd_hands_on_24_to_1);
    parse_bool_param(params, "dndHandsOn124To0Enabled", &cfg.dnd_hands_on_124_to_0);
    parse_bool_param(params, "isaChimeSuppressEnabled", &cfg.isa_chime_suppress_enabled);
    parse_bool_param(params, "dndScrollEnabled", &cfg.dnd_scroll_enabled);
    parse_bool_param(params, "dndSpeedPeriodicEnabled", &cfg.dnd_speed_periodic_enabled);
    parse_bool_param(params, "gearAutomationEnabled", &cfg.gear_automation_enabled);
    parse_bool_param(params, "seatMemoryEnabled", &cfg.seat_memory_enabled);
    parse_bool_param(params, "batteryPreheatEnabled", &cfg.battery_preheat_enabled);
    parse_bool_param(params, "canbServiceModeEnabled", &cfg.canb_service_mode_enabled);
    long v = 0;
    if (parse_int_param(params, "stalkControlVersion", 0, 20, &v)) cfg.stalk_control_version = (uint8_t)v;
    if (parse_int_param(params, "batteryPreheatDurationMin", 15, 60, &v) &&
        (v == 15 || v == 30 || v == 45 || v == 60)) {
        cfg.battery_preheat_duration_min = (uint8_t)v;
    }
    if (parse_int_param(params, "fsdAutoStartReverseToDriveSpeedKph", 0, 120, &v)) cfg.fsd_auto_start_r2d_speed_kph = (uint16_t)v;
    if (parse_int_param(params, "fsdAutoStartAvailableConfirmFrames", 1, 50, &v)) cfg.fsd_auto_start_confirm_frames = (uint8_t)v;
    if (parse_int_param(params, "v14CameraDisableDelaySec", 0, 60, &v)) cfg.v14_camera_disable_delay_sec = (uint8_t)v;
    if (parse_int_param(params, "dndScrollMode", 0, 4, &v)) cfg.dnd_scroll_mode = (uint8_t)v;
    if (parse_int_param(params, "dndSpeedPeriodMinMs", 100, 10000, &v)) cfg.dnd_speed_period_min_ms = (uint16_t)v;
    if (parse_int_param(params, "dndSpeedPeriodMaxMs", 100, 15000, &v)) cfg.dnd_speed_period_max_ms = (uint16_t)v;
    cfg.revision++;
    if (save_cabin() != ESP_OK) {
        return send_json(request, "500 Internal Server Error", "{\"ok\":false,\"error\":\"flash_write\"}");
    }
    return global_config_handler(request);
}
