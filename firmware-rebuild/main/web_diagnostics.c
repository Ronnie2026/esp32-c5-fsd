#include "web_diagnostics.h"

#include <inttypes.h>
#include <errno.h>
#include <stdio.h>
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "lwip/sockets.h"
#include "board_boot.h"
#include "board_temperature.h"
#include "management_network.h"
#include "station_uplink.h"

enum { HISTORY_CAPACITY = 24 };

typedef struct {
    const char *endpoint;
    uint32_t sequence;
    uint64_t started_ms;
    uint64_t build_us;
    uint64_t send_us;
    uint64_t total_us;
    size_t body_size;
    size_t bytes_written;
    unsigned write_calls;
    unsigned zero_write_calls;
    unsigned partial_write_calls;
    bool chunked;
    bool complete;
    bool timed_out;
} web_record_t;

// All readers and writers run on the single management HTTP server task.
static web_record_t history[HISTORY_CAPACITY];
static unsigned head;
static unsigned count;
static uint32_t sequence;
static uint64_t last_handle_us;
static uint64_t max_handle_us;
static web_record_t *active_record;
static int active_socket;

web_diagnostics_timing_t web_diagnostics_timing(void)
{
    return (web_diagnostics_timing_t){.last_us = last_handle_us, .max_us = max_handle_us};
}

static int measured_send(httpd_handle_t server, int fd, const char *data, size_t length, int flags)
{
    if (data == NULL) return HTTPD_SOCK_ERR_INVALID;
    int written = send(fd, data, length, flags);
    int send_errno = written < 0 ? errno : 0;
    bool timed_out = send_errno == EAGAIN || send_errno == EINTR;
    if (active_record != NULL && active_socket == fd) {
        ++active_record->write_calls;
        if (written > 0) {
            active_record->bytes_written += (size_t)written;
            if ((size_t)written < length) ++active_record->partial_write_calls;
        } else if (written == 0) {
            ++active_record->zero_write_calls;
        }
        active_record->timed_out |= timed_out;
    }
    // A zero-length write may succeed. A nonempty write must make progress.
    if (written > 0 || (written == 0 && length == 0)) return written;
    if (timed_out) return HTTPD_SOCK_ERR_TIMEOUT;
    switch (send_errno) {
    case EINVAL:
    case EBADF:
    case EFAULT:
    case ENOTSOCK:
        return HTTPD_SOCK_ERR_INVALID;
    default:
        return HTTPD_SOCK_ERR_FAIL;
    }
}

esp_err_t web_metrics_open_session(httpd_handle_t server, int fd)
{
    return httpd_sess_set_send_override(server, fd, measured_send);
}

static esp_err_t prepare_json(httpd_req_t *request)
{
    esp_err_t error = httpd_resp_set_type(request, "application/json");
    return error == ESP_OK ? httpd_resp_set_hdr(request, "Cache-Control", "no-store") : error;
}

static esp_err_t send_measured_response(httpd_req_t *request, const char *endpoint,
                                        const char *body, size_t length, int64_t started_us,
                                        web_chunk_writer_t chunk_writer)
{
    esp_err_t error = prepare_json(request);
    if (error != ESP_OK) return error;

    web_record_t record = {.endpoint = endpoint, .chunked = chunk_writer != NULL};
    active_socket = httpd_req_to_sockfd(request);
    active_record = &record;
    if (chunk_writer != NULL) {
        error = chunk_writer(request, body, length);
    } else {
        record.body_size = length;
        int64_t send_started_us = esp_timer_get_time();
        error = httpd_resp_send(request, body, length);
        record.send_us = (uint64_t)(esp_timer_get_time() - send_started_us);
    }
    int64_t finished_us = esp_timer_get_time();
    active_record = NULL;
    record.sequence = ++sequence;
    record.started_ms = (uint64_t)(started_us / 1000);
    record.total_us = (uint64_t)(finished_us - started_us);
    record.build_us = record.total_us - record.send_us;
    record.complete = error == ESP_OK;
    history[head] = record;
    head = (head + 1) % HISTORY_CAPACITY;
    if (count < HISTORY_CAPACITY) {
        ++count;
    }
    last_handle_us = record.total_us;
    if (last_handle_us > max_handle_us) {
        max_handle_us = last_handle_us;
    }
    return error;
}

esp_err_t web_send_measured_json(httpd_req_t *request, const char *endpoint,
                                 const char *body, size_t length, int64_t started_us)
{
    return send_measured_response(request, endpoint, body, length, started_us, NULL);
}

esp_err_t web_send_measured_chunked_json(httpd_req_t *request, const char *endpoint,
    const char *body, size_t length, int64_t started_us, web_chunk_writer_t writer)
{
    return send_measured_response(request, endpoint, body, length, started_us, writer);
}

