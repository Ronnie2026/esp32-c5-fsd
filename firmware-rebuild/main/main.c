#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "audio_prompt.h"
#include "ble_obstacle.h"
#include "board_diagnostics.h"
#include "board_boot.h"
#include "board_coredump.h"
#include "board_error_log.h"
#include "board_runtime.h"
#include "board_temperature.h"
#include "can_bus.h"
#include "can_control_loop.h"
#include "can_experiment.h"
#include "can_gateway.h"
#include "can_recorder.h"
#include "vehicle_cabin.h"
#include "vehicle_features.h"
#include "vehicle_protocol.h"
#include "dashboard.h"
#include "firmware_boot_health.h"
#include "firmware_manifest_verify.h"
#include "firmware_online_status.h"
#include "firmware_slots.h"
#include "firmware_upload.h"
#include "hosted_diagnostics.h"
#include "management_auth.h"
#include "management_cloud.h"
#include "management_network.h"
#include "management_factory_reset.h"
#include "spiffs_storage.h"
#include "management_onboarding.h"
#include "management_restart.h"
#include "system_status.h"
#include "tesla_can.h"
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

static esp_err_t captive_204_handler(httpd_req_t *request)
{
    httpd_resp_set_status(request, "204 No Content");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    return httpd_resp_send(request, NULL, 0);
}

