#ifndef MANAGEMENT_CLOUD_H
#define MANAGEMENT_CLOUD_H

#include "esp_http_server.h"

void management_cloud_init(void);

esp_err_t management_status_handler(httpd_req_t *request);
esp_err_t reboot_status_handler(httpd_req_t *request);
esp_err_t fsd_records_handler(httpd_req_t *request);
esp_err_t fsd_records_live_handler(httpd_req_t *request);
esp_err_t fsd_records_clock_handler(httpd_req_t *request);
esp_err_t fsd_records_server_config_handler(httpd_req_t *request);
esp_err_t fsd_records_server_status_handler(httpd_req_t *request);
esp_err_t fsd_records_server_sync_handler(httpd_req_t *request);
esp_err_t fsd_records_server_test_handler(httpd_req_t *request);
esp_err_t fsd_records_clear_handler(httpd_req_t *request);
esp_err_t fsd_records_subtotal_reset_handler(httpd_req_t *request);
esp_err_t dnd_seat_alert_handler(httpd_req_t *request);
esp_err_t cloud_status_handler(httpd_req_t *request);
esp_err_t cloud_config_handler(httpd_req_t *request);
esp_err_t cloud_settings_conflict_handler(httpd_req_t *request);
esp_err_t cloud_settings_conflicts_handler(httpd_req_t *request);
esp_err_t cloud_enabled_handler(httpd_req_t *request);
esp_err_t cloud_developer_handler(httpd_req_t *request);
esp_err_t cloud_test_handler(httpd_req_t *request);
esp_err_t cloud_upload_handler(httpd_req_t *request);
esp_err_t cloud_settings_restore_handler(httpd_req_t *request);

#endif
