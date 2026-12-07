#include "management_auth.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "management_network.h"
#include "nvs.h"

#define TAG "mgmt_auth"
#define AUTH_NVS_NS "p4_mgmt"
#define AUTH_NVS_KEY "auth_password"
#define AUTH_MAX_FAILURES 5
#define AUTH_LOCK_DURATION_US (60LL * 1000000LL)

static portMUX_TYPE auth_lock = portMUX_INITIALIZER_UNLOCKED;
static char configured_password[65];
static bool password_configured = false;
static char session_token[33];
static bool session_active = false;
static uint8_t failed_attempts = 0;
static int64_t locked_until_us = 0;

static bool ota_auth_ready = false;
static uint32_t ota_auth_size = 0;
static char ota_auth_sha256[65];
static char ota_auth_token[33];

static esp_err_t send_json(httpd_req_t *request, const char *status, const char *body)
{
    httpd_resp_set_status(request, status);
    httpd_resp_set_type(request, "application/json");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    return httpd_resp_sendstr(request, body);
}

static esp_err_t send_redirect(httpd_req_t *request, const char *location, const char *set_cookie)
{
    httpd_resp_set_status(request, "303 See Other");
    httpd_resp_set_type(request, "text/plain");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    httpd_resp_set_hdr(request, "Location", location);
    if (set_cookie != NULL && set_cookie[0] != '\0') {
        httpd_resp_set_hdr(request, "Set-Cookie", set_cookie);
    }
    return httpd_resp_sendstr(request, "");
}

static void generate_hex_token(char out[33])
{
    uint8_t raw[16];
    esp_fill_random(raw, sizeof(raw));
    for (size_t i = 0; i < sizeof(raw); ++i) {
        snprintf(out + i * 2, 3, "%02x", (unsigned)raw[i]);
    }
    out[32] = '\0';
}

static bool ct_equal(const char *a, const char *b)
{
    size_t la = strlen(a);
    size_t lb = strlen(b);
    uint8_t diff = (uint8_t)(la != lb);
    size_t n = la < lb ? la : lb;
    for (size_t i = 0; i < n; ++i) {
        diff |= (uint8_t)(a[i] ^ b[i]);
    }
    return diff == 0;
}

