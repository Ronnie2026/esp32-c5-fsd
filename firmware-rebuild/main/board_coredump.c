#include "board_coredump.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "board_boot.h"
#include "json_text.h"
#include "sdkconfig.h"

#if CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH
#include "esp_app_desc.h"
#include "esp_core_dump.h"
#include "esp_partition.h"
#include "psa/crypto.h"

static esp_err_t calculate_dump_sha256(const esp_partition_t *partition, size_t size, char text[65])
{
    uint8_t block[512], digest[32];
    psa_hash_operation_t operation = PSA_HASH_OPERATION_INIT;
    if (psa_crypto_init() != PSA_SUCCESS) {
        return ESP_FAIL;
    }
    psa_status_t status = psa_hash_setup(&operation, PSA_ALG_SHA_256);
    esp_err_t error = ESP_OK;
    for (size_t offset = 0; offset < size && status == PSA_SUCCESS;) {
        size_t length = size - offset < sizeof(block) ? size - offset : sizeof(block);
        error = esp_partition_read(partition, offset, block, length);
        if (error != ESP_OK) {
            break;
        }
        status = psa_hash_update(&operation, block, length);
        offset += length;
    }
    size_t digest_size = 0;
    if (error == ESP_OK && status == PSA_SUCCESS) {
        status = psa_hash_finish(&operation, digest, sizeof(digest), &digest_size);
    }
    psa_hash_abort(&operation);
    if (error != ESP_OK) {
        return error;
    }
    if (status != PSA_SUCCESS || digest_size != sizeof(digest)) {
        return ESP_FAIL;
    }
    for (size_t i = 0; i < sizeof(digest); ++i) {
        snprintf(text + i * 2, 3, "%02x", (unsigned)digest[i]);
    }
    return ESP_OK;
}

static const char *inspect_dump(size_t *available_size, char sha256[65])
{
    const esp_partition_t *partition = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_COREDUMP, NULL);
    if (partition == NULL) {
        return "partition_not_found";
    }
    size_t address, size;
    esp_err_t error = esp_core_dump_image_get(&address, &size);
    if (error == ESP_ERR_NOT_FOUND) {
        return "empty";
    }
    if (error != ESP_OK) {
        return esp_err_to_name(error);
    }
    // The configured IDF format has a length field and a SHA-256 trailer.
    if (address != partition->address || size < sizeof(uint32_t) + 32 || size > partition->size) {
        return "ESP_ERR_INVALID_SIZE";
    }
    error = esp_core_dump_image_check();
    if (error == ESP_OK) {
        error = calculate_dump_sha256(partition, size, sha256);
    }
    if (error != ESP_OK) {
        return esp_err_to_name(error);
    }
    *available_size = size;
    return "ESP_OK";
}

static const char *read_dump_summary(char task[JSON_TEXT32_CAPACITY], char elf_prefix[65])
{
    esp_core_dump_summary_t *summary = calloc(1, sizeof(*summary));
    if (summary == NULL) return "ESP_ERR_NO_MEM";

    esp_err_t error = esp_core_dump_get_summary(summary);
    if (error == ESP_OK) {
        uint8_t task_name[sizeof(summary->exc_task) + 1] = {0};
        memcpy(task_name, summary->exc_task, sizeof(summary->exc_task));
        json_escape_text32(task_name, task);

        const char *elf_hash = (const char *)summary->app_elf_sha256;
        size_t length = strnlen(elf_hash, sizeof(summary->app_elf_sha256));
        if (length < 65) {
            memcpy(elf_prefix, elf_hash, length);
            elf_prefix[length] = '\0';
            if (strspn(elf_prefix, "0123456789abcdefABCDEF") != length) elf_prefix[0] = '\0';
        }
    }
    free(summary);
    return error == ESP_OK && task[0] == '\0' && elf_prefix[0] == '\0'
        ? "empty_summary" : esp_err_to_name(error);
}
#endif

