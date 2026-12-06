#ifndef SPIFFS_STORAGE_H
#define SPIFFS_STORAGE_H

#include "esp_err.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define B40NET_MAGIC "B40NET"
#define B40NET_VERSION "recordV1"

typedef struct __attribute__((packed)) {
    char magic[6];
    char version[8];
    uint16_t flags;
    uint32_t total_count;
    uint32_t subtotal_count;
    uint32_t clear_count;
    uint32_t subtotal_reset_count;
    uint32_t last_ts_sec;
    uint32_t crc32;
} b40net_record_v1_t;

typedef struct {
    bool mounted;
    size_t total_bytes;
    size_t used_bytes;
    b40net_record_v1_t rec;
} spiffs_storage_status_t;

void spiffs_storage_init(void);
esp_err_t spiffs_records_append(uint32_t ts_sec);
esp_err_t spiffs_records_clear(uint32_t ts_sec);
esp_err_t spiffs_records_reset_subtotal(uint32_t ts_sec);
spiffs_storage_status_t spiffs_storage_snapshot(void);

#ifdef __cplusplus
}
#endif

#endif
