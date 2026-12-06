#include "hosted_diagnostics.h"

#include <stdatomic.h>
#include <string.h>
#include "board_boot.h"
#include "esp_app_desc.h"
#include "esp_attr.h"
#include "esp_crc.h"
#include "esp_event.h"
#include "esp_hosted_event.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"

static portMUX_TYPE link_lock = portMUX_INITIALIZER_UNLOCKED;
static hosted_diagnostics_t diagnostics;
static hosted_fault_record_t current_fault;

#define HOSTED_FAULT_MAGIC UINT32_C(0x48334631)
static RTC_NOINIT_ATTR volatile struct {
    uint32_t magic;
    uint32_t crc;
    hosted_fault_record_t record;
} retained_fault;

static uint32_t fault_crc(const hosted_fault_record_t *record)
{
    return esp_crc32_le(0, (const uint8_t *)record, sizeof(*record));
}

static bool fault_identity_valid(const hosted_fault_record_t *record)
{
    static const char hex[] = "0123456789abcdef";
    return record->boot_session_id[16] == '\0' && strspn(record->boot_session_id, hex) == 16 &&
        record->app_elf_sha256[64] == '\0' && strspn(record->app_elf_sha256, hex) == 64;
}

static void handle_hosted_event(void *arg, esp_event_base_t base, int32_t event_id, void *data)
{
    hosted_link_state_t next;
    switch (event_id) {
    case ESP_HOSTED_EVENT_TRANSPORT_UP:
        next = HOSTED_LINK_UP;
        break;
    case ESP_HOSTED_EVENT_TRANSPORT_DOWN:
        next = HOSTED_LINK_DOWN;
        break;
    case ESP_HOSTED_EVENT_TRANSPORT_FAILURE:
        next = HOSTED_LINK_FAULT;
        break;
    default:
        return;
    }

    uint64_t now_ms = (uint64_t)esp_timer_get_time() / 1000;
    portENTER_CRITICAL(&link_lock);
    diagnostics.state = next;
    diagnostics.last_event_ms = now_ms;
    if (next == HOSTED_LINK_FAULT) {
        if (diagnostics.failure_count == 0) {
            diagnostics.first_failure_ms = now_ms;
            if (fault_identity_valid(&current_fault)) {
                current_fault.first_at_ms = now_ms;
                retained_fault.record = current_fault;
                retained_fault.crc = fault_crc(&current_fault);
                atomic_thread_fence(memory_order_release);
                retained_fault.magic = HOSTED_FAULT_MAGIC;
            }
        }
        if (diagnostics.failure_count != UINT32_MAX) ++diagnostics.failure_count;
        diagnostics.last_failure_ms = now_ms;
    }
    portEXIT_CRITICAL(&link_lock);
}

esp_err_t hosted_diagnostics_start(void)
{
    if (esp_reset_reason() != ESP_RST_POWERON && retained_fault.magic == HOSTED_FAULT_MAGIC) {
        hosted_fault_record_t saved = retained_fault.record;
        if (retained_fault.crc == fault_crc(&saved) && fault_identity_valid(&saved)) {
            diagnostics.previous_fault = saved;
        }
    }
    retained_fault.magic = 0;
    memcpy(current_fault.boot_session_id, board_boot_session_id(), sizeof(current_fault.boot_session_id));
    esp_app_get_elf_sha256(current_fault.app_elf_sha256, sizeof(current_fault.app_elf_sha256));

    esp_err_t error = esp_event_handler_register(ESP_HOSTED_EVENT, ESP_EVENT_ANY_ID,
                                                  handle_hosted_event, NULL);
    portENTER_CRITICAL(&link_lock);
    diagnostics.available = error == ESP_OK;
    portEXIT_CRITICAL(&link_lock);
    return error;
}

hosted_diagnostics_t hosted_diagnostics_read(void)
{
    portENTER_CRITICAL(&link_lock);
    hosted_diagnostics_t copy = diagnostics;
    portEXIT_CRITICAL(&link_lock);
    return copy;
}