static esp_err_t captive_hotspot_handler(httpd_req_t *request)
{
    httpd_resp_set_type(request, "text/html");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    return httpd_resp_sendstr(request, "<HTML><HEAD><TITLE>Success</TITLE></HEAD><BODY>Success</BODY></HTML>");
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
    spiffs_storage_init();
    board_error_log_init();
    firmware_manifest_verify_init();
    audio_prompt_init();
    ble_obstacle_init();
    management_auth_init();
    management_cloud_init();
    can_bus_init();
    can_recorder_init();
    can_gateway_init();
    vehicle_protocol_init();
    vehicle_features_init();
    vehicle_cabin_init();
    can_experiment_init();
    tesla_can_init();
    can_control_loop_init();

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
    config.max_uri_handlers = 144;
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
        {.uri = "/ota/online/madrid", .method = HTTP_POST, .handler = firmware_online_madrid_handler},
        {.uri = "/ota/online/install", .method = HTTP_POST, .handler = firmware_online_install_handler},
        {.uri = "/auth/login", .method = HTTP_POST, .handler = management_auth_login_handler},
        {.uri = "/auth/logout", .method = HTTP_POST, .handler = management_auth_logout_handler},
        {.uri = "/auth/status", .method = HTTP_GET, .handler = management_auth_status_handler},
        {.uri = "/device/identity", .method = HTTP_GET, .handler = device_identity_handler},
        {.uri = "/api/auth/settings", .method = HTTP_GET, .handler = management_auth_settings_handler},
        {.uri = "/api/auth/settings", .method = HTTP_POST, .handler = management_auth_settings_handler},
        {.uri = "/ota/authorize", .method = HTTP_POST, .handler = management_ota_authorize_handler},
        {.uri = "/ota/authorize/status", .method = HTTP_GET, .handler = management_ota_authorize_status_handler},
        {.uri = "/management/status", .method = HTTP_GET, .handler = management_status_handler},
        {.uri = "/reboot/status", .method = HTTP_GET, .handler = reboot_status_handler},
        {.uri = "/fsd_records", .method = HTTP_GET, .handler = fsd_records_handler},
        {.uri = "/fsd_records/live", .method = HTTP_GET, .handler = fsd_records_live_handler},
        {.uri = "/fsd_records/clock", .method = HTTP_GET, .handler = fsd_records_clock_handler},
        {.uri = "/fsd_records/clock", .method = HTTP_POST, .handler = fsd_records_clock_handler},
        {.uri = "/fsd_records/server/config", .method = HTTP_GET, .handler = fsd_records_server_config_handler},
        {.uri = "/fsd_records/server/config", .method = HTTP_POST, .handler = fsd_records_server_config_handler},
        {.uri = "/fsd_records/server/status", .method = HTTP_GET, .handler = fsd_records_server_status_handler},
        {.uri = "/fsd_records/server/sync", .method = HTTP_POST, .handler = fsd_records_server_sync_handler},
        {.uri = "/fsd_records/server/test", .method = HTTP_POST, .handler = fsd_records_server_test_handler},
        {.uri = "/fsd_records/clear", .method = HTTP_POST, .handler = fsd_records_clear_handler},
        {.uri = "/fsd_records/subtotal/reset", .method = HTTP_POST, .handler = fsd_records_subtotal_reset_handler},
        {.uri = "/api/dnd/seat-alert", .method = HTTP_GET, .handler = dnd_seat_alert_handler},
        {.uri = "/api/dnd/seat-alert", .method = HTTP_POST, .handler = dnd_seat_alert_handler},
        {.uri = "/cloud/status", .method = HTTP_GET, .handler = cloud_status_handler},
        {.uri = "/cloud/config", .method = HTTP_GET, .handler = cloud_config_handler},
        {.uri = "/cloud/config", .method = HTTP_POST, .handler = cloud_config_handler},
        {.uri = "/cloud/settings/conflict", .method = HTTP_GET, .handler = cloud_settings_conflict_handler},
        {.uri = "/cloud/settings/conflicts", .method = HTTP_GET, .handler = cloud_settings_conflicts_handler},
        {.uri = "/cloud/enabled", .method = HTTP_POST, .handler = cloud_enabled_handler},
        {.uri = "/cloud/developer", .method = HTTP_POST, .handler = cloud_developer_handler},
        {.uri = "/cloud/test", .method = HTTP_POST, .handler = cloud_test_handler},
        {.uri = "/cloud/upload", .method = HTTP_POST, .handler = cloud_upload_handler},
        {.uri = "/cloud/settings/restore", .method = HTTP_POST, .handler = cloud_settings_restore_handler},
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
    const httpd_uri_t coredump_bin_route = {
        .uri = "/coredump.bin",
        .method = HTTP_GET,
        .handler = board_coredump_download_handler,
    };
    ESP_ERROR_CHECK(httpd_register_uri_handler(server, &coredump_bin_route));
    const httpd_uri_t captive_routes[] = {
        {.uri = "/gen_204", .method = HTTP_GET, .handler = captive_204_handler},
        {.uri = "/generate_204", .method = HTTP_GET, .handler = captive_204_handler},
        {.uri = "/hotspot-detect.html", .method = HTTP_GET, .handler = captive_hotspot_handler},
    };
    for (size_t i = 0; i < sizeof(captive_routes) / sizeof(captive_routes[0]); ++i) {
        ESP_ERROR_CHECK(httpd_register_uri_handler(server, &captive_routes[i]));
    }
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
    const httpd_uri_t can_routes[] = {
        {.uri = "/can_pin_layout", .method = HTTP_GET, .handler = can_pin_layout_handler},
        {.uri = "/can_pin_layout", .method = HTTP_POST, .handler = can_pin_layout_handler},
        {.uri = "/can_diag", .method = HTTP_GET, .handler = can_diag_handler},
        {.uri = "/can_hot_ids", .method = HTTP_GET, .handler = can_hot_ids_handler},
        {.uri = "/status", .method = HTTP_GET, .handler = can_status_handler},
        {.uri = "/runtime_status", .method = HTTP_GET, .handler = can_runtime_status_handler},
        {.uri = "/rec_status", .method = HTTP_GET, .handler = rec_status_handler},
        {.uri = "/rec_start", .method = HTTP_POST, .handler = rec_start_handler},
        {.uri = "/rec_stop", .method = HTTP_POST, .handler = rec_stop_handler},
        {.uri = "/rec_clear", .method = HTTP_POST, .handler = rec_clear_handler},
        {.uri = "/rec_download", .method = HTTP_GET, .handler = rec_download_handler},
        {.uri = "/api/vehicle-protocol/config", .method = HTTP_GET, .handler = vehicle_protocol_config_handler},
        {.uri = "/api/vehicle-protocol/config", .method = HTTP_POST, .handler = vehicle_protocol_config_handler},
        {.uri = "/api/assist-mode/config", .method = HTTP_GET, .handler = assist_mode_config_handler},
        {.uri = "/api/assist-mode/config", .method = HTTP_POST, .handler = assist_mode_config_handler},
        {.uri = "/api/v14-activation-mode/config", .method = HTTP_GET, .handler = v14_activation_mode_config_handler},
        {.uri = "/api/v14-activation-mode/config", .method = HTTP_POST, .handler = v14_activation_mode_config_handler},
        {.uri = "/fsd_activation/config", .method = HTTP_GET, .handler = fsd_activation_config_handler},
        {.uri = "/fsd_activation/config", .method = HTTP_POST, .handler = fsd_activation_config_handler},
        {.uri = "/fsd_auto_start/master", .method = HTTP_POST, .handler = fsd_auto_start_master_handler},
        {.uri = "/speed_target/config", .method = HTTP_GET, .handler = speed_target_config_handler},
        {.uri = "/speed_target/save", .method = HTTP_POST, .handler = speed_target_save_handler},
        {.uri = "/rear_fog/config", .method = HTTP_GET, .handler = rear_fog_config_handler},
        {.uri = "/rear_fog/config", .method = HTTP_POST, .handler = rear_fog_config_handler},
        {.uri = "/rear_fog/runtime", .method = HTTP_POST, .handler = rear_fog_runtime_handler},
        {.uri = "/torque_nag/status", .method = HTTP_GET, .handler = torque_nag_status_handler},
        {.uri = "/ap_features/config", .method = HTTP_GET, .handler = ap_features_config_handler},
        {.uri = "/ap_features/save", .method = HTTP_POST, .handler = ap_features_save_handler},
        {.uri = "/ambient_config", .method = HTTP_GET, .handler = ambient_config_handler},
        {.uri = "/ambient_config", .method = HTTP_POST, .handler = ambient_config_handler},
        {.uri = "/api/seat/scenes", .method = HTTP_GET, .handler = seat_scenes_handler},
        {.uri = "/api/seat/scenes", .method = HTTP_POST, .handler = seat_scenes_handler},
        {.uri = "/seat_action", .method = HTTP_POST, .handler = seat_action_handler},
        {.uri = "/api/voice/config", .method = HTTP_GET, .handler = voice_config_handler},
        {.uri = "/api/voice/config", .method = HTTP_POST, .handler = voice_config_handler},
        {.uri = "/config/ble_obstacle", .method = HTTP_GET, .handler = ble_obstacle_config_handler},
        {.uri = "/config/ble_obstacle", .method = HTTP_POST, .handler = ble_obstacle_config_handler},
        {.uri = "/config/uss_radar", .method = HTTP_GET, .handler = uss_radar_config_handler},
        {.uri = "/config/uss_radar", .method = HTTP_POST, .handler = uss_radar_config_handler},
        {.uri = "/driver_profiles", .method = HTTP_GET, .handler = driver_profiles_handler},
        {.uri = "/api/vin-broadcast", .method = HTTP_GET, .handler = vin_broadcast_handler},
        {.uri = "/api/vin-broadcast", .method = HTTP_POST, .handler = vin_broadcast_handler},
        {.uri = "/gateway/status", .method = HTTP_GET, .handler = gateway_status_handler},
        {.uri = "/gateway/config", .method = HTTP_GET, .handler = gateway_config_handler},
        {.uri = "/gateway/config", .method = HTTP_POST, .handler = gateway_config_handler},
        {.uri = "/config", .method = HTTP_GET, .handler = global_config_handler},
        {.uri = "/save", .method = HTTP_POST, .handler = global_save_handler},
        {.uri = "/api/can-experiment/status", .method = HTTP_GET, .handler = can_experiment_status_handler},
        {.uri = "/api/can-experiment/presets", .method = HTTP_GET, .handler = can_experiment_presets_handler},
        {.uri = "/api/can-experiment/presets", .method = HTTP_POST, .handler = can_experiment_presets_handler},
        {.uri = "/api/can-experiment/presets", .method = HTTP_DELETE, .handler = can_experiment_presets_handler},
        {.uri = "/api/can-experiment/listen", .method = HTTP_POST, .handler = can_experiment_listen_handler},
        {.uri = "/api/can-experiment/listen/stop", .method = HTTP_POST, .handler = can_experiment_listen_stop_handler},
        {.uri = "/api/can-experiment/source/confirm", .method = HTTP_POST, .handler = can_experiment_source_confirm_handler},
        {.uri = "/api/can-experiment/validate", .method = HTTP_POST, .handler = can_experiment_validate_handler},
        {.uri = "/api/can-experiment/start", .method = HTTP_POST, .handler = can_experiment_start_handler},
        {.uri = "/api/can-experiment/stop", .method = HTTP_POST, .handler = can_experiment_stop_handler},
        {.uri = "/online/connectivity_check.txt", .method = HTTP_GET, .handler = online_connectivity_check_handler},
        {.uri = "/online/status.html", .method = HTTP_GET, .handler = online_status_html_handler},
        {.uri = "/api/can/telemetry", .method = HTTP_GET, .handler = tesla_can_telemetry_handler},
        {.uri = "/api/can/tx-switch", .method = HTTP_GET, .handler = can_tx_switch_handler},
        {.uri = "/api/can/tx-switch", .method = HTTP_POST, .handler = can_tx_switch_handler},
        {.uri = "/api/can/country7ff", .method = HTTP_GET, .handler = can_country7ff_handler},
        {.uri = "/api/can/country7ff", .method = HTTP_POST, .handler = can_country7ff_handler},
        {.uri = "/autopark/status", .method = HTTP_GET, .handler = autopark_status_handler},
        {.uri = "/autopark/control", .method = HTTP_POST, .handler = autopark_control_handler},
        {.uri = "/api/logs/errors", .method = HTTP_GET, .handler = board_error_log_get_handler},
        {.uri = "/api/logs/errors/clear", .method = HTTP_POST, .handler = board_error_log_clear_handler},
    };
    for (size_t i = 0; i < sizeof(can_routes) / sizeof(can_routes[0]); i++) {
        ESP_ERROR_CHECK(httpd_register_uri_handler(server, &can_routes[i]));
    }
    firmware_boot_health_publish_management(access_point, server);
}
