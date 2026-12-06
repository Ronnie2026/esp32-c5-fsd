#include "board_tasks.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "json_text.h"
#include "web_diagnostics.h"

enum { TASK_LIMIT = 48 };

typedef struct {
    unsigned number;
    bool present;
    char name[configMAX_TASK_NAME_LEN];
} task_name_t;

static portMUX_TYPE names_lock = portMUX_INITIALIZER_UNLOCKED;
static task_name_t task_names[TASK_LIMIT];

void board_tasks_record_name(unsigned number, const char *name)
{
    portENTER_CRITICAL(&names_lock);
    for (unsigned i = 0; i < TASK_LIMIT; ++i) {
        if (!task_names[i].present) {
            task_names[i].number = number;
            memcpy(task_names[i].name, name, sizeof(task_names[i].name));
            task_names[i].name[sizeof(task_names[i].name) - 1] = '\0';
            task_names[i].present = true;
            break;
        }
    }
    portEXIT_CRITICAL(&names_lock);
}

void board_tasks_forget_name(unsigned number)
{
    portENTER_CRITICAL(&names_lock);
    for (unsigned i = 0; i < TASK_LIMIT; ++i) {
        if (task_names[i].present && task_names[i].number == number) {
            task_names[i].present = false;
            break;
        }
    }
    portEXIT_CRITICAL(&names_lock);
}

static void task_name(unsigned number, char name[configMAX_TASK_NAME_LEN])
{
    // TaskStatus_t points into the original TCB, which may already be gone.
    name[0] = '\0';
    portENTER_CRITICAL(&names_lock);
    for (unsigned i = 0; i < TASK_LIMIT; ++i) {
        if (task_names[i].present && task_names[i].number == number) {
            memcpy(name, task_names[i].name, sizeof(task_names[i].name));
            break;
        }
    }
    portEXIT_CRITICAL(&names_lock);
}

bool board_tasks_requested(httpd_req_t *request)
{
    char query[128];
    char flag[2];
    return httpd_req_get_url_query_str(request, query, sizeof(query)) == ESP_OK &&
        httpd_query_key_value(query, "tasks", flag, sizeof(flag)) == ESP_OK &&
        strcmp(flag, "1") == 0;
}

static const char *task_state(eTaskState state)
{
    switch (state) {
    case eRunning: return "running";
    case eReady: return "ready";
    case eBlocked: return "blocked";
    case eSuspended: return "suspended";
    case eDeleted: return "deleted";
    default: return "invalid";
    }
}

static esp_err_t send_task(httpd_req_t *request, const TaskStatus_t *task, bool first)
{
    char name[configMAX_TASK_NAME_LEN];
    char escaped[JSON_TEXT32_CAPACITY];
    task_name(task->xTaskNumber, name);
    json_escape_text32((const uint8_t *)name, escaped);
#if configTASKLIST_INCLUDE_COREID
    int core = task->xCoreID == tskNO_AFFINITY ? -1 : (int)task->xCoreID;
#else
    int core = configNUMBER_OF_CORES == 1 ? 0 : -1;
#endif
    char json[JSON_TEXT32_CAPACITY + 192];
    int length = snprintf(json, sizeof(json),
        "%s{\"name\":\"%s\",\"number\":%u,\"core\":%d,\"state\":\"%s\","
        "\"priority\":%u,\"basePriority\":%u,\"stackHighWater\":%u,\"runtime\":%" PRIu64 "}",
        first ? "" : ",", escaped, (unsigned)task->xTaskNumber, core, task_state(task->eCurrentState),
        (unsigned)task->uxCurrentPriority, (unsigned)task->uxBasePriority,
        (unsigned)task->usStackHighWaterMark, (uint64_t)task->ulRunTimeCounter);
    if (length < 0 || (size_t)length >= sizeof(json)) {
        return ESP_FAIL;
    }
    return web_send_measured_json_chunk(request, json, length);
}

esp_err_t board_tasks_finish_response(httpd_req_t *request, const char *body, size_t length)
{
    int64_t started_us = esp_timer_get_time();
    TaskStatus_t *tasks = NULL;
    if (uxTaskGetNumberOfTasks() <= TASK_LIMIT) {
        tasks = malloc(sizeof(*tasks) * TASK_LIMIT);
    }
    UBaseType_t count = tasks == NULL ? 0 : uxTaskGetSystemState(tasks, TASK_LIMIT, NULL);
    int64_t scan_us = esp_timer_get_time() - started_us;

    char header[96];
    snprintf(header, sizeof(header),
        ",\"tasksTruncated\":%s,\"taskScanUs\":%" PRId64 ",\"tasks\":[",
        count == 0 ? "true" : "false", scan_us);
    esp_err_t error = web_send_measured_json_chunk(request, body, length - 1);
    if (error == ESP_OK) error = web_send_measured_json_chunk(request, header, strlen(header));
    for (UBaseType_t i = 0; i < count && error == ESP_OK; ++i) {
        error = send_task(request, &tasks[i], i == 0);
    }
    free(tasks);
    if (error == ESP_OK) error = web_send_measured_json_chunk(request, "]}", 2);
    if (error == ESP_OK) error = web_send_measured_json_chunk(request, NULL, 0);
    return error;
}
