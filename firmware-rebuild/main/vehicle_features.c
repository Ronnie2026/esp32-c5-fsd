#include "vehicle_features.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "can_bus.h"
#include "can_control_loop.h"
#include "can_helpers.h"
#include "firmware_online_status.h"
#include "firmware_upload.h"
#include "management_auth.h"
#include "management_network.h"
#include "nvs.h"
#include "tesla_can.h"

#define TAG "veh_feat"
#define FEAT_NVS_NS "p4_features"

typedef struct {
    uint32_t revision;
    uint8_t assist_mode;
    uint8_t v14_activation_mode;
    bool lane_change_enabled;
    bool fsd_activation_enabled;
    bool fsd_auto_start_enabled;
    bool voice_control;
    bool uss_radar;
    bool seat_scenes;
    bool custom_speed_enabled;
    bool low_speed_fixed_enabled;
    uint8_t low_speed_fixed_kph;
    int8_t low_speed_v12_offset_q4;
    int8_t low_speed_v13_offset_pct;
    int8_t low_speed_v14_offset_pct;
    bool rear_fog_enabled;
    bool rear_fog_pilot_enabled;
    bool reverse_rear_fog_steady_enabled;
    bool reverse_warning_enabled;
    int16_t mild_decel_cx100;
    int16_t hard_decel_cx100;
} vehicle_features_cfg_t;

static vehicle_features_cfg_t feat_cfg = {
    .revision = 1,
    .assist_mode = 0,
    .v14_activation_mode = 0,
    .lane_change_enabled = true,
    .fsd_activation_enabled = true,
    .fsd_auto_start_enabled = false,
    .voice_control = false,
    .uss_radar = false,
    .seat_scenes = false,
    .custom_speed_enabled = false,
    .low_speed_fixed_enabled = false,
    .low_speed_fixed_kph = 30,
    .low_speed_v12_offset_q4 = 0,
    .low_speed_v13_offset_pct = 0,
    .low_speed_v14_offset_pct = 0,
    .rear_fog_enabled = false,
    .rear_fog_pilot_enabled = false,
    .reverse_rear_fog_steady_enabled = false,
    .reverse_warning_enabled = false,
    .mild_decel_cx100 = 150,
    .hard_decel_cx100 = 350,
};

static bool feat_ready = false;
static bool rear_fog_pilot_active = false;

