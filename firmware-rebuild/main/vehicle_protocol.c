#include "vehicle_protocol.h"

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
    .revision = 14,
    .automatic = true,
    .hardware = 0,
    .fsd = 0,
    .activation = 0,
    .gear = 0,
    .turn = 0,
    .lighting = 0,
    .activation_count = 0,
    .architecture = 0,
};
static bool proto_ready = false;

void vehicle_protocol_init(void)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(PROTO_NVS_NS, NVS_READONLY, &h);
    if (err == ESP_OK) {
        size_t len = sizeof(proto_cfg);
        nvs_get_blob(h, "config_v1", &proto_cfg, &len);
        nvs_close(h);
    }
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
        char body[256] = {0};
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
            next.revision = (int32_t)strtol(val, NULL, 10);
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

    char resp[384];
    snprintf(resp, sizeof(resp),
        "{\"ok\":true,\"revision\":%ld,\"automatic\":%s,\"hardware\":%u,\"fsd\":%u,"
        "\"activation\":%u,\"gear\":%u,\"turn\":%u,\"lighting\":%u,"
        "\"activationCount\":%u,\"architecture\":%u}",
        (long)proto_cfg.revision, proto_cfg.automatic ? "true" : "false",
        (unsigned)proto_cfg.hardware, (unsigned)proto_cfg.fsd,
        (unsigned)proto_cfg.activation, (unsigned)proto_cfg.gear,
        (unsigned)proto_cfg.turn, (unsigned)proto_cfg.lighting,
        (unsigned)proto_cfg.activation_count, (unsigned)proto_cfg.architecture);
    return send_json(request, "200 OK", resp);
}
