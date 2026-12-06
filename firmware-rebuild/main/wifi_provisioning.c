#include "wifi_provisioning.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "nvs.h"
#include "nvs_flash.h"
#include "station_uplink.h"
#include "management_network.h"
#include "sdkconfig.h"

enum { STA_ENABLED, STA_DISABLED, STA_FORGOTTEN };

typedef struct {
    wifi_credentials_t credentials;
    uint8_t mode;
} station_record_t;

static bool password_valid(const char *password)
{
    size_t length = strnlen(password, 64);
    if (length < 8 || length > 63) {
        return false;
    }
    for (size_t i = 0; i < length; i++) {
        unsigned char c = password[i];
        if (c < 32 || c > 126) {
            return false;
        }
    }
    return true;
}

static bool credentials_valid(const wifi_credentials_t *credentials)
{
    size_t ssid_length = strnlen(credentials->ssid, sizeof(credentials->ssid));
    return ssid_length > 0 && ssid_length < sizeof(credentials->ssid) &&
        password_valid(credentials->password);
}

bool wifi_provisioning_has_default_ap_password(void)
{
    return password_valid(CONFIG_P4_MANAGEMENT_AP_PASSWORD);
}

esp_err_t wifi_credentials_load(wifi_credentials_t *credentials, bool *enabled)
{
    *credentials = (wifi_credentials_t){0};
    *enabled = false;
    esp_err_t error = nvs_flash_init();
    nvs_handle_t settings;
    if (error == ESP_OK) {
        error = nvs_open("p4_mgmt", NVS_READONLY, &settings);
    }
    if (error != ESP_OK) {
        return error;
    }
    station_record_t record = {0};
    size_t size = sizeof(record);
    error = nvs_get_blob(settings, "sta_credentials", &record, &size);
    if (error == ESP_ERR_NVS_NOT_FOUND) {
        size_t ssid_size = sizeof(credentials->ssid);
        size_t password_size = sizeof(credentials->password);
        error = nvs_get_str(settings, "sta_ssid", credentials->ssid, &ssid_size);
        if (error == ESP_OK) {
            error = nvs_get_str(settings, "sta_password", credentials->password, &password_size);
        }
    } else if (error == ESP_OK) {
        if (size != sizeof(*credentials) && size != sizeof(record)) {
            error = ESP_ERR_INVALID_SIZE;
        } else if (record.mode == STA_FORGOTTEN) {
            error = ESP_ERR_NVS_NOT_FOUND;
        } else if (record.mode > STA_DISABLED) {
            error = ESP_ERR_INVALID_ARG;
        } else {
            *credentials = record.credentials;
        }
    }
    nvs_close(settings);
    if (error == ESP_OK && !credentials_valid(credentials)) {
        return ESP_ERR_INVALID_ARG;
    }
    *enabled = error == ESP_OK && record.mode == STA_ENABLED;
    return error;
}

static esp_err_t save_record(const station_record_t *record)
{
    nvs_handle_t settings;
    esp_err_t error = nvs_open("p4_mgmt", NVS_READWRITE, &settings);
    if (error != ESP_OK) return error;
    error = nvs_set_blob(settings, "sta_credentials", record, sizeof(*record));
    if (error == ESP_OK) error = nvs_commit(settings);
    if (error == ESP_OK && record->mode == STA_FORGOTTEN) {
        error = nvs_erase_key(settings, "sta_ssid");
        if (error == ESP_OK || error == ESP_ERR_NVS_NOT_FOUND) {
            error = nvs_erase_key(settings, "sta_password");
        }
        if (error == ESP_OK || error == ESP_ERR_NVS_NOT_FOUND) {
            error = nvs_commit(settings);
        }
    }
    nvs_close(settings);
    return error;
}

static esp_err_t saved_response(httpd_req_t *request)
{
    bool queued = station_uplink_request_apply();
    esp_err_t error = httpd_resp_set_type(request, "application/json");
    return error == ESP_OK ? httpd_resp_sendstr(request, queued ?
        "{\"ok\":true,\"restartRequired\":false}" :
        "{\"ok\":true,\"restartRequired\":true}") : error;
}

