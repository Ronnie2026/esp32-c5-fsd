#include "board_boot.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include "esp_attr.h"
#include "esp_crc.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_rom_sys.h"
#include "esp_system.h"
#include "esp_timer.h"

enum { HISTORY_CAPACITY = 3, CHECKPOINT_US = 5000000 };
#define BOOT_JOURNAL_MAGIC UINT32_C(0x50423432)
#define BOOT_RETENTION "rtc_noinit_four_session"

typedef struct {
    uint32_t code;
    uint32_t raw_cpu0;
    uint32_t raw_cpu1;
} boot_reason_t;

typedef struct {
    uint64_t uptime_ms;
    uint32_t sequence;
    boot_reason_t started_by;
    boot_reason_t terminated_by;
    uint32_t reserved;
} boot_record_t;

typedef struct {
    uint32_t magic;
    uint32_t generation;
    uint32_t count;
    uint32_t reserved;
    boot_record_t current;
    boot_record_t history[HISTORY_CAPACITY];
} retained_boot_t;

typedef struct {
    retained_boot_t payload;
    uint32_t crc;
} boot_slot_t;

RTC_NOINIT_ATTR static volatile boot_slot_t journal[2];
static retained_boot_t boot;
static unsigned active_slot;
static char session_id[17];

static const char *reset_reason_name(uint32_t cause)
{
    switch (cause) {
    case ESP_RST_POWERON: return "power_on";
    case ESP_RST_EXT: return "external";
    case ESP_RST_SW: return "software";
    case ESP_RST_PANIC: return "panic";
    case ESP_RST_INT_WDT: return "interrupt_watchdog";
    case ESP_RST_TASK_WDT: return "task_watchdog";
    case ESP_RST_WDT: return "watchdog";
    case ESP_RST_DEEPSLEEP: return "deep_sleep";
    case ESP_RST_BROWNOUT: return "brownout";
    case ESP_RST_SDIO: return "sdio";
    default: return "unknown";
    }
}

static const char *raw_reset_reason_name(uint32_t cause)
{
    switch (cause) {
    case RESET_REASON_CHIP_POWER_ON: return "power_on";
    case RESET_REASON_CORE_SW: return "core_software";
    case RESET_REASON_CORE_DEEP_SLEEP: return "deep_sleep";
    case RESET_REASON_CORE_MWDT: return "core_mwdt";
    case RESET_REASON_CORE_RWDT: return "core_rwdt";
    case RESET_REASON_CPU_MWDT: return "cpu_mwdt";
    case RESET_REASON_CPU_SW: return "cpu_software";
    case RESET_REASON_CPU_RWDT: return "cpu_rwdt";
    case RESET_REASON_SYS_BROWN_OUT: return "brownout";
    case RESET_REASON_SYS_RWDT: return "system_rwdt";
    case RESET_REASON_SYS_SUPER_WDT: return "super_watchdog";
    case RESET_REASON_CORE_PWR_GLITCH: return "power_glitch";
    case RESET_REASON_CORE_EFUSE_CRC: return "efuse_crc";
    case RESET_REASON_CORE_USB_JTAG: return "usb_jtag";
    case RESET_REASON_CORE_USB_UART: return "usb_uart";
    case RESET_REASON_CPU_JTAG: return "cpu_jtag";
    case RESET_REASON_CPU_LOCKUP: return "cpu_lockup";
    case RESET_REASON_SYS_PSDET: return "power_supply_glitch";
    default: return "unknown";
    }
}

static uint32_t boot_crc(const retained_boot_t *payload)
{
    return esp_crc32_le(0, (const uint8_t *)payload, sizeof(*payload));
}

static bool read_slot(unsigned index, retained_boot_t *record)
{
    *record = journal[index].payload;
    return record->magic == BOOT_JOURNAL_MAGIC && record->count <= HISTORY_CAPACITY &&
        record->current.sequence != 0 && boot_crc(record) == journal[index].crc;
}

static void save_checkpoint(void *context)
{
    (void)context;
    boot.current.uptime_ms = (uint64_t)esp_timer_get_time() / 1000;
    ++boot.generation;
    unsigned next = 1 - active_slot;
    journal[next].payload = boot;
    journal[next].crc = boot_crc(&boot);
    active_slot = next;
}

