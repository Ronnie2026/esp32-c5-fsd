#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "board_diagnostics.h"
#include "board_boot.h"
#include "board_coredump.h"
#include "board_runtime.h"
#include "board_temperature.h"
#include "dashboard.h"
#include "firmware_boot_health.h"
#include "firmware_online_status.h"
#include "firmware_slots.h"
#include "firmware_upload.h"
#include "hosted_diagnostics.h"
#include "management_network.h"
#include "management_factory_reset.h"
#include "management_onboarding.h"
#include "management_restart.h"
#include "system_status.h"
#include "web_diagnostics.h"
#include "wifi_scan.h"
#include "wifi_provisioning.h"

static esp_err_t status_fast_handler(httpd_req_t *request)
{
    int64_t started_us = esp_timer_get_time();
    char body[96];
    uint64_t uptime_seconds = (uint64_t)started_us / 1000000;
    int length = system_status_json(body, sizeof(body), uptime_seconds);
    if (length < 0) {
        return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR,
                                   "Status response unavailable");
    }

    return web_send_measured_json(request, "status_fast", body, length, started_us);
}

void app_main(void)
{
    board_boot_start();
    management_factory_reset_init();
    firmware_boot_health_start();
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_err_t diagnostics_error = hosted_diagnostics_start();
    if (diagnostics_error != ESP_OK) {
        ESP_LOGW("management", "Hosted diagnostics unavailable: %s", esp_err_to_name(diagnostics_error));
    }
    board_temperature_init();
    board_runtime_start();
    wifi_provisioning_migrate();

    esp_netif_t *access_point = management_network_start();
    if (access_point == NULL) {
        return;
    }
    for (unsigned attempt = 0; attempt < 100 && !esp_netif_is_netif_up(access_point); attempt++) {
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    static struct ifreq management_interface;
    if (!esp_netif_is_netif_up(access_point) ||
        esp_netif_get_netif_impl_name(access_point, management_interface.ifr_name) != ESP_OK ||
        management_interface.ifr_name[0] == '\0') {
        ESP_LOGE("management", "Cannot identify the running access point interface");
        return;
    }

    httpd_handle_t server = NULL;
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.if_name = &management_interface;
    config.open_fn = web_metrics_open_session;
    config.stack_size = 6144;
    config.max_uri_handlers = 26;
    ESP_ERROR_CHECK(httpd_start(&server, &config));
    management_network_start_ap_auto_off(server);

    const httpd_uri_t dashboard_route = {
        .uri = "/",
        .method = HTTP_GET,
        .handler = dashboard_handler,
    };
    ESP_ERROR_CHECK(httpd_register_uri_handler(server, &dashboard_route));
    const httpd_uri_t status_route = {
        .uri = "/status_fast",
        .method = HTTP_GET,
        .handler = status_fast_handler,
    };
    ESP_ERROR_CHECK(httpd_register_uri_handler(server, &status_route));
    const httpd_uri_t web_routes[] = {
        {.uri = "/health", .method = HTTP_GET, .handler = web_management_health},
        {.uri = "/web_metrics", .method = HTTP_GET, .handler = web_metrics_handler},
        {.uri = "/reboot", .method = HTTP_POST, .handler = management_restart_handler},
        {.uri = "/onboarding/status", .method = HTTP_GET, .handler = management_onboarding_status},
        {.uri = "/onboarding/complete", .method = HTTP_POST, .handler = management_onboarding_complete},
        {.uri = "/factory-reset/status", .method = HTTP_GET, .handler = management_factory_reset_status},
        {.uri = "/factory-reset", .method = HTTP_POST, .handler = management_factory_reset_submit},
        {.uri = "/ota/online/status", .method = HTTP_GET, .handler = firmware_online_status_handler},
        {.uri = "/ota/online/check", .method = HTTP_POST, .handler = firmware_online_check_handler},
    };
    for (size_t i = 0; i < sizeof(web_routes) / sizeof(web_routes[0]); ++i) {
        ESP_ERROR_CHECK(httpd_register_uri_handler(server, &web_routes[i]));
    }
    const httpd_uri_t diagnostics_route = {
        .uri = "/system_status",
        .method = HTTP_GET,
        .handler = board_diagnostics_handler,
    };
    ESP_ERROR_CHECK(httpd_register_uri_handler(server, &diagnostics_route));
    const httpd_uri_t coredump_route = {
        .uri = "/coredump/info",
        .method = HTTP_GET,
        .handler = board_coredump_info,
    };
    ESP_ERROR_CHECK(httpd_register_uri_handler(server, &coredump_route));
    const httpd_uri_t wifi_status_route = {
        .uri = "/wifi/status",
        .method = HTTP_GET,
        .handler = management_network_status_handler,
    };
    ESP_ERROR_CHECK(httpd_register_uri_handler(server, &wifi_status_route));
    const httpd_uri_t wifi_scan_route = {
        .uri = "/wifi/scan",
        .method = HTTP_POST,
        .handler = wifi_scan_request,
    };
    ESP_ERROR_CHECK(httpd_register_uri_handler(server, &wifi_scan_route));
    const httpd_uri_t wifi_connect_route = {
        .uri = "/wifi/connect",
        .method = HTTP_POST,
        .handler = wifi_provisioning_save,
    };
    ESP_ERROR_CHECK(httpd_register_uri_handler(server, &wifi_connect_route));
    const httpd_uri_t wifi_disconnect_route = {
        .uri = "/wifi/disconnect",
        .method = HTTP_POST,
        .handler = wifi_provisioning_disconnect,
    };
    ESP_ERROR_CHECK(httpd_register_uri_handler(server, &wifi_disconnect_route));
    const httpd_uri_t wifi_forget_route = {
        .uri = "/wifi/forget",
        .method = HTTP_POST,
        .handler = wifi_provisioning_forget,
    };
    ESP_ERROR_CHECK(httpd_register_uri_handler(server, &wifi_forget_route));
    const httpd_uri_t wifi_ap_config_route = {
        .uri = "/wifi/ap-config",
        .method = HTTP_POST,
        .handler = wifi_provisioning_ap_config,
    };
    ESP_ERROR_CHECK(httpd_register_uri_handler(server, &wifi_ap_config_route));
    const httpd_uri_t wifi_ap_auto_off_route = {
        .uri = "/wifi/ap-auto-off",
        .method = HTTP_POST,
        .handler = management_network_set_ap_auto_off,
    };
    ESP_ERROR_CHECK(httpd_register_uri_handler(server, &wifi_ap_auto_off_route));
    const httpd_uri_t ota_status_route = {
        .uri = "/ota/status",
        .method = HTTP_GET,
        .handler = firmware_ota_status_handler,
    };
    ESP_ERROR_CHECK(httpd_register_uri_handler(server, &ota_status_route));
    const httpd_uri_t ota_slot_route = {
        .uri = "/ota/slot",
        .method = HTTP_GET,
        .handler = firmware_ota_slot_handler,
    };
    ESP_ERROR_CHECK(httpd_register_uri_handler(server, &ota_slot_route));
    const httpd_uri_t upload_routes[] = {
        {.uri = "/ota/start", .method = HTTP_POST, .handler = firmware_upload_start},
        {.uri = "/ota/upload", .method = HTTP_POST, .handler = firmware_upload_receive},
        {.uri = "/ota/cancel", .method = HTTP_POST, .handler = firmware_upload_cancel},
        {.uri = "/ota/slot", .method = HTTP_POST, .handler = firmware_ota_switch_handler},
    };
    for (size_t i = 0; i < sizeof(upload_routes) / sizeof(upload_routes[0]); i++) {
        ESP_ERROR_CHECK(httpd_register_uri_handler(server, &upload_routes[i]));
    }
    firmware_boot_health_publish_management(access_point, server);
}