void vehicle_features_init(void)
{
    nvs_handle_t h;
    if (nvs_open(FEAT_NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        size_t len = sizeof(feat_cfg);
        nvs_get_blob(h, "cfg_v1", &feat_cfg, &len);
        nvs_close(h);
    }
    feat_ready = true;
}

vehicle_feature_flags_t vehicle_features_get_flags(void)
{
    vehicle_feature_flags_t flags = {
        .assist_mode = feat_cfg.assist_mode,
        .v14_activation_mode = feat_cfg.v14_activation_mode,
        .fsd_activation_enabled = feat_cfg.fsd_activation_enabled,
        .fsd_auto_start = feat_cfg.fsd_auto_start_enabled,
        .rear_fog_enabled = feat_cfg.rear_fog_enabled,
        .speed_target_enabled = feat_cfg.custom_speed_enabled || feat_cfg.low_speed_fixed_enabled,
        .target_speed_kph = feat_cfg.low_speed_fixed_enabled ? feat_cfg.low_speed_fixed_kph : 0u,
    };
    return flags;
}

static esp_err_t save_features(void)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(FEAT_NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_set_blob(h, "cfg_v1", &feat_cfg, sizeof(feat_cfg));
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

static bool check_write_preconditions(httpd_req_t *request)
{
    if (!feat_ready) {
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

esp_err_t assist_mode_config_handler(httpd_req_t *request)
{
    if (!feat_ready) return send_json(request, "503 Service Unavailable", "{\"ok\":false,\"error\":\"settings_unavailable\"}");
    if (request->method == HTTP_POST) {
        if (!check_write_preconditions(request)) return ESP_OK;
        char params[128];
        long mode = 0;
        if (!read_params(request, params, sizeof(params)) ||
            !parse_int_param(params, "mode", 0, 4, &mode)) {
            return send_json(request, "400 Bad Request", "{\"ok\":false,\"error\":\"invalid_mode\"}");
        }
        feat_cfg.assist_mode = (uint8_t)mode;
        feat_cfg.revision++;
        if (save_features() != ESP_OK) {
            return send_json(request, "500 Internal Server Error", "{\"ok\":false,\"error\":\"flash_write\"}");
        }
    }
    char body[128];
    snprintf(body, sizeof(body), "{\"ok\":true,\"mode\":%u,\"revision\":%lu}",
             (unsigned)feat_cfg.assist_mode, (unsigned long)feat_cfg.revision);
    return send_json(request, "200 OK", body);
}

esp_err_t v14_activation_mode_config_handler(httpd_req_t *request)
{
    if (!feat_ready) return send_json(request, "503 Service Unavailable", "{\"ok\":false,\"error\":\"mode_store_unavailable\"}");
    if (request->method == HTTP_POST) {
        if (!check_write_preconditions(request)) return ESP_OK;
        char params[128];
        long mode = 0;
        if (!read_params(request, params, sizeof(params)) ||
            !parse_int_param(params, "mode", 0, 3, &mode)) {
            return send_json(request, "400 Bad Request", "{\"ok\":false,\"error\":\"invalid_mode\"}");
        }
        long rev = 0;
        if (parse_int_param(params, "revision", 0, INT32_MAX, &rev) && (uint32_t)rev != feat_cfg.revision) {
            return send_json(request, "409 Conflict", "{\"ok\":false,\"error\":\"stale_revision\"}");
        }
        feat_cfg.v14_activation_mode = (uint8_t)mode;
        feat_cfg.revision++;
        if (save_features() != ESP_OK) {
            return send_json(request, "500 Internal Server Error", "{\"ok\":false,\"error\":\"mode_apply_failed\"}");
        }
    }
    char body[192];
    snprintf(body, sizeof(body),
             "{\"ok\":true,\"mode\":%u,\"revision\":%lu,\"persistence\":\"stored\",\"ownerPersistence\":\"stored\"}",
             (unsigned)feat_cfg.v14_activation_mode, (unsigned long)feat_cfg.revision);
    return send_json(request, "200 OK", body);
}

esp_err_t fsd_activation_config_handler(httpd_req_t *request)
{
    if (!feat_ready) return send_json(request, "503 Service Unavailable", "{\"ok\":false,\"error\":\"settings_unavailable\"}");
    if (request->method == HTTP_POST) {
        if (!check_write_preconditions(request)) return ESP_OK;
        char params[128];
        bool en = false;
        if (!read_params(request, params, sizeof(params)) ||
            !parse_bool_param(params, "enabled", &en)) {
            return send_json(request, "400 Bad Request", "{\"ok\":false,\"error\":\"invalid_request\"}");
        }
        feat_cfg.fsd_activation_enabled = en;
        if (save_features() != ESP_OK) {
            return send_json(request, "500 Internal Server Error", "{\"ok\":false,\"error\":\"flash_write\"}");
        }
    }
    char body[96];
    snprintf(body, sizeof(body), "{\"ok\":true,\"enabled\":%s}", feat_cfg.fsd_activation_enabled ? "true" : "false");
    return send_json(request, "200 OK", body);
}

esp_err_t fsd_auto_start_master_handler(httpd_req_t *request)
{
    if (!check_write_preconditions(request)) return ESP_OK;
    char params[128];
    bool en = false;
    if (!read_params(request, params, sizeof(params)) ||
        !parse_bool_param(params, "enabled", &en)) {
        return send_json(request, "400 Bad Request", "{\"ok\":false,\"error\":\"invalid_request\"}");
    }
    feat_cfg.fsd_auto_start_enabled = en;
    feat_cfg.revision++;
    if (save_features() != ESP_OK) {
        return send_json(request, "500 Internal Server Error", "{\"ok\":false,\"error\":\"flash_write\"}");
    }
    char body[192];
    snprintf(body, sizeof(body),
             "{\"ok\":true,\"ramApplied\":true,\"flashOk\":true,\"persistence\":\"stored\","
             "\"revision\":%lu,\"enabled\":%s}",
             (unsigned long)feat_cfg.revision,
             feat_cfg.fsd_auto_start_enabled ? "true" : "false");
    return send_json(request, "200 OK", body);
}

esp_err_t speed_target_config_handler(httpd_req_t *request)
{
    (void)request;
    if (!feat_ready) return send_json(request, "503 Service Unavailable", "{\"ok\":false,\"error\":\"settings_unavailable\"}");
    char body[320];
    snprintf(body, sizeof(body),
        "{\"ok\":true,\"driverId\":0,\"revision\":%lu,\"customSpeedEnabled\":%s,"
        "\"lowSpeedFixedEnabled\":%s,\"lowSpeedFixedKph\":%u,"
        "\"lowSpeedV12OffsetRawQ4\":%d,\"lowSpeedV13OffsetPct\":%d,\"lowSpeedV14OffsetPct\":%d}",
        (unsigned long)feat_cfg.revision, feat_cfg.custom_speed_enabled ? "true" : "false",
        feat_cfg.low_speed_fixed_enabled ? "true" : "false", (unsigned)feat_cfg.low_speed_fixed_kph,
        (int)feat_cfg.low_speed_v12_offset_q4, (int)feat_cfg.low_speed_v13_offset_pct,
        (int)feat_cfg.low_speed_v14_offset_pct);
    return send_json(request, "200 OK", body);
}

esp_err_t speed_target_save_handler(httpd_req_t *request)
{
    if (!check_write_preconditions(request)) return ESP_OK;
    char params[256];
    if (!read_params(request, params, sizeof(params))) {
        return send_json(request, "400 Bad Request", "{\"ok\":false,\"error\":\"invalid_speed_target\"}");
    }
    long rev = 0;
    if (parse_int_param(params, "revision", 0, INT32_MAX, &rev) && (uint32_t)rev != feat_cfg.revision) {
        return send_json(request, "409 Conflict", "{\"ok\":false,\"error\":\"stale_revision\"}");
    }

    vehicle_features_cfg_t next = feat_cfg;
    parse_bool_param(params, "customSpeedEnabled", &next.custom_speed_enabled);
    parse_bool_param(params, "lowSpeedFixedEnabled", &next.low_speed_fixed_enabled);
    long val = 0;
    if (parse_int_param(params, "lowSpeedFixedKph", 10, 150, &val)) next.low_speed_fixed_kph = (uint8_t)val;
    if (parse_int_param(params, "lowSpeedV12OffsetRawQ4", -80, 80, &val)) next.low_speed_v12_offset_q4 = (int8_t)val;
    if (parse_int_param(params, "lowSpeedV13OffsetPct", -30, 30, &val)) next.low_speed_v13_offset_pct = (int8_t)val;
    if (parse_int_param(params, "lowSpeedV14OffsetPct", -30, 30, &val)) next.low_speed_v14_offset_pct = (int8_t)val;
    next.revision++;

    feat_cfg = next;
    if (save_features() != ESP_OK) {
        return send_json(request, "500 Internal Server Error", "{\"ok\":false,\"error\":\"flash_write\"}");
    }
    return speed_target_config_handler(request);
}

esp_err_t rear_fog_config_handler(httpd_req_t *request)
{
    if (!feat_ready) return send_json(request, "503 Service Unavailable", "{\"ok\":false,\"error\":\"settings_unavailable\"}");
    if (request->method == HTTP_POST) {
        if (!check_write_preconditions(request)) return ESP_OK;
        char params[256];
        if (!read_params(request, params, sizeof(params))) {
            return send_json(request, "400 Bad Request", "{\"ok\":false,\"error\":\"invalid_request\"}");
        }
        parse_bool_param(params, "enabled", &feat_cfg.rear_fog_enabled);
        parse_bool_param(params, "rearFogPilotEnabled", &feat_cfg.rear_fog_pilot_enabled);
        parse_bool_param(params, "reverseRearFogSteadyEnabled", &feat_cfg.reverse_rear_fog_steady_enabled);
        parse_bool_param(params, "reverseWarningEnabled", &feat_cfg.reverse_warning_enabled);
        long v = 0;
        if (parse_int_param(params, "mildDecelCx100", 50, 500, &v)) feat_cfg.mild_decel_cx100 = (int16_t)v;
        if (parse_int_param(params, "hardDecelCx100", 100, 900, &v)) feat_cfg.hard_decel_cx100 = (int16_t)v;
        if (save_features() != ESP_OK) {
            return send_json(request, "500 Internal Server Error", "{\"ok\":false,\"error\":\"flash_write\"}");
        }
    }
    char body[280];
    snprintf(body, sizeof(body),
        "{\"ok\":true,\"enabled\":%s,\"rearFogPilotEnabled\":%s,"
        "\"reverseRearFogSteadyEnabled\":%s,\"reverseWarningEnabled\":%s,"
        "\"mildDecelCx100\":%d,\"hardDecelCx100\":%d,\"persistence\":\"stored\"}",
        feat_cfg.rear_fog_enabled ? "true" : "false",
        feat_cfg.rear_fog_pilot_enabled ? "true" : "false",
        feat_cfg.reverse_rear_fog_steady_enabled ? "true" : "false",
        feat_cfg.reverse_warning_enabled ? "true" : "false",
        (int)feat_cfg.mild_decel_cx100, (int)feat_cfg.hard_decel_cx100);
    return send_json(request, "200 OK", body);
}

esp_err_t rear_fog_runtime_handler(httpd_req_t *request)
{
    if (!check_write_preconditions(request)) return ESP_OK;
    char params[64];
    bool active = rear_fog_pilot_active;
    if (read_params(request, params, sizeof(params))) {
        parse_bool_param(params, "enabled", &active);
        parse_bool_param(params, "rearFogPilotActive", &active);
    }
    rear_fog_pilot_active = active;
    char body[96];
    snprintf(body, sizeof(body), "{\"ok\":true,\"enabled\":%s,\"rearFogPilotActive\":%s}",
             feat_cfg.rear_fog_enabled ? "true" : "false",
             rear_fog_pilot_active ? "true" : "false");
    return send_json(request, "200 OK", body);
}

esp_err_t torque_nag_status_handler(httpd_req_t *request)
{
    (void)request;
    tesla_can_state_t s = tesla_can_snapshot();
    int64_t now_us = esp_timer_get_time();
    uint32_t das_age_ms = s.last_frame_us > 0 ? (uint32_t)((now_us - s.last_frame_us) / 1000) : 0;
    bool das_seen = s.id_399_count > 0;
    bool das_fresh = s.last_frame_us > 0 && das_age_ms < 1000;
    bool das_valid = s.id_399_csum_ok && das_fresh;
    bool tx_allowed = can_bus_tx_allowed();
    const char *block_reason = !tx_allowed ? "can-tx-locked"
        : (!das_seen ? "das-missing" : (!das_fresh ? "das-stale" : (!s.id_399_csum_ok ? "das-state" : "ready")));

    can_control_status_t ctrl = can_control_status_snapshot();
    can_helpers_state_t hsnap = can_helpers_snapshot();
    const char *phase = (ctrl.dnd_phase[0] != '\0') ? ctrl.dnd_phase
        : (!feat_cfg.fsd_activation_enabled ? "disabled"
        : (!tx_allowed ? "monitor-only" : (ctrl.armed ? "arming" : "wait-das")));
    const char *dnd_reason = (ctrl.dnd_block_reason[0] != '\0' && strcmp(ctrl.dnd_block_reason, "none") != 0)
        ? ctrl.dnd_block_reason : block_reason;
    char body[1280];
    snprintf(body, sizeof(body),
        "{\"ok\":true,\"configuredEnabled\":%s,\"effectiveEnabled\":%s,\"pending\":false,\"canTxAllowed\":%s,"
        "\"phase\":\"%s\",\"blockReason\":\"%s\",\"directionSource\":\"none\","
        "\"dasSeen\":%s,\"dasValid\":%s,\"dasFresh\":%s,\"dasHos\":%u,\"dasAgeMs\":%lu,"
        "\"steeringAngleDeciDeg\":%ld,\"observedTorqueCentiNm\":0,\"targetTorqueCentiNm\":0,"
        "\"lastTransmittedTorqueCentiNm\":0,\"lastSourceAgeUs\":0,\"oemFrameCount\":0,\"dasFrameCount\":%lu,"
        "\"txAccepted\":%lu,\"txSuccess\":%lu,\"txFailure\":%lu,\"submitRejected\":%lu,"
        "\"terminalTimeout\":0,\"dropStale\":0,\"dropPending\":0,\"dropOwnEcho\":0,"
        "\"checksumReject\":0,\"invalidTorqueReject\":0,\"counterCollisions\":0,"
        "\"lastCounterCollisionGapUs\":0,\"lateReceipt\":0,\"lastErrorFlags\":0,"
        "\"dndWindowMs\":%u,\"dndEnterCount\":%lu,\"dndExitCount\":%lu,"
        "\"fsdAutoState\":%u,\"c3c2ConfirmState\":%u,\"c3c2ConfirmCount\":%lu,\"v14ActivationMode\":%u,"
        "\"controlArmed\":%s,\"sessionEpoch\":%lu,\"rewrittenCount\":%lu,\"txSubmittedCount\":%lu,"
        "\"periodicTxCount\":%lu,\"helperTxCount\":%lu,\"subStateMask\":%u,"
        "\"speedLimitKph\":%u,\"state346\":%u,"
        "\"txBlockedListenOnly\":%lu,\"lastTxSeq\":%lu,\"controlBlockReason\":\"%s\"}",
        (ctrl.dnd_configured_enabled || feat_cfg.fsd_activation_enabled) ? "true" : "false",
        ctrl.dnd_effective_enabled ? "true" : "false",
        tx_allowed ? "true" : "false", phase, dnd_reason,
        das_seen ? "true" : "false", das_valid ? "true" : "false", das_fresh ? "true" : "false",
        (unsigned)s.das_hos, (unsigned long)das_age_ms,
        (long)(hsnap.val_257_valid ? hsnap.val_257_scaled : 0),
        (unsigned long)s.id_399_count,
        (unsigned long)ctrl.tx_submitted_count, (unsigned long)ctrl.tx_submitted_count,
        (unsigned long)ctrl.tx_failed_count, (unsigned long)ctrl.tx_blocked_safety,
        (unsigned)ctrl.dnd_window_ms, (unsigned long)ctrl.dnd_enter_count, (unsigned long)ctrl.dnd_exit_count,
        (unsigned)ctrl.fsd_auto_state, (unsigned)ctrl.c3c2_confirm_state,
        (unsigned long)ctrl.c3c2_confirm_count, (unsigned)ctrl.v14_activation_mode,
        ctrl.armed ? "true" : "false", (unsigned long)ctrl.session_epoch,
        (unsigned long)ctrl.rewritten_count, (unsigned long)ctrl.tx_submitted_count,
        (unsigned long)ctrl.periodic_tx_count, (unsigned long)ctrl.helper_tx_count,
        (unsigned)ctrl.sub_state_mask,
        (unsigned)hsnap.speed_limit_kph, (unsigned)hsnap.state_346_mapped,
        (unsigned long)ctrl.tx_blocked_listen_only, (unsigned long)ctrl.tx_seq24,
        ctrl.block_reason);
    return send_json(request, "200 OK", body);
}

esp_err_t autopark_status_handler(httpd_req_t *request)
{
    (void)request;
    tesla_can_state_t s = tesla_can_snapshot();
    const char *st = s.id_399_count == 0 ? "Invalid" : (s.id_399_csum_ok ? "Ok" : "Stale");
    char body[512];
    snprintf(body, sizeof(body),
        "{\"ok\":true,\"state\":\"%s\",\"canTxAllowed\":%s,\"gearValid\":%s,\"dasCsumOk\":%s,"
        "\"id293CsumOk\":%s,\"autoparkMode\":%u,\"autoparkSubstate\":%u,\"autoparkFlags\":%u,"
        "\"id30aValid\":%s,\"driverSeatOccupancyRaw\":%u,\"driverSeatBuckleRaw\":%u,"
        "\"driverSeatbeltConfirmed\":%s,\"ussFrontValid\":%s,\"ussRearValid\":%s,"
        "\"active\":false}",
        st, can_bus_tx_allowed() ? "true" : "false",
        s.gear_valid ? "true" : "false", s.id_399_csum_ok ? "true" : "false",
        s.id_293_csum_ok ? "true" : "false", (unsigned)s.autopark_mode,
        (unsigned)s.autopark_substate, (unsigned)s.autopark_flags,
        s.id_30a_valid ? "true" : "false", (unsigned)s.driver_seat_occupancy_raw,
        (unsigned)s.driver_seat_buckle_raw, s.driver_seatbelt_confirmed ? "true" : "false",
        s.uss_front_valid ? "true" : "false", s.uss_rear_valid ? "true" : "false");
    return send_json(request, "200 OK", body);
}

esp_err_t autopark_control_handler(httpd_req_t *request)
{
    if (!check_write_preconditions(request)) return ESP_OK;
    if (!can_bus_tx_allowed()) {
        return send_json(request, "403 Forbidden", "{\"ok\":false,\"error\":\"can_tx_locked_listen_only\"}");
    }
    if (can_bus_is_quiesced()) {
        return send_json(request, "409 Conflict", "{\"ok\":false,\"error\":\"can_bus_quiesced\"}");
    }
    tesla_can_state_t s = tesla_can_snapshot();
    if (!s.id_293_csum_ok || !s.gear_valid) {
        return send_json(request, "409 Conflict", "{\"ok\":false,\"error\":\"autopark_preconditions_unmet\"}");
    }
    char body[192];
    snprintf(body, sizeof(body),
        "{\"ok\":true,\"canTxAllowed\":true,\"autoparkMode\":%u,\"autoparkSubstate\":%u,\"gear\":%u}",
        (unsigned)s.autopark_mode, (unsigned)s.autopark_substate, (unsigned)s.gear);
    return send_json(request, "200 OK", body);
}

esp_err_t ap_features_config_handler(httpd_req_t *request)
{
    (void)request;
    if (!feat_ready) return send_json(request, "503 Service Unavailable", "{\"ok\":false,\"error\":\"settings_unavailable\"}");
    char body[320];
    snprintf(body, sizeof(body),
        "{\"ok\":true,\"driverId\":0,\"revision\":%lu,\"assistMode\":%u,"
        "\"laneChangeEnabled\":%s,\"v14ActMode\":%u,"
        "\"voiceControl\":%s,\"ussRadar\":%s,\"seatScenes\":%s}",
        (unsigned long)feat_cfg.revision, (unsigned)feat_cfg.assist_mode,
        feat_cfg.lane_change_enabled ? "true" : "false", (unsigned)feat_cfg.v14_activation_mode,
        feat_cfg.voice_control ? "true" : "false",
        feat_cfg.uss_radar ? "true" : "false",
        feat_cfg.seat_scenes ? "true" : "false");
    return send_json(request, "200 OK", body);
}

esp_err_t ap_features_save_handler(httpd_req_t *request)
{
    if (!check_write_preconditions(request)) return ESP_OK;
    char params[256];
    if (!read_params(request, params, sizeof(params))) {
        return send_json(request, "400 Bad Request", "{\"ok\":false,\"error\":\"invalid_ap_config\"}");
    }
    long rev = 0;
    if (parse_int_param(params, "revision", 0, INT32_MAX, &rev) && (uint32_t)rev != feat_cfg.revision) {
        return send_json(request, "409 Conflict", "{\"ok\":false,\"error\":\"stale_revision\"}");
    }
    vehicle_features_cfg_t next = feat_cfg;
    long v = 0;
    if (parse_int_param(params, "assistMode", 0, 4, &v)) next.assist_mode = (uint8_t)v;
    if (parse_int_param(params, "v14ActMode", 0, 3, &v)) next.v14_activation_mode = (uint8_t)v;
    parse_bool_param(params, "laneChangeEnabled", &next.lane_change_enabled);
    parse_bool_param(params, "voiceControl", &next.voice_control);
    parse_bool_param(params, "ussRadar", &next.uss_radar);
    parse_bool_param(params, "seatScenes", &next.seat_scenes);
    next.revision++;

    feat_cfg = next;
    if (save_features() != ESP_OK) {
        return send_json(request, "500 Internal Server Error", "{\"ok\":false,\"error\":\"flash_write\"}");
    }
    return ap_features_config_handler(request);
}