esp_err_t web_send_measured_json_chunk(httpd_req_t *request, const char *data, size_t length)
{
    int64_t start = esp_timer_get_time();
    esp_err_t error = httpd_resp_send_chunk(request, data, length);
    if (active_record != NULL) {
        active_record->send_us += (uint64_t)(esp_timer_get_time() - start);
        active_record->body_size += length;
    }
    return error;
}

esp_err_t web_management_health(httpd_req_t *request)
{
    bool ap_up = management_network_ap_is_running();
    board_temperature_sample_t temp_sample = {0};
    bool temp_ok = (board_temperature_read(&temp_sample) == ESP_OK);
    int temp_cx10 = temp_ok ? temp_sample.current_tenths : 0;
    int temp_level = !temp_ok ? 2 : (temp_cx10 >= 900 ? 2 : (temp_cx10 >= 750 ? 1 : 0));
    int sys_level = ap_up ? 0 : 1;
    const char *reason_text = ap_up ? "正常" : "AP 未运行";
    char body[512];
    int length = snprintf(body, sizeof(body),
        "{\"ok\":%s,\"scope\":\"management_http\",\"bootSessionId\":\"%s\","
        "\"capturedAtMs\":%" PRIu64 ",\"apRunning\":%s,"
        "\"level\":%d,\"rawLevel\":%d,\"pendingMs\":0,"
        "\"reasonText\":\"%s\",\"rawReasonText\":\"%s\","
        "\"tempValid\":%d,\"tempLevel\":%d,\"chipTempCx10\":%d}",
        ap_up ? "true" : "false", board_boot_session_id(),
        (uint64_t)(esp_timer_get_time() / 1000), ap_up ? "true" : "false",
        sys_level, sys_level, reason_text, reason_text,
        temp_ok ? 1 : 0, temp_level, temp_cx10);
    if (length < 0 || (size_t)length >= sizeof(body)) {
        return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "Health response unavailable");
    }
    esp_err_t error = prepare_json(request);
    return error == ESP_OK ? httpd_resp_send(request, body, length) : error;
}

esp_err_t web_metrics_handler(httpd_req_t *request)
{
    station_uplink_status_t sta = station_uplink_status();
    char chunk[640];
    int length = snprintf(chunk, sizeof(chunk),
        "{\"schemaVersion\":1,\"bootSessionId\":\"%s\",\"capturedAtMs\":%" PRIu64 ",\"historyCapacity\":%u,"
        "\"historySize\":%u,\"lastSequence\":%" PRIu32 ",\"webLastHandleUs\":%" PRIu64 ","
        "\"webMaxHandleUs\":%" PRIu64 ",\"freeHeap\":%zu,\"externalWifiEnabled\":%s,"
        "\"externalWifiConnected\":%s,\"apRunning\":%s,\"records\":[",
        board_boot_session_id(), (uint64_t)(esp_timer_get_time() / 1000), (unsigned)HISTORY_CAPACITY, count, sequence,
        last_handle_us, max_handle_us, heap_caps_get_free_size(MALLOC_CAP_8BIT),
        sta.enabled ? "true" : "false", sta.associated && sta.ip.addr ? "true" : "false",
        management_network_ap_is_running() ? "true" : "false");
    if (length < 0 || (size_t)length >= sizeof(chunk)) {
        return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "Web metrics unavailable");
    }
    esp_err_t error = prepare_json(request);
    if (error == ESP_OK) error = httpd_resp_send_chunk(request, chunk, length);
    for (unsigned i = 0; i < count && error == ESP_OK; ++i) {
        const web_record_t *record = &history[(head + HISTORY_CAPACITY - count + i) % HISTORY_CAPACITY];
        length = snprintf(chunk, sizeof(chunk),
            "%s{\"sequence\":%" PRIu32 ",\"startedAtMs\":%" PRIu64 ",\"endpoint\":\"%s\","
            "\"writer\":\"standard\",\"chunked\":%s,\"statusCode\":200,\"buildUs\":%" PRIu64 ","
            "\"sendUs\":%" PRIu64 ",\"totalUs\":%" PRIu64 ",\"bodyBytes\":%zu,"
            "\"bytesWritten\":%zu,\"writeCalls\":%u,\"zeroWriteCalls\":%u,\"partialWriteCalls\":%u,"
            "\"writeObserved\":%s,\"complete\":%s,\"timedOut\":%s}",
            i ? "," : "", record->sequence, record->started_ms, record->endpoint,
            record->chunked ? "true" : "false", record->build_us, record->send_us, record->total_us,
            record->body_size, record->bytes_written, record->write_calls, record->zero_write_calls,
            record->partial_write_calls, record->write_calls ? "true" : "false",
            record->complete ? "true" : "false", record->timed_out ? "true" : "false");
        if (length < 0 || (size_t)length >= sizeof(chunk)) return ESP_FAIL;
        error = httpd_resp_send_chunk(request, chunk, length);
    }
    if (error == ESP_OK) error = httpd_resp_sendstr_chunk(request, "]}");
    if (error == ESP_OK) error = httpd_resp_send_chunk(request, NULL, 0);
    return error;
}
