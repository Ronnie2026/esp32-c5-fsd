#include "board_diagnostics.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include "esp_app_desc.h"
#include "esp_chip_info.h"
#include "esp_clk_tree.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "board_boot.h"
#include "board_runtime.h"
#include "board_tasks.h"
#include "board_temperature.h"
#include "hosted_diagnostics.h"
#include "system_status.h"
#include "web_diagnostics.h"

esp_err_t board_diagnostics_handler(httpd_req_t *request)
{
    int64_t started_us = esp_timer_get_time();
    esp_chip_info_t chip;
    char elf_sha256[65];
    esp_chip_info(&chip);
    esp_app_get_elf_sha256(elf_sha256, sizeof(elf_sha256));

    const uint32_t heap_caps = MALLOC_CAP_8BIT;
    const uint32_t internal_caps = MALLOC_CAP_8BIT | MALLOC_CAP_INTERNAL;
    const uint32_t dma_caps = MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL;
    const uint32_t psram_caps = MALLOC_CAP_8BIT | MALLOC_CAP_SPIRAM;
    multi_heap_info_t heap, internal, dma, psram;
    heap_caps_get_info(&heap, heap_caps);
    heap_caps_get_info(&internal, internal_caps);
    heap_caps_get_info(&dma, dma_caps);
    heap_caps_get_info(&psram, psram_caps);
    size_t psram_size = heap_caps_get_total_size(psram_caps);

    board_runtime_status_t runtime = board_runtime_read();
    uint32_t cpu_hz = 0;
    (void)esp_clk_tree_src_get_freq_hz(SOC_MOD_CLK_CPU, ESP_CLK_TREE_SRC_FREQ_PRECISION_EXACT, &cpu_hz);
    char load_fields[64] = "";
    if (runtime.valid) {
        snprintf(load_fields, sizeof(load_fields), ",\"core0Tenths\":%u,\"core1Tenths\":%u",
                 runtime.core0_tenths, runtime.core1_tenths);
    }
    board_temperature_sample_t sample;
    const esp_err_t temperature = board_temperature_read(&sample);
    char temperature_json[192];
    if (temperature == ESP_OK) {
        snprintf(temperature_json, sizeof(temperature_json),
            "{\"valid\":true,\"currentCx10\":%d,\"minCx10\":%d,\"maxCx10\":%d,"
            "\"rangeScope\":\"monitor_session\"}",
            sample.current_tenths, sample.minimum_tenths, sample.maximum_tenths);
    } else {
        snprintf(temperature_json, sizeof(temperature_json),
            "{\"valid\":false,\"error\":\"%s\",\"rangeScope\":\"monitor_session\"}",
            esp_err_to_name(temperature));
    }

    enum { RESPONSE_CAPACITY = 3400 };
    char *body = malloc(RESPONSE_CAPACITY);
    if (body == NULL) {
        return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR,
                                   "Diagnostics buffer unavailable");
    }
    hosted_diagnostics_t hosted = hosted_diagnostics_read();
    hosted_fault_record_t *previous = &hosted.previous_fault;
    static const char *const link_states[] = {"unknown", "up", "down", "fault"};
    web_diagnostics_timing_t web = web_diagnostics_timing();
    uint64_t captured_ms = (uint64_t)esp_timer_get_time() / 1000;
    int length = snprintf(body, RESPONSE_CAPACITY,
        "{\"capturedAtMs\":%" PRIu64 ",\"uptimeSec\":%" PRIu64 ","
        "\"device\":{\"chipModel\":\"ESP32-P4\",\"chipRevision\":\"%u.%u\","
        "\"firmwareVersion\":\"" REBUILT_FIRMWARE_VERSION "\",\"appElfSha256\":\"%s\","
        "\"bootSessionId\":\"%s\"},\"temperature\":%s,"
        "\"cpu\":{\"valid\":%s,\"warmingUp\":%s,\"activeCoreCount\":%u,"
        "\"sampleWindowMs\":%u,\"frequencyMhz\":%u,\"taskCount\":%u%s},"
        "\"memory\":{"
        "\"heap\":{\"free\":%zu,\"total\":%zu,\"minimum\":%zu,\"largest\":%zu},"
        "\"internal\":{\"free\":%zu,\"total\":%zu,\"minimum\":%zu,\"largest\":%zu,"
        "\"dmaFree\":%zu,\"dmaMinimum\":%zu,\"dmaLargest\":%zu},"
        "\"psram\":{\"present\":%s,\"free\":%zu,\"total\":%zu,\"minimum\":%zu,\"largest\":%zu},"
        "\"networkFault\":{\"hostedTransport\":{\"available\":%s,\"state\":\"%s\","
        "\"failureCount\":%" PRIu32 ",\"firstFailureAtMs\":%" PRIu64 ","
        "\"lastFailureAtMs\":%" PRIu64 ",\"lastEventAtMs\":%" PRIu64 ","
        "\"previous\":{\"valid\":%s,\"firstAtMs\":%" PRIu64 ",\"bootSessionId\":\"%s\","
        "\"appElfSha256\":\"%s\"}}}},"
        "\"loops\":{\"web\":{\"lastHandleUs\":%" PRIu64 ",\"maxHandleUs\":%" PRIu64 "}}}",
        captured_ms, captured_ms / 1000,
        (unsigned)chip.revision / 100, (unsigned)chip.revision % 100, elf_sha256,
        board_boot_session_id(), temperature_json,
        runtime.valid ? "true" : "false", runtime.warming_up ? "true" : "false",
        runtime.active_core_count, runtime.sample_window_ms, (unsigned)(cpu_hz / 1000000),
        runtime.task_count, load_fields,
        heap.total_free_bytes, heap_caps_get_total_size(heap_caps),
        heap.minimum_free_bytes, heap.largest_free_block,
        internal.total_free_bytes, heap_caps_get_total_size(internal_caps),
        internal.minimum_free_bytes, internal.largest_free_block,
        dma.total_free_bytes, dma.minimum_free_bytes, dma.largest_free_block,
        psram_size ? "true" : "false", psram.total_free_bytes, psram_size,
        psram.minimum_free_bytes, psram.largest_free_block,
        hosted.available ? "true" : "false", link_states[hosted.state], hosted.failure_count,
        hosted.first_failure_ms, hosted.last_failure_ms, hosted.last_event_ms,
        previous->boot_session_id[0] ? "true" : "false", previous->first_at_ms,
        previous->boot_session_id, previous->app_elf_sha256, web.last_us, web.max_us);
    if (length < 0 || length >= RESPONSE_CAPACITY) {
        free(body);
        return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR,
                                   "Diagnostics response unavailable");
    }
    int boot_length = board_boot_format_json(body + length - 1, RESPONSE_CAPACITY - (size_t)(length - 1));
    if (boot_length < 0) {
        free(body);
        return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR,
                                   "Boot diagnostics response unavailable");
    }
    length += boot_length - 1;
    esp_err_t error;
    if (board_tasks_requested(request)) {
        error = web_send_measured_chunked_json(request, "system_status", body, length, started_us,
                                               board_tasks_finish_response);
    } else {
        error = web_send_measured_json(request, "system_status", body, length, started_us);
    }
    free(body);
    return error;
}