static void url_decode_inplace(char *s)
{
    char *dst = s;
    for (char *src = s; *src != '\0'; ++src) {
        if (*src == '+') {
            *dst++ = ' ';
        } else if (src[0] == '%' && isxdigit((unsigned char)src[1]) && isxdigit((unsigned char)src[2])) {
            char hex[3] = {src[1], src[2], '\0'};
            *dst++ = (char)strtoul(hex, NULL, 16);
            src += 2;
        } else {
            *dst++ = *src;
        }
    }
    *dst = '\0';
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

void management_auth_init(void)
{
    nvs_handle_t h;
    if (nvs_open(AUTH_NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        size_t len = sizeof(configured_password);
        if (nvs_get_str(h, AUTH_NVS_KEY, configured_password, &len) == ESP_OK &&
            configured_password[0] != '\0') {
            password_configured = true;
        } else {
            configured_password[0] = '\0';
            password_configured = false;
        }
        nvs_close(h);
    }
    ESP_LOGI(TAG, "Auth initialized (passwordConfigured=%s)", password_configured ? "true" : "false");
}

bool management_auth_is_authenticated(httpd_req_t *request)
{
    taskENTER_CRITICAL(&auth_lock);
    bool req_pw = password_configured;
    bool has_sess = session_active;
    char tok[33];
    memcpy(tok, session_token, sizeof(tok));
    taskEXIT_CRITICAL(&auth_lock);

    if (!req_pw) return true;
    if (!has_sess || request == NULL) return false;

    char cookie_hdr[256];
    if (httpd_req_get_hdr_value_str(request, "Cookie", cookie_hdr, sizeof(cookie_hdr)) != ESP_OK) {
        return false;
    }
    const char *p = strstr(cookie_hdr, "P4SID=");
    if (p == NULL) return false;
    p += 6;
    char client_tok[33];
    size_t i = 0;
    while (i < 32 && p[i] != '\0' && p[i] != ';' && !isspace((unsigned char)p[i])) {
        client_tok[i] = p[i];
        ++i;
    }
    client_tok[i] = '\0';
    return i == 32 && ct_equal(client_tok, tok);
}

esp_err_t management_auth_login_handler(httpd_req_t *request)
{
    if (!management_request_is_local(request)) {
        return send_json(request, "403 Forbidden", "{\"ok\":false,\"error\":\"unexpected_origin\"}");
    }
    char params[256], pw[65] = {0}, rem[16] = {0};
    if (!read_params(request, params, sizeof(params))) {
        return send_redirect(request, "/?error=wrong", NULL);
    }
    if (httpd_query_key_value(params, "password", pw, sizeof(pw)) == ESP_OK) {
        url_decode_inplace(pw);
    }
    httpd_query_key_value(params, "remember", rem, sizeof(rem));
    bool remember = (strcmp(rem, "1") == 0 || strcmp(rem, "true") == 0);

    int64_t now_us = esp_timer_get_time();
    taskENTER_CRITICAL(&auth_lock);
    if (locked_until_us > now_us) {
        taskEXIT_CRITICAL(&auth_lock);
        return send_redirect(request, "/?error=locked", NULL);
    }
    bool ok = !password_configured || ct_equal(pw, configured_password);
    if (!ok) {
        failed_attempts++;
        if (failed_attempts >= AUTH_MAX_FAILURES) {
            locked_until_us = now_us + AUTH_LOCK_DURATION_US;
            failed_attempts = 0;
            taskEXIT_CRITICAL(&auth_lock);
            return send_redirect(request, "/?error=locked", NULL);
        }
        taskEXIT_CRITICAL(&auth_lock);
        return send_redirect(request, "/?error=wrong", NULL);
    }

    failed_attempts = 0;
    locked_until_us = 0;
    generate_hex_token(session_token);
    session_active = true;
    char tok[33];
    memcpy(tok, session_token, sizeof(tok));
    taskEXIT_CRITICAL(&auth_lock);

    char cookie[128];
    snprintf(cookie, sizeof(cookie),
             "P4SID=%s; Path=/; HttpOnly; SameSite=Strict%s",
             tok, remember ? "; Max-Age=2592000" : "");
    return send_redirect(request, "/", cookie);
}

esp_err_t management_auth_status_handler(httpd_req_t *request)
{
    bool authed = management_auth_is_authenticated(request);
    taskENTER_CRITICAL(&auth_lock);
    bool pw_cfg = password_configured;
    taskEXIT_CRITICAL(&auth_lock);

    char body[128];
    snprintf(body, sizeof(body),
             "{\"ok\":%s,\"authenticated\":%s,\"passwordConfigured\":%s}",
             authed ? "true" : "false",
             authed ? "true" : "false",
             pw_cfg ? "true" : "false");
    return send_json(request, authed ? "200 OK" : "401 Unauthorized", body);
}

esp_err_t management_auth_settings_handler(httpd_req_t *request)
{
    if (request->method == HTTP_POST) {
        if (!management_request_is_local(request)) {
            return send_json(request, "403 Forbidden", "{\"ok\":false,\"error\":\"unexpected_origin\"}");
        }
        if (!management_auth_is_authenticated(request)) {
            return send_json(request, "401 Unauthorized", "{\"ok\":false,\"error\":\"auth_required\"}");
        }
        char params[256], pw[65] = {0};
        if (!read_params(request, params, sizeof(params))) {
            return send_json(request, "400 Bad Request", "{\"ok\":false,\"error\":\"invalid_request\"}");
        }
        if (httpd_query_key_value(params, "password", pw, sizeof(pw)) == ESP_OK) {
            url_decode_inplace(pw);
        }
        size_t len = strlen(pw);
        if (len != 0 && (len < 8 || len > 63)) {
            return send_json(request, "400 Bad Request", "{\"ok\":false,\"error\":\"invalid_password\"}");
        }
        nvs_handle_t h;
        esp_err_t err = nvs_open(AUTH_NVS_NS, NVS_READWRITE, &h);
        if (err != ESP_OK) {
            return send_json(request, "500 Internal Server Error", "{\"ok\":false,\"error\":\"storage_unavailable\"}");
        }
        if (len == 0) {
            nvs_erase_key(h, AUTH_NVS_KEY);
        } else {
            err = nvs_set_str(h, AUTH_NVS_KEY, pw);
        }
        if (err == ESP_OK || len == 0) {
            err = nvs_commit(h);
        }
        nvs_close(h);
        if (err != ESP_OK) {
            return send_json(request, "500 Internal Server Error", "{\"ok\":false,\"error\":\"commit_failed\"}");
        }
        taskENTER_CRITICAL(&auth_lock);
        if (len == 0) {
            configured_password[0] = '\0';
            password_configured = false;
            session_active = false;
        } else {
            memcpy(configured_password, pw, len + 1);
            password_configured = true;
        }
        taskEXIT_CRITICAL(&auth_lock);
    }

    taskENTER_CRITICAL(&auth_lock);
    bool pw_cfg = password_configured;
    taskEXIT_CRITICAL(&auth_lock);

    char body[96];
    snprintf(body, sizeof(body), "{\"ok\":true,\"passwordConfigured\":%s}", pw_cfg ? "true" : "false");
    return send_json(request, "200 OK", body);
}

esp_err_t management_ota_authorize_handler(httpd_req_t *request)
{
    if (!management_request_is_local(request)) {
        return send_json(request, "403 Forbidden", "{\"ok\":false,\"error\":\"unexpected_origin\"}");
    }
    if (!management_auth_is_authenticated(request)) {
        return send_json(request, "401 Unauthorized", "{\"ok\":false,\"error\":\"auth_required\"}");
    }
    char params[256], action[16] = {0}, sha[65] = {0}, sz_str[24] = {0};
    if (!read_params(request, params, sizeof(params))) {
        return send_json(request, "400 Bad Request", "{\"ok\":false,\"error\":\"invalid_request\"}");
    }
    httpd_query_key_value(params, "action", action, sizeof(action));
    if (strcmp(action, "cancel") == 0) {
        taskENTER_CRITICAL(&auth_lock);
        ota_auth_ready = false;
        ota_auth_size = 0;
        ota_auth_sha256[0] = '\0';
        ota_auth_token[0] = '\0';
        taskEXIT_CRITICAL(&auth_lock);
        return management_ota_authorize_status_handler(request);
    }

    httpd_query_key_value(params, "sha256", sha, sizeof(sha));
    httpd_query_key_value(params, "size", sz_str, sizeof(sz_str));
    uint32_t sz = (uint32_t)strtoul(sz_str, NULL, 10);

    taskENTER_CRITICAL(&auth_lock);
    ota_auth_ready = true;
    ota_auth_size = sz;
    snprintf(ota_auth_sha256, sizeof(ota_auth_sha256), "%s", sha);
    generate_hex_token(ota_auth_token);
    taskEXIT_CRITICAL(&auth_lock);

    return management_ota_authorize_status_handler(request);
}

esp_err_t management_ota_authorize_status_handler(httpd_req_t *request)
{
    (void)request;
    taskENTER_CRITICAL(&auth_lock);
    bool ready = ota_auth_ready;
    uint32_t sz = ota_auth_size;
    char sha[65], tok[33];
    memcpy(sha, ota_auth_sha256, sizeof(sha));
    memcpy(tok, ota_auth_token, sizeof(tok));
    taskEXIT_CRITICAL(&auth_lock);

    char body[256];
    snprintf(body, sizeof(body),
             "{\"ok\":true,\"ready\":%s,\"state\":\"%s\",\"size\":%lu,\"sha256\":\"%s\",\"token\":\"%s\"}",
             ready ? "true" : "false", ready ? "ready" : "idle",
             (unsigned long)sz, sha, tok);
    return send_json(request, "200 OK", body);
}

esp_err_t management_auth_logout_handler(httpd_req_t *request)
{
    taskENTER_CRITICAL(&auth_lock);
    session_active = false;
    session_token[0] = '\0';
    taskEXIT_CRITICAL(&auth_lock);

    httpd_resp_set_status(request, "303 See Other");
    httpd_resp_set_type(request, "text/plain");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    httpd_resp_set_hdr(request, "Set-Cookie", "P4SID=; Max-Age=0; Path=/; HttpOnly; SameSite=Strict");
    httpd_resp_set_hdr(request, "Location", "/");
    return httpd_resp_send(request, "", 0);
}

esp_err_t device_identity_handler(httpd_req_t *request)
{
    if (!management_request_is_local(request)) {
        return send_json(request, "403 Forbidden", "{\"ok\":false,\"error\":\"local_only\"}");
    }
    uint8_t mac[8] = {0};
    if (esp_efuse_mac_get_default(mac) != ESP_OK) {
        return send_json(request, "503 Service Unavailable", "{\"ok\":false,\"error\":\"device_identity_unavailable\"}");
    }
    char body[96];
    snprintf(body, sizeof(body),
             "{\"ok\":true,\"deviceId\":\"%02x%02x%02x%02x%02x%02x%02x%02x\"}",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5], mac[6], mac[7]);
    return send_json(request, "200 OK", body);
}
