#pragma once

#include "sdkconfig.h"

#if !CONFIG_ESP_TRACE_ENABLE && CONFIG_FREERTOS_USE_TRACE_FACILITY
void board_tasks_record_name(unsigned number, const char *name);
void board_tasks_forget_name(unsigned number);

#define traceTASK_CREATE(tcb) board_tasks_record_name((tcb)->uxTCBNumber, (tcb)->pcTaskName)
#define traceTASK_DELETE(tcb) board_tasks_forget_name((tcb)->uxTCBNumber)
#endif
