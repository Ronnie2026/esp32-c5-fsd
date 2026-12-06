#include "firmware_online_status.h"

#include <stdio.h>
#include <string.h>
#include "esp_app_desc.h"
#include "esp_ota_ops.h"
#include "firmware_upload.h"
#include "json_text.h"
#include "management_network.h"
#include "station_uplink.h"
#include "system_status.h"

static esp_err_t send_json(httpd_req_t *request, const char *status, const char *body)
{
    esp_err_t error = httpd_resp_set_status(request, status);
    if (error == ESP_OK) error = httpd_resp_set_type(request, "application/json");
    if (error == ESP_OK) error = httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    return error == ESP_OK ? httpd_resp_sendstr(request, body) : error;
}

static const char *read_family(httpd_req_t *request)
{
    size_t query_length = httpd_req_get_url_query_len(request);
    if (query_length == 0) return "p4";
    char query[96], family[12];
    if (query_length >= sizeof(query) ||
        httpd_req_get_url_query_str(request, query, sizeof(query)) != ESP_OK) return NULL;
    esp_err_t error = httpd_query_key_value(query, "family", family, sizeof(family));
    if (error == ESP_ERR_NOT_FOUND) return "p4";
    if (error != ESP_OK) return NULL;
    if (family[0] == '\0' || strcmp(family, "p4") == 0) return "p4";
    if (strcmp(family, "madrid") == 0) return "madrid";
    return NULL;
}

esp_err_t firmware_online_status_handler(httpd_req_t *request)
{
    const char *family = read_family(request);
    if (family == NULL) {
        return send_json(request, "400 Bad Request", "{\"ok\":false,\"error\":\"invalid_ota_family\"}");
    }
    bool madrid = strcmp(family, "madrid") == 0;
    station_uplink_status_t station = station_uplink_status();
    bool busy = firmware_upload_busy();
    const char *owner = !busy ? "" : strcmp(firmware_upload_state(), "rebooting") == 0 ? "reboot" : "local";
    char build_version[JSON_TEXT32_CAPACITY];
    char elf_sha256[65];
    json_escape_text32((const uint8_t *)esp_app_get_description()->version, build_version);
    esp_app_get_elf_sha256(elf_sha256, sizeof(elf_sha256));
    char body[768];
    int length = snprintf(body, sizeof(body),
        "{\"family\":\"%s\",\"online\":%s,\"supported\":false,\"madridSupported\":false,"
        "\"madridPreinstalled\":false,\"currentVersion\":\"%s\",\"currentSha\":\"unknown\","
        "\"buildVersion\":\"%s\",\"appElfSha256\":\"%s\",\"latestVersion\":\"\",\"latestSha\":\"\","
        "\"latestValid\":false,\"updateAvailable\":false,\"relation\":\"unknown\",\"state\":\"idle\","
        "\"busy\":false,\"installing\":false,\"flashBusy\":false,\"resourceBusy\":%s,"
        "\"resourceOwner\":\"%s\",\"error\":\"%s\",\"connection\":{\"checked\":false}}",
        family, station.associated && station.ip.addr ? "true" : "false",
        REBUILT_FIRMWARE_VERSION, build_version, elf_sha256,
        busy ? "true" : "false", owner, madrid ? "madrid_not_configured" : "p4_manifest_unavailable");
    if (length < 0 || (size_t)length >= sizeof(body)) {
        return send_json(request, "500 Internal Server Error", "{\"ok\":false,\"error\":\"response_unavailable\"}");
    }
    return send_json(request, "200 OK", body);
}

esp_err_t firmware_online_check_handler(httpd_req_t *request)
{
    if (!management_request_is_local(request)) {
        return send_json(request, "403 Forbidden", "{\"ok\":false,\"error\":\"unexpected_origin\"}");
    }
    if (request->content_len != 0) {
        return send_json(request, "400 Bad Request", "{\"ok\":false,\"error\":\"invalid_request\"}");
    }
    if (firmware_upload_busy()) {
        return send_json(request, "409 Conflict", "{\"ok\":false,\"error\":\"online_ota_busy\"}");
    }
    station_uplink_status_t station = station_uplink_status();
    if (!station.associated || !station.ip.addr) {
        return send_json(request, "503 Service Unavailable", "{\"ok\":false,\"error\":\"wifi_not_connected\"}");
    }
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t state;
    if (running != NULL && esp_ota_get_state_partition(running, &state) == ESP_OK &&
        state == ESP_OTA_IMG_PENDING_VERIFY) {
        return send_json(request, "409 Conflict", "{\"ok\":false,\"error\":\"pending_boot_verification\"}");
    }
    return send_json(request, "503 Service Unavailable", "{\"ok\":false,\"error\":\"p4_manifest_unavailable\"}");
}
