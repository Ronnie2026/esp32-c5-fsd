#include "firmware_slots.h"

#include <stdio.h>
#include <string.h>
#include "esp_timer.h"
#include "esp_system.h"
#include "esp_app_desc.h"
#include "esp_image_format.h"
#include "esp_ota_ops.h"
#include "firmware_release.h"
#include "firmware_upload.h"
#include "json_text.h"
#include "station_uplink.h"
#include "system_status.h"

esp_err_t firmware_ota_status_handler(httpd_req_t *request)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    const esp_partition_t *boot = esp_ota_get_boot_partition();
    const esp_partition_t *target = esp_ota_get_next_update_partition(NULL);
    esp_ota_img_states_t state;
    bool validation_known = running != NULL &&
        esp_ota_get_state_partition(running, &state) == ESP_OK;
    bool pending_verify = validation_known && state == ESP_OTA_IMG_PENDING_VERIFY;
    bool boot_matches_running = boot != NULL && running != NULL &&
        boot->address == running->address;
    char elf_sha256[65];
    esp_app_get_elf_sha256(elf_sha256, sizeof(elf_sha256));
    char body[480];
    int length = snprintf(body, sizeof(body),
        "{\"version\":\"" REBUILT_FIRMWARE_VERSION "\",\"buildVersion\":\"%s\","
        "\"appElfSha256\":\"%s\",\"bootValidationKnown\":%s,"
        "\"slot\":\"%s\",\"bootSlot\":\"%s\",\"targetSlot\":\"%s\",\"maxSize\":%lu,"
        "\"bootMatchesRunning\":%s,\"pendingVerify\":%s,\"state\":\"%s\",\"token\":\"%s\"}",
        esp_app_get_description()->version, elf_sha256, validation_known ? "true" : "false",
        running ? running->label : "", boot ? boot->label : "", target ? target->label : "",
        (unsigned long)(target ? target->size : 0),
        boot_matches_running ? "true" : "false", pending_verify ? "true" : "false",
        firmware_upload_state(), firmware_upload_token());
    if (length < 0 || (size_t)length >= sizeof(body)) {
        return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR,
                                   "OTA status unavailable");
    }
    esp_err_t error = httpd_resp_set_type(request, "application/json");
    if (error != ESP_OK) {
        return error;
    }
    return httpd_resp_send(request, body, length);
}

static esp_err_t inspect_slot(const esp_partition_t *partition, esp_app_desc_t *description,
                              uint8_t digest[32])
{
    uint8_t magic;
    esp_err_t error = esp_partition_read(partition, 0, &magic, sizeof(magic));
    if (error != ESP_OK) {
        return error;
    }
    if (magic == 0xff) {
        return ESP_ERR_NOT_FOUND;
    }
    if (magic != ESP_IMAGE_HEADER_MAGIC) {
        return ESP_ERR_IMAGE_INVALID;
    }
    const esp_partition_pos_t position = {.offset = partition->address, .size = partition->size};
    esp_image_metadata_t metadata;
    error = esp_image_verify(ESP_IMAGE_VERIFY_SILENT, &position, &metadata);
    if (error == ESP_OK) {
        error = esp_ota_get_partition_description(partition, description);
    }
    return error == ESP_OK ? esp_partition_get_sha256(partition, digest) : error;
}

static void format_digest(const uint8_t digest[32], char text[65])
{
    for (size_t i = 0; i < 32; i++) {
        snprintf(text + i * 2, 3, "%02x", (unsigned)digest[i]);
    }
}

esp_err_t firmware_ota_slot_handler(httpd_req_t *request)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    const esp_partition_t *target = running != NULL ? esp_ota_get_next_update_partition(running) : NULL;
    if (target != NULL && target->address == running->address) {
        target = NULL;
    }
    char version[JSON_TEXT32_CAPACITY] = {0};
    char image_sha256[65] = {0};
    const char *relation = "unknown";
    const char *status = "slot_unavailable";
    if (target != NULL) {
        esp_app_desc_t description;
        uint8_t digest[32];
        esp_err_t error = inspect_slot(target, &description, digest);
        if (error == ESP_OK) {
            json_escape_text32((const uint8_t *)description.version, version);
            format_digest(digest, image_sha256);
            const esp_app_desc_t *current = esp_app_get_description();
            // App description version can occupy all 32 bytes.
            char target_version[sizeof(description.version) + 1] = {0};
            char current_version[sizeof(current->version) + 1] = {0};
            memcpy(target_version, description.version, sizeof(description.version));
            memcpy(current_version, current->version, sizeof(current->version));
            bool same_elf = memcmp(description.app_elf_sha256, current->app_elf_sha256,
                                   sizeof(description.app_elf_sha256)) == 0;
            relation = firmware_release_relation(target_version, current_version,
                                                 same_elf ? "same" : "different_build");
            status = "";
        } else if (error == ESP_ERR_NOT_FOUND) {
            status = "slot_empty";
        } else if (error == ESP_ERR_IMAGE_INVALID) {
            status = "invalid_image";
        } else {
            status = "slot_read_failed";
        }
    }
    station_uplink_status_t sta = station_uplink_status();
    char body[560];
    int length = snprintf(body, sizeof(body),
        "{\"supported\":true,\"available\":%s,\"busy\":%s,\"online\":%s,"
        "\"version\":\"%s\",\"address\":%lu,\"image_sha256\":\"%s\",\"releaseRelation\":\"%s\","
        "\"madridPreinstalled\":false,\"madridState\":\"unavailable\",\"error\":\"%s\",\"token\":\"%s\"}",
        status[0] == '\0' ? "true" : "false",
        firmware_upload_busy() ? "true" : "false",
        sta.associated && sta.ip.addr != 0 ? "true" : "false", version,
        (unsigned long)(target != NULL ? target->address : 0), image_sha256, relation, status,
        firmware_upload_token());
    if (length < 0 || (size_t)length >= sizeof(body)) {
        return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR,
                                   "OTA slot status unavailable");
    }
    esp_err_t error = httpd_resp_set_type(request, "application/json");
    return error == ESP_OK ? httpd_resp_send(request, body, length) : error;
}

