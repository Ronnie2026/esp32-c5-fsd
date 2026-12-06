#include "firmware_upload.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "management_network.h"
#include "nvs.h"
#include "psa/crypto.h"

static struct {
    const esp_partition_t *target;
    size_t size;
    uint8_t sha256[32];
    int64_t expires_us;
    char token[33];
    const char *state;
} upload;

static bool uploads_enabled(void)
{
    nvs_handle_t settings;
    if (nvs_open("p4_mgmt", NVS_READONLY, &settings) != ESP_OK) {
        return false;
    }
    uint8_t enabled = 0;
    esp_err_t error = nvs_get_u8(settings, "ota_enabled", &enabled);
    nvs_close(settings);
    return error == ESP_OK && enabled == 1;
}

static void rotate_token(void)
{
    uint8_t random[16];
    esp_fill_random(random, sizeof(random));
    for (size_t i = 0; i < sizeof(random); i++) {
        snprintf(upload.token + i * 2, 3, "%02x", (unsigned)random[i]);
    }
}

static void finish_upload(const char *state)
{
    upload.target = NULL;
    upload.size = 0;
    upload.expires_us = 0;
    upload.state = state;
    rotate_token();
}

static void expire_upload(void)
{
    if (upload.target != NULL && esp_timer_get_time() >= upload.expires_us) {
        finish_upload("idle");
    }
}

const char *firmware_upload_token(void)
{
    expire_upload();
    if (!uploads_enabled()) {
        return "";
    }
    if (upload.token[0] == '\0') {
        rotate_token();
    }
    return upload.token;
}

const char *firmware_upload_state(void)
{
    expire_upload();
    return upload.state == NULL ? "idle" : upload.state;
}

bool firmware_upload_busy(void)
{
    expire_upload();
    return upload.target != NULL ||
        (upload.state != NULL && strcmp(upload.state, "rebooting") == 0);
}

void firmware_upload_mark_rebooting(void)
{
    finish_upload("rebooting");
}

bool firmware_upload_authorized(httpd_req_t *request)
{
    expire_upload();
    char token[33] = {0};
    if (!management_request_is_local(request) || !uploads_enabled() ||
        upload.token[0] == '\0' ||
        httpd_req_get_hdr_value_len(request, "X-T2CAN-OTA-Token") != 32 ||
        httpd_req_get_hdr_value_str(request, "X-T2CAN-OTA-Token", token, sizeof(token)) != ESP_OK) {
        return false;
    }
    unsigned different = 0;
    for (size_t i = 0; i < 32; i++) {
        different |= (unsigned char)token[i] ^ (unsigned char)upload.token[i];
    }
    return different == 0;
}

static int hex_digit(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool read_upload_spec(httpd_req_t *request, size_t limit, size_t *size, uint8_t hash[32])
{
    char size_text[12];
    char hash_text[65];
    if (httpd_req_get_hdr_value_str(request, "X-P4-OTA-Size", size_text, sizeof(size_text)) != ESP_OK ||
        httpd_req_get_hdr_value_len(request, "X-P4-OTA-SHA256") != 64 ||
        httpd_req_get_hdr_value_str(request, "X-P4-OTA-SHA256", hash_text, sizeof(hash_text)) != ESP_OK) {
        return false;
    }
    size_t bytes = 0;
    for (const char *digit = size_text; *digit != '\0'; digit++) {
        if (*digit < '0' || *digit > '9' || bytes > limit / 10) return false;
        bytes = bytes * 10 + (size_t)(*digit - '0');
    }
    if (bytes == 0 || bytes > limit) return false;
    for (size_t i = 0; i < 32; i++) {
        int high = hex_digit(hash_text[i * 2]);
        int low = hex_digit(hash_text[i * 2 + 1]);
        if (high < 0 || low < 0) return false;
        hash[i] = (uint8_t)((high << 4) | low);
    }
    *size = bytes;
    return true;
}

esp_err_t firmware_upload_start(httpd_req_t *request)
{
    expire_upload();
    if (!firmware_upload_authorized(request)) {
        return httpd_resp_send_err(request, HTTPD_403_FORBIDDEN, "OTA authorization required");
    }
    const esp_partition_t *running = esp_ota_get_running_partition();
    const esp_partition_t *boot = esp_ota_get_boot_partition();
    const esp_partition_t *target = running != NULL ? esp_ota_get_next_update_partition(running) : NULL;
    if (firmware_upload_busy() || target == NULL || target->address == running->address ||
        boot == NULL || boot->address != running->address) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "No inactive OTA slot is writable");
    }
    if (request->content_len != 0 || !read_upload_spec(request, target->size, &upload.size, upload.sha256)) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Invalid OTA size or hash");
    }
    upload.target = target;
    upload.expires_us = esp_timer_get_time() + 60LL * 1000000;
    upload.state = "ready";
    rotate_token();
    char body[64];
    snprintf(body, sizeof(body), "{\"token\":\"%s\"}", upload.token);
    esp_err_t error = httpd_resp_set_type(request, "application/json");
    return error == ESP_OK ? httpd_resp_sendstr(request, body) : error;
}

