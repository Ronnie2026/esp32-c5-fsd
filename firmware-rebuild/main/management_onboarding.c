#include "management_onboarding.h"

#include <stdio.h>
#include <string.h>
#include "management_network.h"
#include "nvs.h"
#include "station_uplink.h"

enum { CHOICE_NONE, CHOICE_LATER, CHOICE_NEW, CHOICE_RESTORED };

static const char *choice_text(uint8_t choice)
{
    if (choice == CHOICE_LATER) return "later";
    if (choice == CHOICE_NEW) return "new";
    return "none";
}

static esp_err_t read_choice(uint8_t *choice)
{
    nvs_handle_t settings;
    *choice = CHOICE_NONE;
    esp_err_t error = nvs_open("p4_onboard", NVS_READONLY, &settings);
    if (error == ESP_OK) {
        error = nvs_get_u8(settings, "choice", choice);
        nvs_close(settings);
    }
    if (error == ESP_ERR_NVS_NOT_FOUND) return ESP_OK;
    if (error == ESP_OK && *choice != CHOICE_LATER && *choice != CHOICE_NEW) {
        return ESP_ERR_INVALID_STATE;
    }
    return error;
}

esp_err_t management_onboarding_clear(void)
{
    nvs_handle_t settings;
    esp_err_t error = nvs_open("p4_onboard", NVS_READWRITE, &settings);
    if (error != ESP_OK) return error;
    error = nvs_erase_key(settings, "choice");
    if (error == ESP_ERR_NVS_NOT_FOUND) error = ESP_OK;
    if (error == ESP_OK) error = nvs_commit(settings);
    nvs_close(settings);
    return error;
}

static esp_err_t send_json(httpd_req_t *request, const char *status, const char *body)
{
    esp_err_t error = httpd_resp_set_status(request, status);
    if (error == ESP_OK) error = httpd_resp_set_type(request, "application/json");
    if (error == ESP_OK) error = httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    return error == ESP_OK ? httpd_resp_sendstr(request, body) : error;
}

esp_err_t management_onboarding_status(httpd_req_t *request)
{
    uint8_t choice;
    if (read_choice(&choice) != ESP_OK) {
        return send_json(request, "500 Internal Server Error", "{\"ok\":false,\"error\":\"storage_unavailable\"}");
    }
    station_uplink_status_t sta = station_uplink_status();
    char body[116];
    snprintf(body, sizeof(body), "{\"ok\":true,\"completed\":%s,\"choice\":\"%s\",\"wifi_connected\":%s}",
             choice != CHOICE_NONE ? "true" : "false", choice_text(choice),
             sta.associated && sta.ip.addr ? "true" : "false");
    return send_json(request, "200 OK", body);
}

static uint8_t read_request_choice(httpd_req_t *request)
{
    char type[76];
    static const char form[] = "application/x-www-form-urlencoded";
    const size_t type_length = sizeof(form) - 1;
    if (httpd_req_get_hdr_value_str(request, "Content-Type", type, sizeof(type)) != ESP_OK ||
        strncmp(type, form, type_length) != 0 || (type[type_length] != '\0' && type[type_length] != ';')) {
        return CHOICE_NONE;
    }
    char body[sizeof("choice=restored")];
    if (request->content_len == 0 || request->content_len >= sizeof(body)) return CHOICE_NONE;
    size_t received = 0;
    while (received < request->content_len) {
        int bytes = httpd_req_recv(request, body + received, request->content_len - received);
        if (bytes <= 0) return CHOICE_NONE;
        received += bytes;
    }
    if (memchr(body, '\0', received) != NULL) return CHOICE_NONE;
    body[received] = '\0';
    if (strcmp(body, "choice=later") == 0) return CHOICE_LATER;
    if (strcmp(body, "choice=new") == 0) return CHOICE_NEW;
    if (strcmp(body, "choice=restored") == 0) return CHOICE_RESTORED;
    return CHOICE_NONE;
}

esp_err_t management_onboarding_complete(httpd_req_t *request)
{
    if (!management_request_is_local(request)) {
        return send_json(request, "403 Forbidden", "{\"ok\":false,\"error\":\"unexpected_origin\"}");
    }
    uint8_t choice = read_request_choice(request);
    if (choice == CHOICE_NONE) {
        return send_json(request, "400 Bad Request", "{\"ok\":false,\"error\":\"invalid_choice\"}");
    }
    uint8_t stored;
    if (read_choice(&stored) != ESP_OK) {
        return send_json(request, "500 Internal Server Error", "{\"ok\":false,\"error\":\"storage_unavailable\"}");
    }
    if (stored != CHOICE_NONE && stored != choice) {
        return send_json(request, "409 Conflict", "{\"ok\":false,\"error\":\"choice_already_stored\"}");
    }
    if (choice == CHOICE_RESTORED) {
        return send_json(request, "409 Conflict", "{\"ok\":false,\"error\":\"restore_not_complete\"}");
    }
    if (stored == CHOICE_NONE) {
        nvs_handle_t settings;
        esp_err_t error = nvs_open("p4_onboard", NVS_READWRITE, &settings);
        if (error == ESP_OK) {
            error = nvs_set_u8(settings, "choice", choice);
            if (error == ESP_OK) error = nvs_commit(settings);
            nvs_close(settings);
        }
        if (error != ESP_OK) {
            return send_json(request, "500 Internal Server Error", "{\"ok\":false,\"error\":\"persistence_failed\"}");
        }
    }
    char body[110];
    snprintf(body, sizeof(body), "{\"ok\":true,\"completed\":true,\"choice\":\"%s\",\"persistence\":\"stored\"}",
             choice_text(choice));
    return send_json(request, "200 OK", body);
}