static int hex_digit(unsigned char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool decode_field(const char *input, size_t size, char *output, size_t capacity)
{
    size_t written = 0;
    for (size_t i = 0; i < size; i++) {
        unsigned char c = input[i];
        if (c == '+') {
            c = ' ';
        } else if (c == '%') {
            if (size - i < 3) return false;
            int high = hex_digit(input[i + 1]);
            int low = hex_digit(input[i + 2]);
            if (high < 0 || low < 0) return false;
            c = (unsigned char)((high << 4) | low);
            i += 2;
        }
        if (c == 0 || written >= capacity - 1) return false;
        output[written++] = c;
    }
    output[written] = '\0';
    return true;
}

static bool parse_credentials(const char *body, size_t size, wifi_credentials_t *credentials)
{
    bool got_ssid = false;
    bool got_password = false;
    const char *end = body + size;
    while (body < end) {
        const char *next = memchr(body, '&', end - body);
        if (next == NULL) next = end;
        const char *equals = memchr(body, '=', next - body);
        if (equals == NULL) return false;
        size_t key_length = equals - body;
        size_t value_length = next - equals - 1;
        if (!got_ssid && key_length == 4 && memcmp(body, "ssid", 4) == 0) {
            got_ssid = decode_field(equals + 1, value_length, credentials->ssid,
                                    sizeof(credentials->ssid));
            if (!got_ssid) return false;
        } else if (!got_password && key_length == 8 && memcmp(body, "password", 8) == 0) {
            got_password = decode_field(equals + 1, value_length, credentials->password,
                                        sizeof(credentials->password));
            if (!got_password) return false;
        } else {
            return false;
        }
        body = next == end ? end : next + 1;
    }
    return got_ssid && got_password && credentials_valid(credentials);
}

bool management_request_is_local(httpd_req_t *request)
{
    char host[20];
    char origin[32];
    return httpd_req_get_hdr_value_str(request, "Host", host, sizeof(host)) == ESP_OK &&
        (strcmp(host, "100.100.1.1") == 0 || strcmp(host, "100.100.1.1:80") == 0) &&
        httpd_req_get_hdr_value_str(request, "Origin", origin, sizeof(origin)) == ESP_OK &&
        strcmp(origin, "http://100.100.1.1") == 0;
}

esp_err_t wifi_provisioning_save(httpd_req_t *request)
{
    if (!management_request_is_local(request)) {
        return httpd_resp_send_err(request, HTTPD_403_FORBIDDEN, "Unexpected origin");
    }
    char type[76];
    const char *form = "application/x-www-form-urlencoded";
    if (httpd_req_get_hdr_value_str(request, "Content-Type", type, sizeof(type)) != ESP_OK ||
        strncmp(type, form, strlen(form)) != 0 ||
        (type[strlen(form)] != '\0' && type[strlen(form)] != ';')) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Expected URL-encoded form");
    }
    char body[304];
    if (request->content_len == 0 || request->content_len > sizeof(body)) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Invalid form length");
    }
    size_t received = 0;
    while (received < request->content_len) {
        int size = httpd_req_recv(request, body + received, request->content_len - received);
        if (size <= 0) return ESP_FAIL;
        received += size;
    }
    wifi_credentials_t credentials = {0};
    if (!parse_credentials(body, received, &credentials)) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Invalid SSID or WPA2 password");
    }
    const station_record_t record = {.credentials = credentials, .mode = STA_ENABLED};
    if (save_record(&record) != ESP_OK) {
        return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "Unable to save settings");
    }
    return saved_response(request);
}

static esp_err_t disable_station(httpd_req_t *request, bool forget)
{
    if (!management_request_is_local(request)) {
        return httpd_resp_send_err(request, HTTPD_403_FORBIDDEN, "Unexpected origin");
    }
    if (request->content_len != 0) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Expected an empty request");
    }
    station_record_t record = {.mode = STA_FORGOTTEN};
    if (!forget) {
        bool enabled;
        esp_err_t error = wifi_credentials_load(&record.credentials, &enabled);
        if (error == ESP_OK) {
            record.mode = STA_DISABLED;
        } else if (error != ESP_ERR_NVS_NOT_FOUND) {
            return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "Unable to read settings");
        }
    }
    if (save_record(&record) != ESP_OK) {
        return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "Unable to save settings");
    }
    return saved_response(request);
}

esp_err_t wifi_provisioning_disconnect(httpd_req_t *request)
{
    return disable_station(request, false);
}

esp_err_t wifi_provisioning_forget(httpd_req_t *request)
{
    return disable_station(request, true);
}

esp_err_t wifi_provisioning_ap_config(httpd_req_t *request)
{
    if (!management_request_is_local(request)) {
        return httpd_resp_send_err(request, HTTPD_403_FORBIDDEN, "Unexpected origin");
    }
    char type[76];
    const char *form = "application/x-www-form-urlencoded";
    size_t form_length = strlen(form);
    if (httpd_req_get_hdr_value_str(request, "Content-Type", type, sizeof(type)) != ESP_OK ||
        strncmp(type, form, form_length) != 0 ||
        (type[form_length] != '\0' && type[form_length] != ';')) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Expected URL-encoded form");
    }
    const char prefix[] = "password=";
    char body[sizeof(prefix) - 1 + 3 * 63];
    if (request->content_len < sizeof(prefix) - 1 || request->content_len > sizeof(body)) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Invalid form length");
    }
    size_t received = 0;
    while (received < request->content_len) {
        int count = httpd_req_recv(request, body + received, request->content_len - received);
        if (count <= 0) return ESP_FAIL;
        received += count;
    }
    char decoded[64];
    const size_t prefix_length = sizeof(prefix) - 1;
    if (memcmp(body, prefix, prefix_length) != 0 ||
        memchr(body + prefix_length, '&', received - prefix_length) != NULL ||
        !decode_field(body + prefix_length, received - prefix_length, decoded, sizeof(decoded))) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Invalid password form");
    }
    const char *password = decoded[0] == '\0' ? CONFIG_P4_MANAGEMENT_AP_PASSWORD : decoded;
    if (!password_valid(password)) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Invalid WPA2 password");
    }
    if (management_network_queue_ap_password(password) != ESP_OK) {
        return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "AP update unavailable");
    }
    esp_err_t error = httpd_resp_set_type(request, "application/json");
    return error == ESP_OK ? httpd_resp_sendstr(request, "{\"ok\":true,\"apRestartPending\":true}") : error;
}