esp_err_t firmware_upload_receive(httpd_req_t *request)
{
    expire_upload();
    if (!firmware_upload_authorized(request)) {
        return httpd_resp_send_err(request, HTTPD_403_FORBIDDEN, "OTA authorization required");
    }
    char mime[32];
    if (upload.target == NULL || request->content_len != upload.size ||
        httpd_req_get_hdr_value_str(request, "Content-Type", mime, sizeof(mime)) != ESP_OK ||
        strcmp(mime, "application/octet-stream") != 0) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Unexpected OTA payload");
    }
    const esp_partition_t *target = upload.target;
    psa_hash_operation_t hash = PSA_HASH_OPERATION_INIT;
    if (psa_crypto_init() != PSA_SUCCESS || psa_hash_setup(&hash, PSA_ALG_SHA_256) != PSA_SUCCESS) {
        psa_hash_abort(&hash);
        finish_upload("failed");
        return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "Unable to initialize SHA-256");
    }
    esp_ota_handle_t handle;
    esp_err_t error = esp_ota_begin(target, upload.size, &handle);
    if (error != ESP_OK) {
        psa_hash_abort(&hash);
        finish_upload("failed");
        return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "Unable to start OTA write");
    }
    uint8_t buffer[1536];
    size_t received = 0;
    int64_t deadline = esp_timer_get_time() + 180LL * 1000000;
    while (received < upload.size && error == ESP_OK) {
        if (esp_timer_get_time() >= deadline) {
            error = ESP_ERR_TIMEOUT;
            break;
        }
        size_t capacity = upload.size - received;
        if (capacity > sizeof(buffer)) capacity = sizeof(buffer);
        int count = httpd_req_recv(request, (char *)buffer, capacity);
        if (count <= 0 || psa_hash_update(&hash, buffer, (size_t)count) != PSA_SUCCESS) {
            error = ESP_FAIL;
            break;
        }
        error = esp_ota_write(handle, buffer, (size_t)count);
        received += (size_t)count;
    }
    uint8_t digest[32];
    size_t digest_size;
    if (error == ESP_OK &&
        (psa_hash_finish(&hash, digest, sizeof(digest), &digest_size) != PSA_SUCCESS ||
         digest_size != sizeof(digest) || memcmp(digest, upload.sha256, sizeof(digest)) != 0)) {
        error = ESP_ERR_INVALID_CRC;
    }
    psa_hash_abort(&hash);
    if (error == ESP_OK) {
        error = esp_ota_end(handle);
    } else {
        esp_ota_abort(handle);
    }
    if (error != ESP_OK) {
        if (esp_partition_erase_range(target, 0, target->erase_size) != ESP_OK) {
            ESP_LOGE("firmware_upload", "Could not invalidate an incomplete OTA image");
        }
        finish_upload("failed");
        httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "OTA transfer or verification failed");
        return ESP_FAIL;
    }
    finish_upload("staged");
    char body[80];
    snprintf(body, sizeof(body), "{\"ok\":true,\"bytes\":%zu,\"staged\":true}", received);
    error = httpd_resp_set_type(request, "application/json");
    return error == ESP_OK ? httpd_resp_sendstr(request, body) : error;
}

esp_err_t firmware_upload_cancel(httpd_req_t *request)
{
    expire_upload();
    if (!firmware_upload_authorized(request)) {
        return httpd_resp_send_err(request, HTTPD_403_FORBIDDEN, "OTA authorization required");
    }
    if (request->content_len != 0) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Expected an empty request");
    }
    if (upload.target != NULL) {
        finish_upload("idle");
    }
    esp_err_t error = httpd_resp_set_type(request, "application/json");
    return error == ESP_OK ? httpd_resp_sendstr(request, "{\"ok\":true}") : error;
}
