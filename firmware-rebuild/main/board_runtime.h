#pragma once

#include <stdbool.h>

typedef struct {
    bool valid;
    bool warming_up;
    unsigned active_core_count;
    unsigned sample_window_ms;
    unsigned core0_tenths;
    unsigned core1_tenths;
    unsigned task_count;
} board_runtime_status_t;

void board_runtime_start(void);
board_runtime_status_t board_runtime_read(void);