static bool parse_slot_confirmation(char *body, uint32_t *address, char digest[65])
{
    char *address_text = NULL;
    char *digest_text = NULL;
    for (char *field = body; field != NULL;) {
        char *next = strchr(field, '&');
        if (next != NULL) *next++ = '\0';
        if (address_text == NULL && strncmp(field, "address=", 8) == 0) {
            address_text = field + 8;
        } else if (digest_text == NULL && strncmp(field, "sha256=", 7) == 0) {
            digest_text = field + 7;
        } else {
            return false;
        }
        field = next;
    }
    if (address_text == NULL || *address_text == '\0' || digest_text == NULL ||
        strlen(digest_text) != 64) {
        return false;
    }
    uint32_t value = 0;
    for (const char *digit = address_text; *digit != '\0'; digit++) {
        if (*digit < '0' || *digit > '9') return false;
        uint32_t next = (uint32_t)(*digit - '0');
        if (value > (UINT32_MAX - next) / 10) return false;
        value = value * 10 + next;
    }
    for (size_t i = 0; i < 64; i++) {
        char c = digest_text[i];
        if (c >= 'A' && c <= 'F') c += 'a' - 'A';
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
        digest[i] = c;
    }
    digest[64] = '\0';
    *address = value;
    return true;
}

static void restart_for_ota(void *context)
{
    esp_restart();
}

esp_err_t firmware_ota_switch_handler(httpd_req_t *request)
{
    if (!firmware_upload_authorized(request)) {
        return httpd_resp_send_err(request, HTTPD_403_FORBIDDEN, "OTA authorization required");
    }
    char mime[76];
    static const char form[] = "application/x-www-form-urlencoded";
    if (httpd_req_get_hdr_value_str(request, "Content-Type", mime, sizeof(mime)) != ESP_OK ||
        strncmp(mime, form, sizeof(form) - 1) != 0 ||
        (mime[sizeof(form) - 1] != '\0' && mime[sizeof(form) - 1] != ';')) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Expected URL-encoded confirmation");
    }
    char body[96];
    if (firmware_upload_busy() || request->content_len == 0 || request->content_len >= sizeof(body)) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "OTA busy or invalid confirmation");
    }
    size_t received = 0;
    while (received < request->content_len) {
        int bytes = httpd_req_recv(request, body + received, request->content_len - received);
        if (bytes <= 0) return ESP_FAIL;
        received += (size_t)bytes;
    }
    body[received] = '\0';
    uint32_t address;
    char expected_digest[65];
    if (memchr(body, '\0', received) != NULL ||
        !parse_slot_confirmation(body, &address, expected_digest)) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Invalid slot confirmation");
    }
    const esp_partition_t *running = esp_ota_get_running_partition();
    const esp_partition_t *boot = esp_ota_get_boot_partition();
    const esp_partition_t *target = running != NULL ? esp_ota_get_next_update_partition(running) : NULL;
    if (target == NULL || boot == NULL || boot->address != running->address ||
        target->address == running->address || target->address != address) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Target slot no longer available");
    }
    esp_ota_img_states_t running_state;
    if (esp_ota_get_state_partition(running, &running_state) == ESP_OK &&
        running_state == ESP_OTA_IMG_PENDING_VERIFY) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Running image is pending verification");
    }
    esp_app_desc_t desc;
    uint8_t digest[32];
    char actual_digest[65];
    if (inspect_slot(target, &desc, digest) != ESP_OK) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Target image is invalid");
    }
    format_digest(digest, actual_digest);
    if (strcmp(expected_digest, actual_digest) != 0) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Target image changed");
    }
    esp_timer_handle_t timer;
    const esp_timer_create_args_t args = {.callback = restart_for_ota, .name = "ota_restart"};
    if (esp_timer_create(&args, &timer) != ESP_OK) {
        return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "Cannot prepare restart");
    }
    if (esp_ota_set_boot_partition(target) != ESP_OK) {
        esp_timer_delete(timer);
        return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "Cannot select boot slot");
    }
    firmware_upload_mark_rebooting();
    bool scheduled = esp_timer_start_once(timer, 1500000) == ESP_OK;
    if (!scheduled) {
        esp_timer_delete(timer);
    }
    esp_err_t error = httpd_resp_set_type(request, "application/json");
    return error == ESP_OK ? httpd_resp_sendstr(request, scheduled ?
        "{\"ok\":true,\"rebooting\":true}" :
        "{\"ok\":true,\"restartRequired\":true}") : error;
}
