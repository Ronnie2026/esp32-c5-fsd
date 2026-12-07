#include "vehicle_protocol.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "management_auth.h"
#include "management_network.h"
#include "nvs.h"

#define TAG "veh_proto"
#define PROTO_NVS_NS "p4_proto"

static vehicle_protocol_config_t proto_cfg = {
    .revision = 1,
    .automatic = true,
    .hardware = 0,
    .fsd = 0,
    .activation = 0,
    .gear = 0,
    .turn = 0,
    .lighting = 0,
    .activation_count = 0,
    .architecture = 1,
};
static bool proto_ready = false;

static void sanitize_protocol_cfg(vehicle_protocol_config_t *c)
{
    if (c->revision <= 0) c->revision = 1;
    if (c->architecture != 1u && c->architecture != 2u) c->architecture = 1u;
    if (c->hardware != 0u && c->hardware != 1u && c->hardware != 3u && c->hardware != 4u) c->hardware = 0u;
    if (c->fsd != 0u && c->fsd != 12u && c->fsd != 13u && c->fsd != 14u) c->fsd = 0u;
    if (c->activation > 2u) c->activation = 0u;
    if (c->gear > 2u) c->gear = 0u;
    if (c->turn > 2u) c->turn = 0u;
    if (c->lighting > 2u) c->lighting = 0u;
    if (c->activation_count > 2u) c->activation_count = 0u;
}

void vehicle_protocol_init(void)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(PROTO_NVS_NS, NVS_READONLY, &h);
    if (err == ESP_OK) {
        size_t len = sizeof(proto_cfg);
        nvs_get_blob(h, "config_v1", &proto_cfg, &len);
        nvs_close(h);
    }
    sanitize_protocol_cfg(&proto_cfg);
    proto_ready = true;
}

vehicle_protocol_config_t vehicle_protocol_get(void)
{
    return proto_cfg;
}

static esp_err_t send_json(httpd_req_t *request, const char *status, const char *body)
{
    esp_err_t error = httpd_resp_set_status(request, status);
    if (error == ESP_OK) error = httpd_resp_set_type(request, "application/json");
    if (error == ESP_OK) error = httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    return error == ESP_OK ? httpd_resp_sendstr(request, body) : error;
}

static bool read_u8_param(const char *query, const char *key, uint8_t *out)
{
    char val[12];
    if (httpd_query_key_value(query, key, val, sizeof(val)) != ESP_OK) return false;
    char *end = NULL;
    unsigned long v = strtoul(val, &end, 10);
    if (end == val || *end != '\0' || v > 255) return false;
    *out = (uint8_t)v;
    return true;
}

static const char *source_for(uint8_t value, bool automatic)
{
    if (value == 0u) return "unknown";
    return automatic ? "config" : "manual";
}

