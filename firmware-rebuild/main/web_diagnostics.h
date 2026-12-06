#pragma once

#include <stdint.h>
#include "esp_http_server.h"

typedef esp_err_t (*web_chunk_writer_t)(httpd_req_t *request, const char *body, size_t length);
typedef struct {
    uint64_t last_us;
    uint64_t max_us;
} web_diagnostics_timing_t;

web_diagnostics_timing_t web_diagnostics_timing(void);
esp_err_t web_management_health(httpd_req_t *request);
esp_err_t web_metrics_handler(httpd_req_t *request);
esp_err_t web_metrics_open_session(httpd_handle_t server, int fd);
esp_err_t web_send_measured_json(httpd_req_t *request, const char *endpoint,
                                 const char *body, size_t length, int64_t started_us);
esp_err_t web_send_measured_chunked_json(httpd_req_t *request, const char *endpoint,
    const char *body, size_t length, int64_t started_us, web_chunk_writer_t writer);
esp_err_t web_send_measured_json_chunk(httpd_req_t *request, const char *data, size_t length);
