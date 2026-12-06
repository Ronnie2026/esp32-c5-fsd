#include <stdatomic.h>
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "firmware_boot_health.h"

enum {
    BOOT_HEALTH_TIMEOUT_US = 45 * 1000 * 1000,
    BOOT_HEALTH_SAMPLE_MS = 1000,
    BOOT_HEALTH_REQUIRED_SAMPLES = 5,
};

static const char *TAG = "ota_boot_health";
static int64_t deadline_us;
static esp_netif_t *management_ap;
static httpd_handle_t management_server;
static atomic_bool management_ready;
static atomic_bool probe_pending;
static atomic_uint completed_probes;

static void complete_http_probe(void *context)
{
    (void)context;
    atomic_fetch_add_explicit(&completed_probes, 1, memory_order_relaxed);
    atomic_store(&probe_pending, false);
}

static void request_rollback(void)
{
    ESP_LOGW(TAG, "OTA first boot did not pass management health checks");
    esp_err_t error = esp_ota_mark_app_invalid_rollback_and_reboot();
    ESP_LOGE(TAG, "Unable to roll back OTA image: %s", esp_err_to_name(error));
}

static void monitor_pending_image(void *context)
{
    (void)context;
    unsigned healthy_samples = 0;

    while (esp_timer_get_time() < deadline_us) {
        bool ap_up = atomic_load(&management_ready) && esp_netif_is_netif_up(management_ap);
        unsigned before = 0;
        bool submitted = false;
        if (ap_up && !atomic_exchange(&probe_pending, true)) {
            before = atomic_load_explicit(&completed_probes, memory_order_relaxed);
            submitted = httpd_queue_work(management_server, complete_http_probe, NULL) == ESP_OK;
            if (!submitted) {
                atomic_store(&probe_pending, false);
            }
        }

        vTaskDelay(pdMS_TO_TICKS(BOOT_HEALTH_SAMPLE_MS));
        if (esp_timer_get_time() >= deadline_us) {
            break;
        }
        if (submitted && before != atomic_load_explicit(&completed_probes, memory_order_relaxed) &&
            esp_netif_is_netif_up(management_ap)) {
            ++healthy_samples;
            if (healthy_samples >= BOOT_HEALTH_REQUIRED_SAMPLES) {
                esp_err_t error = esp_ota_mark_app_valid_cancel_rollback();
                if (error == ESP_OK) {
                    ESP_LOGI(TAG, "OTA image confirmed after consecutive management health checks");
                    vTaskDelete(NULL);
                    return;
                }
                ESP_LOGW(TAG, "Unable to confirm OTA image: %s", esp_err_to_name(error));
            }
        } else {
            healthy_samples = 0;
        }
    }

    request_rollback();
    vTaskDelete(NULL);
}

void firmware_boot_health_start(void)
{
    esp_ota_img_states_t state;
    const esp_partition_t *running = esp_ota_get_running_partition();
    if (running == NULL || esp_ota_get_state_partition(running, &state) != ESP_OK ||
        state != ESP_OTA_IMG_PENDING_VERIFY) {
        return;
    }

    deadline_us = esp_timer_get_time() + BOOT_HEALTH_TIMEOUT_US;
    if (xTaskCreate(monitor_pending_image, "ota_boot_health", 4096, NULL, 5, NULL) != pdPASS) {
        ESP_LOGE(TAG, "Unable to create OTA first-boot health task");
        request_rollback();
    }
}

void firmware_boot_health_publish_management(esp_netif_t *access_point, httpd_handle_t server)
{
    management_ap = access_point;
    management_server = server;
    atomic_store(&management_ready, true);
}
