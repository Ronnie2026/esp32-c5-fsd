idf_component_register(SRCS "main.c" "system_status.c" "board_diagnostics.c"
                            "board_temperature.c" "management_network.c" "firmware_slots.c"
                            "station_uplink.c" "wifi_scan.c" "wifi_provisioning.c" "json_text.c"
                            "firmware_upload.c" "firmware_boot_health.c" "dashboard.c" "board_runtime.c"
                            "board_tasks.c" "board_boot.c" "board_coredump.c" "web_diagnostics.c"
                            "hosted_diagnostics.c"
                            "management_restart.c" "management_onboarding.c" "management_factory_reset.c"
                            "management_auth.c" "management_cloud.c"
                            "firmware_online_status.c" "firmware_release.c" "can_bus.c"
                            "can_recorder.c" "vehicle_protocol.c" "vehicle_features.c" "vehicle_cabin.c"
                            "can_experiment.c" "tesla_can.c" "can_gateway.c" "can_tx_encoder.c" "can_helpers.c" "can_control_loop.c" "fsd_dnd_sm.c"
                            "spiffs_storage.c" "board_error_log.c" "firmware_manifest_verify.c" "audio_prompt.c" "ble_obstacle.c"
                       INCLUDE_DIRS "."
                       EMBED_FILES "dashboard.html"
                       REQUIRES app_update esp_app_format esp_driver_i2s esp_driver_twai esp_event esp_http_client esp_http_server
                                esp_hw_support esp_netif esp_partition esp_rom esp_system
                                esp_timer esp_driver_tsens esp_wifi espcoredump
                                espressif__esp_hosted freertos heap lwip mbedtls nvs_flash spiffs)
