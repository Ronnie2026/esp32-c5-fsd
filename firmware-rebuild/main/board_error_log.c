#include "board_error_log.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "esp_log.h"
#include "esp_spiffs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "management_auth.h"
#include "management_network.h"

#define ERR_LOG_PRIMARY "/spiffs/error.log"
#define ERR_LOG_ARCHIVE "/spiffs/error.log.1"
#define ERR_LOG_LINE_BUF 256u
#define ERR_LOG_FLUSH_CHUNK 1024u

static portMUX_TYPE ram_lock = portMUX_INITIALIZER_UNLOCKED;
static char ram_ring[BOARD_ERROR_LOG_RAM_CAP];
static size_t ram_head = 0; // Next write position
static size_t ram_len = 0;  // Valid bytes in ram_ring
static size_t pending_head = 0;
static size_t pending_len = 0;

static uint32_t captured_lines = 0;
static uint32_t dropped_lines = 0;
static uint32_t rotations = 0;
static bool log_initialized = false;
static volatile bool in_hook = false;

static vprintf_like_t prev_vprintf = NULL;
static TaskHandle_t flush_task_handle = NULL;
static SemaphoreHandle_t file_mutex = NULL;

static bool is_warn_or_error_line(const char *s, size_t len)
{
    if (s == NULL || len < 3u) {
        return false;
    }
    size_t i = 0;
    // Skip optional ANSI escape sequence like "\x1b[0;31m"
    if (s[0] == '\x1b' && i + 1u < len && s[1] == '[') {
        i = 2u;
        while (i < len && s[i] != 'm') {
            i++;
        }
        if (i < len && s[i] == 'm') {
            i++;
        }
    }
    if (i + 2u > len) {
        return false;
    }
    return (s[i] == 'W' || s[i] == 'E') && (s[i + 1u] == ' ' || s[i + 1u] == '(');
}

static void ring_push_bytes_locked(const char *data, size_t len)
{
    for (size_t i = 0; i < len; ++i) {
        ram_ring[ram_head] = data[i];
        ram_head = (ram_head + 1u) % BOARD_ERROR_LOG_RAM_CAP;
        if (ram_len < BOARD_ERROR_LOG_RAM_CAP) {
            ram_len++;
        }
        pending_head = (pending_head + 1u) % BOARD_ERROR_LOG_RAM_CAP;
        if (pending_len < BOARD_ERROR_LOG_RAM_CAP) {
            pending_len++;
        } else {
            dropped_lines++;
        }
    }
}

void board_error_log_capture_line(const char *line, size_t len)
{
    if (!is_warn_or_error_line(line, len)) {
        return;
    }
    taskENTER_CRITICAL(&ram_lock);
    ring_push_bytes_locked(line, len);
    if (line[len - 1u] != '\n') {
        const char nl = '\n';
        ring_push_bytes_locked(&nl, 1u);
    }
    captured_lines++;
    taskEXIT_CRITICAL(&ram_lock);
}

static int errlog_vprintf(const char *fmt, va_list args)
{
    va_list copy;
    va_copy(copy, args);
    int ret = 0;
    if (prev_vprintf != NULL) {
        ret = prev_vprintf(fmt, args);
    } else {
        ret = vprintf(fmt, args);
    }

    if (!xPortInIsrContext() && !in_hook) {
        in_hook = true;
        char buf[ERR_LOG_LINE_BUF];
        int n = vsnprintf(buf, sizeof(buf), fmt, copy);
        if (n > 0) {
            size_t len = (size_t)n;
            if (len >= sizeof(buf)) {
                len = sizeof(buf) - 1u;
                buf[len - 1u] = '\n';
            }
            if (is_warn_or_error_line(buf, len)) {
                board_error_log_capture_line(buf, len);
                if (flush_task_handle != NULL) {
                    xTaskNotifyGive(flush_task_handle);
                }
            }
        }
        in_hook = false;
    }
    va_end(copy);
    return ret;
}

static size_t file_size_bytes(const char *path)
{
    struct stat st;
    if (stat(path, &st) != 0 || st.st_size < 0) {
        return 0;
    }
    return (size_t)st.st_size;
}