esp_err_t board_coredump_info(httpd_req_t *request)
{
    size_t size = 0;
    char sha256[65] = "";
    const char *check_result = "disabled";
    char task[JSON_TEXT32_CAPACITY] = "";
    char elf_prefix[65] = "";
    const char *summary_result = "not_available";
#if CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH
    check_result = inspect_dump(&size, sha256);
    if (size != 0) summary_result = read_dump_summary(task, elf_prefix);
#endif

    char body[640];
    int length = snprintf(body, sizeof(body),
        "{\"available\":%s,\"size\":%zu,\"sha256\":\"%s\",\"bootSessionId\":\"%s\","
        "\"imageCheckResult\":\"%s\",\"summaryAvailable\":%s,\"summaryResult\":\"%s\","
        "\"crashedTask\":\"%s\",\"crashedAppElfSha256Prefix\":\"%s\"}",
        size ? "true" : "false", size, sha256, board_boot_session_id(), check_result,
        task[0] || elf_prefix[0] ? "true" : "false", summary_result, task, elf_prefix);
    if (length < 0 || (size_t)length >= sizeof(body)) {
        return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "Core dump status unavailable");
    }
    esp_err_t error = httpd_resp_set_type(request, "application/json");
    if (error == ESP_OK) {
        error = httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    }
    return error == ESP_OK ? httpd_resp_send(request, body, length) : error;
}

esp_err_t board_coredump_download_handler(httpd_req_t *request)
{
#if CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH
    size_t size = 0;
    char sha256[65] = "";
    const char *check_result = inspect_dump(&size, sha256);
    if (size == 0) {
        char body[160];
        snprintf(body, sizeof(body), "{\"ok\":false,\"error\":\"%s\"}", check_result);
        httpd_resp_set_status(request, "404 Not Found");
        httpd_resp_set_type(request, "application/json");
        httpd_resp_set_hdr(request, "Cache-Control", "no-store");
        return httpd_resp_sendstr(request, body);
    }

    const esp_partition_t *partition = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_COREDUMP, NULL);
    if (partition == NULL) {
        httpd_resp_set_status(request, "404 Not Found");
        httpd_resp_set_type(request, "application/json");
        return httpd_resp_sendstr(request, "{\"ok\":false,\"error\":\"partition_not_found\"}");
    }

    uint8_t *chunk = malloc(1024);
    if (chunk == NULL) {
        return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "No memory for coredump");
    }

    char elf_hex[65] = "";
    const esp_app_desc_t *desc = esp_app_get_description();
    if (desc != NULL) {
        for (size_t i = 0; i < sizeof(desc->app_elf_sha256); ++i) {
            snprintf(elf_hex + i * 2, 3, "%02x", (unsigned)desc->app_elf_sha256[i]);
        }
    }

    httpd_resp_set_type(request, "application/octet-stream");
    httpd_resp_set_hdr(request, "Content-Disposition", "attachment; filename=\"coredump.bin\"");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    httpd_resp_set_hdr(request, "X-Firmware-Version", "P2.3.0.3");
    httpd_resp_set_hdr(request, "X-Diagnostic-Boot-Session", board_boot_session_id());
    httpd_resp_set_hdr(request, "X-Core-Dump-SHA256", sha256);
    if (elf_hex[0] != '\0') {
        httpd_resp_set_hdr(request, "X-App-ELF-SHA256", elf_hex);
    }

    esp_err_t err = ESP_OK;
    for (size_t offset = 0; offset < size; ) {
        size_t len = size - offset < 1024 ? size - offset : 1024;
        err = esp_partition_read(partition, offset, chunk, len);
        if (err != ESP_OK) break;
        err = httpd_resp_send_chunk(request, (const char *)chunk, (ssize_t)len);
        if (err != ESP_OK) break;
        offset += len;
    }
    free(chunk);
    if (err == ESP_OK) {
        return httpd_resp_send_chunk(request, NULL, 0);
    }
    httpd_resp_send_chunk(request, NULL, 0);
    return err;
#else
    httpd_resp_set_status(request, "404 Not Found");
    httpd_resp_set_type(request, "application/json");
    return httpd_resp_sendstr(request, "{\"ok\":false,\"error\":\"disabled\"}");
#endif
}