void board_boot_start(void)
{
    const boot_reason_t reason = {
        .code = esp_reset_reason(),
        .raw_cpu0 = esp_rom_get_reset_reason(0),
        .raw_cpu1 = esp_rom_get_reset_reason(1),
    };
    if (reason.code != ESP_RST_POWERON) {
        retained_boot_t other;
        bool prior = read_slot(0, &boot);
        if (read_slot(1, &other) && (!prior || (int32_t)(other.generation - boot.generation) > 0)) {
            boot = other;
            active_slot = 1;
            prior = true;
        }
        if (prior) {
            if (boot.count < HISTORY_CAPACITY) ++boot.count;
            for (uint32_t i = boot.count - 1; i > 0; --i) {
                boot.history[i] = boot.history[i - 1];
            }
            boot.history[0] = boot.current;
            boot.history[0].terminated_by = reason;
        } else {
            boot = (retained_boot_t){0};
        }
    } else {
        // A cold boot may leave old or undefined RTC contents.
        journal[0].payload.magic = 0;
        journal[1].payload.magic = 0;
    }
    uint32_t sequence = boot.current.sequence + 1;
    boot.current = (boot_record_t){
        .sequence = sequence == 0 ? 1 : sequence,
        .started_by = reason,
    };
    boot.magic = BOOT_JOURNAL_MAGIC;
    snprintf(session_id, sizeof(session_id), "%08" PRIx32 "%08" PRIx32, esp_random(), esp_random());
    save_checkpoint(NULL);

    const esp_timer_create_args_t timer = {.callback = save_checkpoint, .name = "boot_history"};
    esp_timer_handle_t handle;
    esp_err_t error = esp_timer_create(&timer, &handle);
    if (error == ESP_OK) {
        error = esp_timer_start_periodic(handle, CHECKPOINT_US);
        if (error != ESP_OK) (void)esp_timer_delete(handle);
    }
    if (error != ESP_OK) {
        ESP_LOGW("board_boot", "Boot history checkpoints unavailable: %s", esp_err_to_name(error));
    }
}

const char *board_boot_session_id(void)
{
    return session_id;
}

static void format_reason(char output[192], boot_reason_t reason)
{
    snprintf(output, 192,
        "{\"code\":%" PRIu32 ",\"reason\":\"%s\",\"rawCpu0\":%" PRIu32 ","
        "\"rawCpu0Reason\":\"%s\",\"rawCpu1\":%" PRIu32 ",\"rawCpu1Reason\":\"%s\"}",
        reason.code, reset_reason_name(reason.code),
        reason.raw_cpu0, raw_reset_reason_name(reason.raw_cpu0),
        reason.raw_cpu1, raw_reset_reason_name(reason.raw_cpu1));
}

static void format_session(char output[640], const boot_record_t *record)
{
    if (record == NULL) {
        snprintf(output, 640, "{\"valid\":false,\"retention\":\"" BOOT_RETENTION "\",\"terminationKnown\":false}");
        return;
    }
    char started[192], ended[192];
    format_reason(started, record->started_by);
    format_reason(ended, record->terminated_by);
    snprintf(output, 640,
        "{\"valid\":true,\"retention\":\"" BOOT_RETENTION "\",\"bootSequence\":%" PRIu32 ","
        "\"estimatedUptimeMs\":%" PRIu64 ",\"terminationKnown\":%s,\"startedBy\":%s,\"terminatedBy\":%s}",
        record->sequence, record->uptime_ms, record->terminated_by.code != ESP_RST_UNKNOWN ? "true" : "false",
        started, ended);
}

int board_boot_format_json(char *output, size_t capacity)
{
    char current[192], session[640];
    format_reason(current, boot.current.started_by);
    format_session(session, boot.count ? &boot.history[0] : NULL);
    int written = snprintf(output, capacity,
        ",\"reset\":%s,\"previousBoot\":%s,\"rebootHistory\":{\"retention\":\"" BOOT_RETENTION "\","
        "\"capacity\":%u,\"count\":%" PRIu32 ",\"sessions\":[",
        current, session, (unsigned)HISTORY_CAPACITY, boot.count);
    if (written < 0 || (size_t)written >= capacity) return -1;
    size_t used = (size_t)written;

    for (uint32_t i = 0; i < boot.count; ++i) {
        format_session(session, &boot.history[i]);
        written = snprintf(output + used, capacity - used, "%s%s", i == 0 ? "" : ",", session);
        if (written < 0 || (size_t)written >= capacity - used) return -1;
        used += (size_t)written;
    }
    written = snprintf(output + used, capacity - used, "]}}");
    return written >= 0 && (size_t)written < capacity - used ? (int)used + written : -1;
}
