#ifndef BOARD_ERROR_LOG_H
#define BOARD_ERROR_LOG_H

#include "esp_http_server.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BOARD_ERROR_LOG_RAM_CAP (16u * 1024u)
#define BOARD_ERROR_LOG_FILE_MAX (64u * 1024u)

typedef struct {
    bool initialized;
    bool spiffs_ready;
    uint32_t captured_lines;
    uint32_t dropped_lines;
    uint32_t rotations;
    size_t ram_used_bytes;
    size_t file_bytes;
    size_t archive_bytes;
} board_error_log_stats_t;

void board_error_log_init(void);
void board_error_log_capture_line(const char *line, size_t len);
size_t board_error_log_read_ram(char *out, size_t cap);
void board_error_log_clear_all(void);
board_error_log_stats_t board_error_log_stats(void);

esp_err_t board_error_log_get_handler(httpd_req_t *request);
esp_err_t board_error_log_clear_handler(httpd_req_t *request);

#ifdef __cplusplus
}
#endif

#endif
