#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

typedef enum {
    HOSTED_LINK_UNKNOWN,
    HOSTED_LINK_UP,
    HOSTED_LINK_DOWN,
    HOSTED_LINK_FAULT,
} hosted_link_state_t;

typedef struct {
    uint64_t first_at_ms;
    char boot_session_id[17];
    char app_elf_sha256[65];
    uint8_t reserved[6];
} hosted_fault_record_t;

typedef struct {
    bool available;
    hosted_link_state_t state;
    uint32_t failure_count;
    uint64_t first_failure_ms;
    uint64_t last_failure_ms;
    uint64_t last_event_ms;
    hosted_fault_record_t previous_fault;
} hosted_diagnostics_t;

esp_err_t hosted_diagnostics_start(void);
hosted_diagnostics_t hosted_diagnostics_read(void);