esp_err_t vehicle_protocol_config_handler(httpd_req_t *request)
{
    if (!proto_ready) {
        return send_json(request, "503 Service Unavailable", "{\"ok\":false,\"error\":\"settings_unavailable\"}");
    }

    if (request->method == HTTP_POST) {
        if (!management_request_is_local(request)) {
            return send_json(request, "403 Forbidden", "{\"ok\":false,\"error\":\"unexpected_origin\"}");
        }
        if (!management_auth_is_authenticated(request)) {
            return send_json(request, "401 Unauthorized", "{\"ok\":false,\"error\":\"auth_required\"}");
        }
        char body[320] = {0};
        if (request->content_len > 0 && request->content_len < sizeof(body)) {
            int r = httpd_req_recv(request, body, request->content_len);
            if (r <= 0) {
                return send_json(request, "400 Bad Request", "{\"ok\":false,\"error\":\"invalid_request\"}");
            }
            body[r] = '\0';
        } else if (httpd_req_get_url_query_len(request) > 0 &&
                   httpd_req_get_url_query_len(request) < sizeof(body)) {
            httpd_req_get_url_query_str(request, body, sizeof(body));
        }

        vehicle_protocol_config_t next = proto_cfg;
        char val[16];
        if (httpd_query_key_value(body, "revision", val, sizeof(val)) == ESP_OK) {
            long req_rev = strtol(val, NULL, 10);
            if (req_rev > 0 && req_rev != proto_cfg.revision) {
                return send_json(request, "409 Conflict", "{\"ok\":false,\"error\":\"stale_revision\"}");
            }
        }
        if (httpd_query_key_value(body, "automatic", val, sizeof(val)) == ESP_OK) {
            next.automatic = (strcmp(val, "1") == 0 || strcmp(val, "true") == 0);
        }
        read_u8_param(body, "hardware", &next.hardware);
        read_u8_param(body, "fsd", &next.fsd);
        read_u8_param(body, "activation", &next.activation);
        read_u8_param(body, "gear", &next.gear);
        read_u8_param(body, "turn", &next.turn);
        read_u8_param(body, "lighting", &next.lighting);
        read_u8_param(body, "activationCount", &next.activation_count);
        read_u8_param(body, "architecture", &next.architecture);
        sanitize_protocol_cfg(&next);
        next.revision = (proto_cfg.revision >= INT32_MAX - 1) ? 1 : (proto_cfg.revision + 1);

        nvs_handle_t h;
        esp_err_t err = nvs_open(PROTO_NVS_NS, NVS_READWRITE, &h);
        if (err == ESP_OK) {
            err = nvs_set_blob(h, "config_v1", &next, sizeof(next));
            if (err == ESP_OK) err = nvs_commit(h);
            nvs_close(h);
        }
        if (err != ESP_OK) {
            return send_json(request, "500 Internal Server Error", "{\"ok\":false,\"error\":\"flash_write\"}");
        }
        proto_cfg = next;
    }

    char *resp = malloc(1280);
    if (resp == NULL) {
        return send_json(request, "500 Internal Server Error", "{\"ok\":false,\"error\":\"oom\"}");
    }
    const bool au = proto_cfg.automatic;
    const unsigned arch = (unsigned)proto_cfg.architecture;
    int len = snprintf(resp, 1280,
        "{\"ok\":true,\"formatVersion\":4,\"revision\":%" PRId32 ","
        "\"automatic\":%s,\"pendingReboot\":false,\"pendingApply\":false,\"busy\":false,"
        "\"persistence\":\"stored\","
        "\"hardware\":%u,\"fsd\":%u,\"activation\":%u,\"gear\":%u,"
        "\"turn\":%u,\"lighting\":%u,\"activationCount\":%u,\"architecture\":%u,"
        "\"cachedActivationCount\":%u,\"resolvedActivationCount\":%u,"
        "\"cachedArchitecture\":{\"value\":%u,\"conflict\":false,\"source\":\"config\"},"
        "\"active\":{\"hardware\":%u,\"fsd\":%u,\"activation\":%u,\"gear\":%u,"
        "\"turn\":%u,\"lighting\":%u,\"architecture\":%u},"
        "\"resolved\":{"
        "\"hardware\":{\"value\":%u,\"conflict\":false,\"source\":\"%s\"},"
        "\"fsd\":{\"value\":%u,\"conflict\":false,\"source\":\"%s\"},"
        "\"activation\":{\"value\":%u,\"conflict\":false,\"source\":\"%s\"},"
        "\"gear\":{\"value\":%u,\"conflict\":false,\"source\":\"%s\"},"
        "\"turn\":{\"value\":%u,\"conflict\":false,\"source\":\"%s\"},"
        "\"lighting\":{\"value\":%u,\"conflict\":false,\"source\":\"%s\"},"
        "\"architecture\":{\"value\":%u,\"conflict\":false,\"source\":\"%s\"}}}",
        (int32_t)proto_cfg.revision, au ? "true" : "false",
        (unsigned)proto_cfg.hardware, (unsigned)proto_cfg.fsd,
        (unsigned)proto_cfg.activation, (unsigned)proto_cfg.gear,
        (unsigned)proto_cfg.turn, (unsigned)proto_cfg.lighting,
        (unsigned)proto_cfg.activation_count, arch,
        (unsigned)proto_cfg.activation_count, (unsigned)proto_cfg.activation_count,
        arch,
        (unsigned)proto_cfg.hardware, (unsigned)proto_cfg.fsd,
        (unsigned)proto_cfg.activation, (unsigned)proto_cfg.gear,
        (unsigned)proto_cfg.turn, (unsigned)proto_cfg.lighting, arch,
        (unsigned)proto_cfg.hardware, source_for(proto_cfg.hardware, au),
        (unsigned)proto_cfg.fsd, source_for(proto_cfg.fsd, au),
        (unsigned)proto_cfg.activation, source_for(proto_cfg.activation, au),
        (unsigned)proto_cfg.gear, source_for(proto_cfg.gear, au),
        (unsigned)proto_cfg.turn, source_for(proto_cfg.turn, au),
        (unsigned)proto_cfg.lighting, source_for(proto_cfg.lighting, au),
        arch, source_for((uint8_t)arch, au));
    if (len < 0 || len >= 1280) {
        free(resp);
        return send_json(request, "500 Internal Server Error", "{\"ok\":false,\"error\":\"format_overflow\"}");
    }
    esp_err_t ret = send_json(request, "200 OK", resp);
    free(resp);
    return ret;
}
