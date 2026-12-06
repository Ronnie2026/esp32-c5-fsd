#include "spiffs_storage.h"

#include "esp_crc.h"
#include "esp_log.h"
#include "esp_spiffs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdio.h>
#include <string.h>

#define TAG "spiffs_rec"
#define SPIFFS_BASE_PATH "/spiffs"
#define B40NET_FILE_PATH "/spiffs/b40net_records.bin"

static portMUX_TYPE spiffs_lock = portMUX_INITIALIZER_UNLOCKED;
static bool spiffs_mounted = false;
static b40net_record_v1_t current_rec;

static uint32_t compute_record_crc(const b40net_record_v1_t *r)
{
    return esp_crc32_le(0u, (const uint8_t *)r, offsetof(b40net_record_v1_t, crc32));
}

static void init_empty_record(b40net_record_v1_t *r)
{
    memset(r, 0, sizeof(*r));
    memcpy(r->magic, B40NET_MAGIC, 6);
    memcpy(r->version, B40NET_VERSION, 8);
    r->crc32 = compute_record_crc(r);
}

static bool validate_record(const b40net_record_v1_t *r)
{
    if (memcmp(r->magic, B40NET_MAGIC, 6) != 0) return false;
    if (memcmp(r->version, B40NET_VERSION, 8) != 0) return false;
    return r->crc32 == compute_record_crc(r);
}

static esp_err_t persist_record_locked_copy(const b40net_record_v1_t *rec)
{
    if (!spiffs_mounted) {
        return ESP_ERR_INVALID_STATE;
    }
    FILE *fp = fopen(B40NET_FILE_PATH, "wb");
    if (fp == NULL) {
        return ESP_FAIL;
    }
    size_t written = fwrite(rec, 1, sizeof(*rec), fp);
    fclose(fp);
    return (written == sizeof(*rec)) ? ESP_OK : ESP_FAIL;
}

void spiffs_storage_init(void)
{
    esp_vfs_spiffs_conf_t conf = {
        .base_path = SPIFFS_BASE_PATH,
        .partition_label = "spiffs",
        .max_files = 4,
        .format_if_mount_failed = true,
    };

    esp_err_t err = esp_vfs_spiffs_register(&conf);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "SPIFFS mount failed (%s); falling back to memory-only records", esp_err_to_name(err));
        init_empty_record(&current_rec);
        return;
    }

    spiffs_mounted = true;
    b40net_record_v1_t loaded;
    bool loaded_ok = false;
    FILE *fp = fopen(B40NET_FILE_PATH, "rb");
    if (fp != NULL) {
        if (fread(&loaded, 1, sizeof(loaded), fp) == sizeof(loaded) && validate_record(&loaded)) {
            loaded_ok = true;
        }
        fclose(fp);
    }

    if (!loaded_ok) {
        init_empty_record(&loaded);
        persist_record_locked_copy(&loaded);
    }

    taskENTER_CRITICAL(&spiffs_lock);
    current_rec = loaded;
    taskEXIT_CRITICAL(&spiffs_lock);

    size_t total = 0, used = 0;
    esp_spiffs_info("spiffs", &total, &used);
    ESP_LOGI(TAG, "SPIFFS mounted (%u/%u bytes), B40NET/recordV1 total=%lu",
             (unsigned)used, (unsigned)total, (unsigned long)loaded.total_count);
}

esp_err_t spiffs_records_append(uint32_t ts_sec)
{
    b40net_record_v1_t next;
    taskENTER_CRITICAL(&spiffs_lock);
    next = current_rec;
    next.total_count++;
    next.subtotal_count++;
    next.last_ts_sec = ts_sec;
    next.crc32 = compute_record_crc(&next);
    current_rec = next;
    taskEXIT_CRITICAL(&spiffs_lock);
    return persist_record_locked_copy(&next);
}

esp_err_t spiffs_records_clear(uint32_t ts_sec)
{
    b40net_record_v1_t next;
    taskENTER_CRITICAL(&spiffs_lock);
    next = current_rec;
    next.total_count = 0u;
    next.subtotal_count = 0u;
    next.clear_count++;
    next.last_ts_sec = ts_sec;
    next.crc32 = compute_record_crc(&next);
    current_rec = next;
    taskEXIT_CRITICAL(&spiffs_lock);
    return persist_record_locked_copy(&next);
}

esp_err_t spiffs_records_reset_subtotal(uint32_t ts_sec)
{
    b40net_record_v1_t next;
    taskENTER_CRITICAL(&spiffs_lock);
    next = current_rec;
    next.subtotal_count = 0u;
    next.subtotal_reset_count++;
    next.last_ts_sec = ts_sec;
    next.crc32 = compute_record_crc(&next);
    current_rec = next;
    taskEXIT_CRITICAL(&spiffs_lock);
    return persist_record_locked_copy(&next);
}

spiffs_storage_status_t spiffs_storage_snapshot(void)
{
    spiffs_storage_status_t st;
    memset(&st, 0, sizeof(st));
    st.mounted = spiffs_mounted;
    if (spiffs_mounted) {
        esp_spiffs_info("spiffs", &st.total_bytes, &st.used_bytes);
    }
    taskENTER_CRITICAL(&spiffs_lock);
    st.rec = current_rec;
    taskEXIT_CRITICAL(&spiffs_lock);
    return st;
}