static void append_to_spiffs_locked(const char *chunk, size_t len)
{
    if (chunk == NULL || len == 0 || !esp_spiffs_mounted("spiffs")) {
        return;
    }
    size_t cur = file_size_bytes(ERR_LOG_PRIMARY);
    if (cur + len > BOARD_ERROR_LOG_FILE_MAX) {
        remove(ERR_LOG_ARCHIVE);
        if (rename(ERR_LOG_PRIMARY, ERR_LOG_ARCHIVE) == 0) {
            rotations++;
        } else {
            remove(ERR_LOG_PRIMARY);
        }
    }
    FILE *fp = fopen(ERR_LOG_PRIMARY, "ab");
    if (fp != NULL) {
        fwrite(chunk, 1u, len, fp);
        fclose(fp);
    }
}

static void flush_pending_to_spiffs(void)
{
    if (file_mutex == NULL || !esp_spiffs_mounted("spiffs")) {
        return;
    }
    char *tmp = malloc(ERR_LOG_FLUSH_CHUNK);
    if (tmp == NULL) {
        return;
    }
    if (xSemaphoreTake(file_mutex, pdMS_TO_TICKS(200)) == pdTRUE) {
        for (;;) {
            size_t take = 0;
            taskENTER_CRITICAL(&ram_lock);
            if (pending_len > 0u) {
                take = pending_len > ERR_LOG_FLUSH_CHUNK ? ERR_LOG_FLUSH_CHUNK : pending_len;
                size_t start = (pending_head + BOARD_ERROR_LOG_RAM_CAP - pending_len) % BOARD_ERROR_LOG_RAM_CAP;
                for (size_t i = 0; i < take; ++i) {
                    tmp[i] = ram_ring[(start + i) % BOARD_ERROR_LOG_RAM_CAP];
                }
                pending_len -= take;
            }
            taskEXIT_CRITICAL(&ram_lock);
            if (take == 0u) {
                break;
            }
            in_hook = true;
            append_to_spiffs_locked(tmp, take);
            in_hook = false;
        }
        xSemaphoreGive(file_mutex);
    }
    free(tmp);
}

static void errlog_flush_task(void *arg)
{
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(2000));
        flush_pending_to_spiffs();
    }
}

size_t board_error_log_read_ram(char *out, size_t cap)
{
    if (out == NULL || cap == 0u) {
        return 0u;
    }
    taskENTER_CRITICAL(&ram_lock);
    size_t n = ram_len < (cap - 1u) ? ram_len : (cap - 1u);
    size_t start = (ram_head + BOARD_ERROR_LOG_RAM_CAP - n) % BOARD_ERROR_LOG_RAM_CAP;
    for (size_t i = 0; i < n; ++i) {
        out[i] = ram_ring[(start + i) % BOARD_ERROR_LOG_RAM_CAP];
    }
    out[n] = '\0';
    taskEXIT_CRITICAL(&ram_lock);
    return n;
}

void board_error_log_clear_all(void)
{
    taskENTER_CRITICAL(&ram_lock);
    ram_head = 0;
    ram_len = 0;
    pending_head = 0;
    pending_len = 0;
    captured_lines = 0;
    dropped_lines = 0;
    taskEXIT_CRITICAL(&ram_lock);

    if (file_mutex != NULL && xSemaphoreTake(file_mutex, pdMS_TO_TICKS(500)) == pdTRUE) {
        if (esp_spiffs_mounted("spiffs")) {
            in_hook = true;
            remove(ERR_LOG_PRIMARY);
            remove(ERR_LOG_ARCHIVE);
            in_hook = false;
        }
        xSemaphoreGive(file_mutex);
    }
}

board_error_log_stats_t board_error_log_stats(void)
{
    board_error_log_stats_t st = {0};
    st.initialized = log_initialized;
    st.spiffs_ready = esp_spiffs_mounted("spiffs");
    taskENTER_CRITICAL(&ram_lock);
    st.captured_lines = captured_lines;
    st.dropped_lines = dropped_lines;
    st.rotations = rotations;
    st.ram_used_bytes = ram_len;
    taskEXIT_CRITICAL(&ram_lock);
    if (st.spiffs_ready) {
        st.file_bytes = file_size_bytes(ERR_LOG_PRIMARY);
        st.archive_bytes = file_size_bytes(ERR_LOG_ARCHIVE);
    }
    return st;
}

