#include "board_runtime.h"

#include <stdint.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"

enum {
    SAMPLE_MS = 1000,
    MIN_INTERVAL_US = 500000,
    MAX_INTERVAL_US = 3000000,
};

typedef struct {
    int64_t timestamp_us;
    unsigned window_ms;
    unsigned busy_tenths;
} cpu_sample_t;

static portMUX_TYPE samples_lock = portMUX_INITIALIZER_UNLOCKED;
static cpu_sample_t samples[configNUMBER_OF_CORES];
static int64_t startup_us;

static void sample_core(void *context)
{
    BaseType_t core = (BaseType_t)(uintptr_t)context;
    TickType_t wake = xTaskGetTickCount();
    int64_t previous_us = esp_timer_get_time();
    uint64_t previous_idle = ulTaskGetIdleRunTimeCounterForCore(core);

    for (;;) {
        vTaskDelayUntil(&wake, pdMS_TO_TICKS(SAMPLE_MS));
        int64_t now_us = esp_timer_get_time();
        uint64_t idle = ulTaskGetIdleRunTimeCounterForCore(core);
        int64_t interval_us = now_us - previous_us;
        if (interval_us < MIN_INTERVAL_US) {
            continue;
        }
        cpu_sample_t sample = {0};
        if (interval_us <= MAX_INTERVAL_US && idle >= previous_idle) {
            uint64_t idle_us = idle - previous_idle;
            uint64_t elapsed_us = (uint64_t)interval_us;
            uint64_t busy_us = idle_us < elapsed_us ? elapsed_us - idle_us : 0;
            sample.timestamp_us = now_us;
            sample.window_ms = (unsigned)((elapsed_us + 500) / 1000);
            sample.busy_tenths = (unsigned)((busy_us * 1000 + elapsed_us / 2) / elapsed_us);
        }
        portENTER_CRITICAL(&samples_lock);
        samples[core] = sample;
        portEXIT_CRITICAL(&samples_lock);
        previous_us = now_us;
        previous_idle = idle;
    }
}

void board_runtime_start(void)
{
    startup_us = esp_timer_get_time();
    for (BaseType_t core = 0; core < configNUMBER_OF_CORES; ++core) {
        // Wake on the measured core so its idle task has switched out before we read its counter.
        if (xTaskCreatePinnedToCore(sample_core, "cpu_sample", 2048,
                                   (void *)(uintptr_t)core, tskIDLE_PRIORITY + 2,
                                   NULL, core) != pdPASS) {
            ESP_LOGW("board_runtime", "CPU sampler unavailable on core %d", (int)core);
        }
    }
}

board_runtime_status_t board_runtime_read(void)
{
    board_runtime_status_t result = {
        .valid = true,
        .active_core_count = configNUMBER_OF_CORES,
        .task_count = (unsigned)uxTaskGetNumberOfTasks(),
    };
    cpu_sample_t snapshot[configNUMBER_OF_CORES];
    portENTER_CRITICAL(&samples_lock);
    for (unsigned core = 0; core < configNUMBER_OF_CORES; ++core) {
        snapshot[core] = samples[core];
    }
    portEXIT_CRITICAL(&samples_lock);

    int64_t now_us = esp_timer_get_time();
    for (unsigned core = 0; core < configNUMBER_OF_CORES; ++core) {
        if (snapshot[core].timestamp_us == 0 || now_us - snapshot[core].timestamp_us > MAX_INTERVAL_US) {
            result.valid = false;
        }
    }
    result.warming_up = !result.valid && now_us - startup_us < MAX_INTERVAL_US;
    if (result.valid) {
        result.sample_window_ms = snapshot[0].window_ms;
        result.core0_tenths = snapshot[0].busy_tenths;
#if configNUMBER_OF_CORES > 1
        result.core1_tenths = snapshot[1].busy_tenths;
        if (snapshot[1].window_ms > result.sample_window_ms) {
            result.sample_window_ms = snapshot[1].window_ms;
        }
#endif
    }
    return result;
}
