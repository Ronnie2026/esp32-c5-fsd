#ifndef CAN_BUS_H
#define CAN_BUS_H

#include "esp_http_server.h"
#include "esp_twai_types.h"
#include <stdbool.h>
#include <stdint.h>

#define CAN_BUS_COUNT 3

typedef void (*can_rx_tap_cb_t)(uint8_t bus, const twai_frame_t *frame, int64_t ts_us);

void can_bus_init(void);
void can_bus_register_rx_tap(can_rx_tap_cb_t cb);
esp_err_t can_bus_transmit(uint8_t bus, uint32_t id, bool ide, const uint8_t *data, uint8_t dlc, int timeout_ms);
bool can_bus_quiesce(void);
bool can_bus_restore(void);
bool can_bus_is_quiesced(void);
uint8_t can_bus_active_layout(void);
uint32_t can_bus_generation(uint8_t bus);
bool can_bus_tx_allowed(void);

esp_err_t can_pin_layout_handler(httpd_req_t *request);
esp_err_t can_diag_handler(httpd_req_t *request);
esp_err_t can_hot_ids_handler(httpd_req_t *request);
esp_err_t can_status_handler(httpd_req_t *request);
esp_err_t can_runtime_status_handler(httpd_req_t *request);
esp_err_t can_tx_switch_handler(httpd_req_t *request);
esp_err_t can_country7ff_handler(httpd_req_t *request);

#endif