static esp_err_t send_file_chunks(httpd_req_t *request, const char *path, char *buf, size_t buf_sz, bool *sent_any)
{
    FILE *fp = fopen(path, "rb");
    if (fp == NULL) {
        return ESP_OK;
    }
    esp_err_t err = ESP_OK;
    size_t n = 0;
    while ((n = fread(buf, 1u, buf_sz, fp)) > 0u) {
        *sent_any = true;
        err = httpd_resp_send_chunk(request, buf, (ssize_t)n);
        if (err != ESP_OK) {
            break;
        }
    }
    fclose(fp);
    return err;
}

esp_err_t board_error_log_get_handler(httpd_req_t *request)
{
    flush_pending_to_spiffs();

    bool as_download = false;
    char q[64] = {0};
    if (httpd_req_get_url_query_len(request) > 0 &&
        httpd_req_get_url_query_len(request) < sizeof(q) &&
        httpd_req_get_url_query_str(request, q, sizeof(q)) == ESP_OK) {
        char val[8] = {0};
        if (httpd_query_key_value(q, "download", val, sizeof(val)) == ESP_OK &&
            (strcmp(val, "1") == 0 || strcmp(val, "true") == 0)) {
            as_download = true;
        }
    }

    httpd_resp_set_type(request, "text/plain; charset=utf-8");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    if (as_download) {
        httpd_resp_set_hdr(request, "Content-Disposition", "attachment; filename=\"error.log\"");
    }

    char *buf = malloc(ERR_LOG_FLUSH_CHUNK);
    if (buf == NULL) {
        return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "Log buffer unavailable");
    }

    bool sent_any = false;
    esp_err_t err = ESP_OK;
    if (esp_spiffs_mounted("spiffs") && file_mutex != NULL &&
        xSemaphoreTake(file_mutex, pdMS_TO_TICKS(500)) == pdTRUE) {
        err = send_file_chunks(request, ERR_LOG_ARCHIVE, buf, ERR_LOG_FLUSH_CHUNK, &sent_any);
        if (err == ESP_OK) {
            err = send_file_chunks(request, ERR_LOG_PRIMARY, buf, ERR_LOG_FLUSH_CHUNK, &sent_any);
        }
        xSemaphoreGive(file_mutex);
    }

    if (err == ESP_OK && !sent_any) {
        char *ram_copy = malloc(BOARD_ERROR_LOG_RAM_CAP + 1u);
        if (ram_copy != NULL) {
            size_t n = board_error_log_read_ram(ram_copy, BOARD_ERROR_LOG_RAM_CAP + 1u);
            if (n > 0u) {
                err = httpd_resp_send_chunk(request, ram_copy, (ssize_t)n);
            }
            free(ram_copy);
        }
    }

    free(buf);
    if (err != ESP_OK) {
        return err;
    }
    return httpd_resp_send_chunk(request, NULL, 0);
}

esp_err_t board_error_log_clear_handler(httpd_req_t *request)
{
    if (!management_request_is_local(request)) {
        httpd_resp_set_status(request, "403 Forbidden");
        httpd_resp_set_type(request, "application/json");
        return httpd_resp_sendstr(request, "{\"ok\":false,\"error\":\"unexpected_origin\"}");
    }
    if (!management_auth_is_authenticated(request)) {
        httpd_resp_set_status(request, "401 Unauthorized");
        httpd_resp_set_type(request, "application/json");
        return httpd_resp_sendstr(request, "{\"ok\":false,\"error\":\"auth_required\"}");
    }
    board_error_log_clear_all();
    httpd_resp_set_status(request, "200 OK");
    httpd_resp_set_type(request, "application/json");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    return httpd_resp_sendstr(request, "{\"ok\":true,\"cleared\":true}");
}

void board_error_log_init(void)
{
    if (log_initialized) {
        return;
    }
    file_mutex = xSemaphoreCreateMutex();
    xTaskCreate(errlog_flush_task, "errlog_flush", 4096, NULL, 2, &flush_task_handle);
    prev_vprintf = esp_log_set_vprintf(errlog_vprintf);
    log_initialized = true;
}
